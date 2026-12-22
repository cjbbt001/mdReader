"""Exercise signed upgrades entirely offline using a private build and a disposable signing key."""
import ctypes as c
from ctypes import wintypes as w
import hashlib
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

from smoke import (Reader, kernel, user, launch, private_desktop, require, require_private_build,
                   owned_window, wait_for)

# Real CNG P-256 signatures, never using the production release key.
SIGN = r"""
$ErrorActionPreference = 'Stop'
$k = [Security.Cryptography.ECDsaCng]::new(256)
try {
    [Convert]::ToHexString($k.Key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)).ToLowerInvariant()
    foreach ($file in Get-ChildItem -File -Filter '*.payload') {
        $data = [IO.File]::ReadAllBytes($file.FullName)
        $signature = $k.SignData($data, [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.DSASignatureFormat]::IeeeP1363FixedFieldConcatenation)
        $line = [Convert]::ToHexString($signature).ToLowerInvariant() + "`n"
        [IO.File]::WriteAllBytes($file.FullName, [byte[]]($data + [Text.Encoding]::ASCII.GetBytes($line)))
    }
} finally { $k.Dispose() }
"""

def prepare(directory, binary):
    feed = directory / "发布"
    feed.mkdir()
    version = (Path(__file__).resolve().parents[1] / "res/version.h").read_text().split(
        '#define MDREADER_VERSION L"')[1].split('"')[0]
    digest = hashlib.sha256(binary).hexdigest()
    for label, number in (("good", version), ("old", "1.2.0"), ("same", "1.3.0"),
                          ("wrong", "99.0.0"), ("preview", "2.0.0-beta")):
        body = f"MdReader-win64-v1\n{number}\n{len(binary)}\n{digest}\n版本说明\n"
        (feed / f"{label}.payload").write_bytes(body.encode())
    key = subprocess.check_output(["pwsh", "-NoProfile", "-Command", SIGN], cwd=feed, text=True).strip()
    require(len(key) == 144, "Failed to create a disposable test key")
    os.environ.update(MDREADER_TEST_FEED=str(feed), MDREADER_TEST_PUBLIC_KEY=key)
    return feed


def page(reader, expected):
    def query():
        value = reader.send(0x8000 + 99)
        if value in (2, 5, 8):  # checking, downloading, cancelling
            return False
        require(value == expected, f"Expected page {expected}, got {value}")
        return True
    wait_for(query, "Update request failed to complete")


def submit(reader, expected):
    reader.send(0x100, 13)
    page(reader, expected)


def open_second(reader, document):
    class CopyData(c.Structure):
        _fields_ = [("type", c.c_size_t), ("size", w.DWORD), ("path", w.LPWSTR)]

    data = c.create_unicode_buffer(str(document))
    packet = CopyData(1, c.sizeof(data), c.cast(data, w.LPWSTR))
    reader.send(0x4A, 0, c.addressof(packet))


def restarted_reader():
    hwnd = w.HWND(user.FindWindowW("MdReaderTestWindow", None))
    pid = w.DWORD()
    if hwnd and user.GetWindowThreadProcessId(hwnd, c.byref(pid)):
        return Reader(pid.value)


def test(exe, desktop, binary, feed, rollback):
    os.environ.pop("MDREADER_TEST_STARTUP_FAILURE", None)
    if rollback:
        os.environ["MDREADER_TEST_STARTUP_FAILURE"] = "1"
    # Both images are private builds. Distinguish exact byte-for-byte replacement/rollback.
    old = binary + b"MDREADER_LOCAL_FIXTURE"
    exe.write_bytes(old)
    first, second = exe.with_name("first.md"), exe.with_name("第二份.md")
    first.write_text("# Test\n")
    second.write_text("# Second\n")
    manifest, payload = feed / "update.txt", feed / "MdReader.exe"
    good = (feed / "good.payload").read_bytes()
    stages = lambda: list(exe.parent.glob(".MdReader-*"))
    with launch(exe, first, desktop, "dark") as reader:
        reader.send(0x0112, 0x1A10)  # system menu
        page(reader, 1)
        if not rollback:
            print("Testing missing and invalid manifests, downgrades and previews")
            submit(reader, 7)
            for label, expected in (("old", 7), ("preview", 7), ("same", 3)):
                shutil.copyfile(feed / f"{label}.payload", manifest)
                submit(reader, expected)
            manifest.write_bytes(good.replace(b"win64", b"win32"))
            submit(reader, 7)
            manifest.write_bytes(good[:-3] + (b"ab\n" if good[-3:] != b"ab\n" else b"cd\n"))
            submit(reader, 7)
            print("Testing incorrect PE version, truncated and altered payloads")
            for label, blob in (("wrong",binary), ("good", binary[:-9]), ("good",b"BAD"+binary[3:])):
                shutil.copyfile(feed / f"{label}.payload", manifest)
                payload.write_bytes(blob)
                submit(reader, 4)
                submit(reader, 7)
                require(not stages() and exe.read_bytes() == old, "Rejected update modified files")
            manifest.write_bytes(good)
            payload.write_bytes(binary)
            print("Testing read-only program and cancellation")
            exe.chmod(stat.S_IREAD)
            try:
                submit(reader, 4)
                submit(reader, 7)
                require(not stages() and exe.read_bytes() == old, "Read-only application modified")
            finally:
                exe.chmod(stat.S_IREAD | stat.S_IWRITE)
            submit(reader, 4)
            submit(reader, 6)
            reader.send(0x100, 27)
            require(not stages(), "Cancelled download left temporary files")
            print("Testing cancellation while a document is dirty")
            reader.send(0x102, ord("x"))
            reader.send(0x100, 0x70)
            submit(reader, 4)
            submit(reader, 6)
            user.PostMessageW(reader.hwnd, 0x100, 13, 0)
            dialog = wait_for(lambda: owned_window(reader.pid, "#32770"), "Expected save prompt")
            user.PostMessageW(dialog, 0x111, 2, 0)
            wait_for(lambda: user.IsWindowEnabled(reader.hwnd), "Cancelled save locked the editor")
            reader.expect(update=6)
            reader.send(0x100, 27)
            require(not stages() and exe.read_bytes() == old, "Cancellation modified original")
        else:
            reader.send(0x100, 27)
        open_second(reader, second)
        reader.click("mode")
        reader.wheel(120)
        reader.expect(tabs=2, active=1, source=1)
        zoom = reader.send(0x8000+99,4)
        reader.send(0x100, 0x70)
        submit(reader, 4)
        submit(reader, 6)
        print("Testing startup rollback" if rollback else "Testing install and session restore",flush=True)
        user.PostMessageW(reader.hwnd, 0x100, 13, 0)
        if not rollback:
            dialog = wait_for(lambda: owned_window(reader.pid, "#32770"), "Expected second save prompt")
            user.PostMessageW(dialog, 0x111, 6, 0)  # IDYES
    next_reader = wait_for(restarted_reader, "Missing restarted editor")
    kernel.OpenProcess.restype = w.HANDLE
    handle = w.HANDLE(kernel.OpenProcess(0x100000, False, next_reader.pid))
    try:
        wait_for(lambda: not stages(), "Helper failed to clean its directory")
        next_reader.expect(update=7 if rollback else 0, tabs=2, active=1, source=1, zoom=zoom)
        require(exe.read_bytes() == (old if rollback else binary), "Incorrect executable installed")
        if not rollback:
            require("x" in first.read_text(), "Unsaved edit lost during upgrade")
    finally:
        next_reader.close()
        require(kernel.WaitForSingleObject(handle, 4000) == 0, "Restarted editor did not exit")
        kernel.CloseHandle(handle)


if __name__ == "__main__":
    exe = Path(sys.argv[1]).resolve()
    require_private_build(exe)
    binary = exe.read_bytes()
    user.SetThreadDpiAwarenessContext(w.HANDLE(-4))
    with tempfile.TemporaryDirectory(prefix="MdReader update ") as temp:
        root = Path(temp)
        feed = prepare(root,binary)
        with private_desktop() as desktop:
            for rollback in (False, True):
                test(root / "MdReader.exe", desktop, binary, feed, rollback)
    print("Update tests passed")
