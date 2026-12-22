"""Windows CI smoke test. Run with python tools/smoke.py build/test.exe."""

import ctypes as c
from ctypes import wintypes as w
from contextlib import contextmanager
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def require_private_build(exe):
    """Never start an ordinary build with the user's profile and single-instance mutex."""
    version = c.WinDLL("version", use_last_error=True)
    size = version.GetFileVersionInfoSizeW(str(exe), None)
    info = c.create_string_buffer(size)
    require(size and version.GetFileVersionInfoW(str(exe), 0, size, info), "Missing VERSIONINFO")

    def query(key):
        ptr, length = c.c_void_p(), w.UINT()
        require(version.VerQueryValueW(info, key, c.byref(ptr), c.byref(length)) and ptr.value,
                f"Missing version resource {key}")
        return ptr, length.value

    fixed, size = query("\\")
    words = c.cast(fixed, c.POINTER(w.DWORD))
    # VS_FIXEDFILEINFO signature, dwFileFlagsMask and dwFileFlags (VS_FF_PRIVATEBUILD).
    require(size >= 52 and words[0] == 0xFEEF04BD and words[6] & words[7] & 0x8,
            "Refusing to launch a non-private build")
    tag, length = query(r"\StringFileInfo\040904b0\PrivateBuild")
    require(c.wstring_at(tag, length).rstrip("\0") == "MDREADER_TEST", "Expected MDREADER_TEST")


kernel = c.WinDLL("kernel32", use_last_error=True)
user = c.WinDLL("user32", use_last_error=True)
user.CreateDesktopW.restype = user.GetThreadDesktop.restype = w.HANDLE
user.FindWindowW.restype = w.HWND
user.SendMessageTimeoutW.argtypes = [
    w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT, c.POINTER(c.c_size_t)]
user.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]


class StartupInfo(c.Structure):
    _fields_ = [("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR),
                ("title", w.LPWSTR), ("geometry", w.DWORD * 7), ("flags", w.DWORD),
                ("show", w.WORD), ("reserved_size", w.WORD), ("reserved_data", w.LPVOID),
                ("std_handles", w.HANDLE * 3)]


class ProcessInfo(c.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]


@contextmanager
def private_desktop():
    # No global keyboard/mouse input and no switching the user's active desktop.
    original = w.HANDLE(user.GetThreadDesktop(kernel.GetCurrentThreadId()))
    name = f"MdReaderSmoke-{kernel.GetCurrentProcessId()}"
    desktop = w.HANDLE(user.CreateDesktopW(name, None, None, 0, 0x10000000, None))
    require(desktop, "Cannot create isolated test desktop")
    try:
        require(user.SetThreadDesktop(desktop), "Cannot attach to isolated test desktop")
        yield name
    finally:
        user.SetThreadDesktop(original)
        user.CloseDesktop(desktop)


def wait_for(predicate, message):
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.02)
    raise RuntimeError(message)


def owned_window(pid, window_class):
    hwnd = w.HWND(user.FindWindowW(window_class, None))
    owner = w.DWORD()
    if hwnd and user.GetWindowThreadProcessId(hwnd, c.byref(owner)) and owner.value == pid:
        return hwnd


class Reader:
    def __init__(self, pid):
        self.pid = pid
        self.hwnd = wait_for(lambda: owned_window(pid, "MdReaderTestWindow"),
                             "No isolated MdReaderTestWindow")

    def send(self, message, wp=0, lp=0):
        result = c.c_size_t()
        require(user.SendMessageTimeoutW(self.hwnd, message, wp, lp, 0x3, 3000, c.byref(result)),
                f"Window did not handle message {message:#x}")
        return result.value

    def expect(self, **values):
        fields = ("update", "tabs", "active", "source", "zoom", "popup")
        for key, expected in values.items():
            actual = self.send(0x8000 + 99, fields.index(key))  # MDREADER_TEST only
            require(actual == expected, f"{key}: expected {expected}, got {actual}")

    def wheel(self, delta):
        self.send(0x020A, ((delta & 0xffff) << 16) | 8)  # WM_MOUSEWHEEL, MK_CONTROL

    def click(self, target, double=False):
        # Centres in DIPs, measured from the right edge of the client area.
        dx, y = {"Aa": (190, 24), "mode": (266, 24), "-": (342, 80),
                 "value": (300, 80), "+": (258, 80), "reset": (206, 80)}[target]
        rect = w.RECT()
        require(user.GetClientRect(self.hwnd, c.byref(rect)), "Missing client area")
        scale = user.GetDpiForWindow(self.hwnd) / 96
        pos = (round(y * scale) << 16) | (rect.right - round(dx * scale))
        self.send(0x0200, 0, pos)  # WM_MOUSEMOVE
        self.send(0x0203 if double else 0x0201, 1, pos)  # WM_LBUTTONDBLCLK or WM_LBUTTONDOWN
        self.send(0x0202, 0, pos)  # WM_LBUTTONUP

    def close(self, answer=None):
        require(user.PostMessageW(self.hwnd, 0x0010, 0, 0), "WM_CLOSE failed")
        if answer is not None:
            dialog = wait_for(lambda: owned_window(self.pid, "#32770"), "Missing save prompt")
            require(user.GetDlgItem(dialog, answer), "Unexpected dialog")
            require(user.PostMessageW(dialog, 0x0111, answer, 0), "Could not answer save prompt")
            if answer == 2:  # IDCANCEL
                wait_for(lambda: user.IsWindowEnabled(self.hwnd), "Cancel did not restore editor")


@contextmanager
def launch(exe, document, desktop, theme):
    args = [str(exe), str(document)]
    if theme:
        args.append("--" + theme)
    command = c.create_unicode_buffer(subprocess.list2cmdline(args))
    startup = StartupInfo(cb=c.sizeof(StartupInfo), desktop=desktop, flags=1, show=4)
    child = ProcessInfo()
    require(kernel.CreateProcessW(str(exe), command, None, None, False, 0, None, str(exe.parent),
                                  c.byref(startup), c.byref(child)), "Test process could not start")
    handle = w.HANDLE(child.process)
    kernel.CloseHandle(w.HANDLE(child.thread))
    try:
        require(user.WaitForInputIdle(handle, 6000) == 0, "Editor failed to initialize")
        yield Reader(child.pid)
        require(kernel.WaitForSingleObject(handle, 6000) == 0,
                "Close blocked, possible accidental document edit")
        code = w.DWORD()
        require(kernel.GetExitCodeProcess(handle, c.byref(code)) and code.value == 0,
                f"Unexpected exit code {code.value:#x}")
    finally:
        if kernel.WaitForSingleObject(handle, 0) == 258:
            kernel.TerminateProcess(handle, 1)
            kernel.WaitForSingleObject(handle, 3000)
        kernel.CloseHandle(handle)


def run(exe, desktop):
    doc = exe.with_name("sample 文档.md")
    original = "# Smoke test\n\nKeep this text unchanged.\n".encode()
    doc.write_bytes(original)

    @contextmanager
    def check(label, zoom, theme, force_theme=False, dirty=False):
        print(f"Testing {label}", flush=True)
        with launch(exe, doc, desktop, theme if force_theme else None) as reader:
            reader.expect(tabs=1, active=0, update=0, popup=0)
            yield reader
            reader.expect(zoom=zoom)
            reader.close(7 if dirty else None)  # IDNO for the intentional unsaved edit
        require(doc.read_bytes() == original, f"{label}: fixture changed")
        state = exe.with_name(".test-state.txt").read_text(encoding="utf-8-sig")
        settings = dict(line.split("=", 1) for line in state.splitlines() if "=" in line)
        require(settings.get("zoom") == str(zoom) and settings.get("theme") == theme
                and doc.name in settings.get("last", ""), f"{label}: unexpected state {settings}")

    with check("light, Ctrl+wheel and partial deltas", 110, "light", True) as app:
        app.wheel(60)
        app.expect(zoom=100)
        app.wheel(60)

    with check("dark, restored zoom, repeated and double clicks", 130, "dark", True) as app:
        app.expect(zoom=110)
        app.click("Aa")
        app.expect(popup=1)
        app.click("+")
        app.click("+", double=True)
        app.click("value")
        app.expect(popup=1, zoom=130)
        app.click("+")
        app.click("-")
        app.send(0x0100, 0x1b)  # Escape
        app.expect(popup=0)

    with check("source mode, F1 input isolation and Escape", 120, "dark") as app:
        app.click("Aa")
        app.click("mode")
        app.expect(source=1, popup=0)
        app.send(0x0100, 0x70)  # F1
        app.expect(update=1)
        app.send(0x0102, ord("x"))  # WM_CHAR must not reach the document
        app.wheel(240)
        app.send(0x0100, 0x1b)
        app.expect(update=0, zoom=130)
        app.wheel(-120)

    with check("narrow window, reset and keep popup open", 110, "light", True) as app:
        scale = user.GetDpiForWindow(app.hwnd) / 96
        require(user.SetWindowPos(app.hwnd, None, 0, 0, round(460 * scale), round(280 * scale), 0x16),
                "Could not resize window")
        app.click("Aa")
        app.click("reset")
        app.expect(zoom=100, popup=1)
        app.click("+")

    for delta, disabled, enabled, expected in [(2400, "+", "-", 190), (-2400, "-", "+", 80)]:
        with check(f"zoom limit {disabled}", expected, "light") as app:
            app.wheel(delta)
            app.click("Aa")
            app.click(disabled)
            app.expect(zoom=200 if delta > 0 else 70, popup=1)
            app.click(enabled)

    with check("cancel close, continue, discard unsaved edit", 90, "light", dirty=True) as app:
        app.send(0x0102, ord("x"))
        app.close(2)
        app.wheel(120)
    print("Smoke tests passed")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: python tools/smoke.py <MDREADER_TEST exe>")
    with tempfile.TemporaryDirectory(prefix="MdReader-smoke-") as directory:
        target = Path(directory) / "MdReader.exe"
        shutil.copyfile(sys.argv[1], target)
        require_private_build(target)
        user.SetThreadDpiAwarenessContext(w.HANDLE(-4))  # PerMonitorV2
        with private_desktop() as desktop:
            run(target, desktop)
