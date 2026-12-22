#include "app.h"
#include "version.h"
#include "update-key.h"
#include <bcrypt.h>
#include <winhttp.h>
#include <shlobj.h>
#include <winver.h>
#include <atomic>
#include <array>
#include <string_view>

namespace {
using Bytes = std::string;
using Digest = std::array<BYTE, 32>;
constexpr DWORD maxExe = 16 * 1024 * 1024;
constexpr DWORD maxFeed = 4096;
constexpr wchar_t releases[] = L"https://github.com/cjbbt001/mdReader/releases/";
constexpr wchar_t prefix[] = L".MdReader-";
constexpr wchar_t eventPrefix[] = L"Local\\MdReader.Ready.";

struct Release {
    std::wstring version, notes;
    DWORD bytes = 0;
    Digest digest{};
    uint64_t number = 0;
};

struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~File() { if (h != INVALID_HANDLE_VALUE && h) CloseHandle(h); }
};

std::wstring self() {
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    return n && n < ARRAYSIZE(path) ? std::wstring(path, n) : L"";
}

std::wstring directory(const std::wstring& path) {
    return path.substr(0, path.rfind(L'\\') + 1);
}

bool readBytes(const std::wstring& path, DWORD limit, Bytes& data) {
    File f{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if (f.h == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(f.h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || info.nFileSizeLow > limit || !info.nFileSizeLow) return false;
    data.resize(info.nFileSizeLow);
    DWORD n;
    return ReadFile(f.h, data.data(), info.nFileSizeLow, &n, nullptr) && n == data.size();
}

bool writeBytes(const std::wstring& path, const Bytes& data) {
    File f{CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    DWORD n;
    return f.h != INVALID_HANDLE_VALUE && WriteFile(f.h, data.data(), (DWORD)data.size(), &n, nullptr)
        && n == data.size() && FlushFileBuffers(f.h);
}

template<size_t N>
bool decodeHex(std::string_view text, std::array<BYTE, N>& result) {
    if (text.size() != N * 2) return false;
    auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1;
    };
    for (size_t i = 0; i < N; ++i) {
        int hi = digit(text[i*2]), lo = digit(text[i*2+1]);
        if (hi < 0 || lo < 0) return false;
        result[i] = BYTE(hi*16 + lo);
    }
    return true;
}

bool sha256(std::string_view data, Digest& hash) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    bool ok = BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) >= 0 &&
              BCryptHashData(h, (PUCHAR)data.data(), (ULONG)data.size(), 0) >= 0 &&
              BCryptFinishHash(h, hash.data(), (ULONG)hash.size(), 0) >= 0;
    if (h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool signedByPublisher(std::string_view data, std::string_view signature) {
    std::array<BYTE,72> blob{};
    std::array<BYTE,64> sig{};
    Digest hash;
    const char* publicKey = MDREADER_UPDATE_KEY;
#ifdef MDREADER_TEST
    if (auto* key = getenv("MDREADER_TEST_PUBLIC_KEY")) publicKey = key;
#endif
    if (!decodeHex(publicKey, blob) || !decodeHex(signature, sig) || !sha256(data, hash)) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) < 0) return false;
    bool ok = BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob.data(),
                                  (ULONG)blob.size(), 0) >= 0 &&
              BCryptVerifySignature(key, nullptr, hash.data(), (ULONG)hash.size(),
                                    sig.data(), (ULONG)sig.size(), 0) >= 0;
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

// Three decimal components matching VS_FIXEDFILEINFO. Previews and suffixes are never installed.
uint64_t versionNumber(const std::wstring& value) {
    uint64_t result = 0;
    size_t i = 0;
    for (int part = 0; part < 3; ++part) {
        unsigned v = 0;
        size_t start = i;
        while (i < value.size() && value[i] >= L'0' && value[i] <= L'9') {
            v = v * 10 + (value[i++] - L'0');
            if (v > 65535) return 0;
        }
        if (i == start || (i > start+1 && value[start] == L'0')) return 0;
        if (part != 2 && (i == value.size() || value[i++] != L'.')) return 0;
        result = (result << 16) | v;
    }
    return i == value.size() ? result : 0;
}

uint64_t installedVersion() {
#ifdef MDREADER_TEST
    if (getenv("MDREADER_TEST_FEED")) return versionNumber(L"1.3.0");
#endif
    return versionNumber(MDREADER_VERSION);
}

bool parseRelease(std::string_view raw, Release& r) {
    std::string_view parts[5], rest = raw;
    for (auto& p : parts) {
        size_t nl = rest.find('\n');
        if (nl == rest.npos) return false;
        p = rest.substr(0,nl);
        rest.remove_prefix(nl+1);
    }
    if (rest.size() != 129 || rest.back() != '\n' || parts[0] != "MdReader-win64-v1" ||
        !signedByPublisher(raw.substr(0,raw.size()-rest.size()), rest.substr(0,128))) return false;
    r.version = widen(parts[1].data(), parts[1].size());
    r.number = versionNumber(r.version);
    if (!r.number || !decodeHex(parts[3], r.digest)) return false;
    r.bytes = 0;
    for (char c : parts[2]) {
        if (c < '0' || c > '9') return false;
        r.bytes = r.bytes*10 + c-'0';
        if (r.bytes > maxExe) return false;
    }
    if (!r.bytes || parts[4].find_first_of("\0\r", 0, 2) != parts[4].npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, parts[4].data(), (int)parts[4].size(),
                             nullptr, 0)) return false;
    r.notes = widen(parts[4].data(), parts[4].size());
    return true;
}

bool validExe(const std::wstring& path, const Release& r) {
    Bytes bytes;
    Digest digest;
    if (!readBytes(path, r.bytes, bytes) || bytes.size() != r.bytes ||
        !sha256(bytes, digest) || digest != r.digest || bytes.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    IMAGE_DOS_HEADER dos;
    memcpy(&dos, bytes.data(), sizeof dos);
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        (size_t)dos.e_lfanew + sizeof(IMAGE_NT_HEADERS64) > bytes.size()) return false;
    IMAGE_NT_HEADERS64 pe;
    memcpy(&pe, bytes.data()+dos.e_lfanew, sizeof pe);
    if (pe.Signature != IMAGE_NT_SIGNATURE || pe.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        pe.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size || size > maxExe) return false;
    std::vector<BYTE> info(size);
    VS_FIXEDFILEINFO* v = nullptr;
    UINT n;
    return GetFileVersionInfoW(path.c_str(), 0, size, info.data()) &&
        VerQueryValueW(info.data(), L"\\", (void**)&v, &n) && n >= sizeof(*v) &&
        (((uint64_t)v->dwFileVersionMS << 32) | v->dwFileVersionLS) == (r.number << 16);
}

struct Http {
    HINTERNET h;
    ~Http() { if (h) WinHttpCloseHandle(h); }
};
} // namespace

struct UpdateJob {
    HWND window;
    bool download;
    std::atomic<bool> cancelled{false}, done{false};
    Release release;
    Bytes manifest;
    std::wstring stage, error;
};

namespace {
// Keep updates separate from the permissive image loader. Follow only the GitHub HTTPS asset chain.
bool fetch(UpdateJob& job, std::wstring url, DWORD limit, Bytes& out) {
#ifdef MDREADER_TEST
    if (auto* fixture = _wgetenv(L"MDREADER_TEST_FEED"))
        return readBytes(std::wstring(fixture) + (job.download ? L"\\MdReader.exe" : L"\\update.txt"),
                         limit, out);
#endif
    Http session{WinHttpOpen(L"MdReader/" MDREADER_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             nullptr, nullptr, 0)};
    if (!session.h || !WinHttpSetTimeouts(session.h, 5000, 6000, 8000, 15000)) return false;
    const ULONGLONG deadline = GetTickCount64() + 90000;
    for (int i = 0; i < 5 && !job.cancelled; ++i) {
        URL_COMPONENTS u{};
        u.dwStructSize = sizeof u;
        u.dwHostNameLength = u.dwUrlPathLength = u.dwUserNameLength = u.dwPasswordLength = DWORD(-1);
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u) || u.nScheme != INTERNET_SCHEME_HTTPS ||
            u.nPort != 443 || u.dwUserNameLength || u.dwPasswordLength || !u.dwUrlPathLength) return false;
        const std::wstring host(u.lpszHostName, u.dwHostNameLength);
        if (host != L"github.com" && host != L"release-assets.githubusercontent.com" &&
            host != L"objects.githubusercontent.com") return false;
        Http conn{WinHttpConnect(session.h, host.c_str(), u.nPort, 0)};
        if (!conn.h) return false;
        Http req{WinHttpOpenRequest(conn.h, L"GET", u.lpszUrlPath, nullptr, nullptr, nullptr,
                                    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH)};
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        DWORD status = 0, n = sizeof status;
        if (!req.h || !WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy)
            || !WinHttpSendRequest(req.h, nullptr, 0, nullptr, 0, 0, 0)
            || !WinHttpReceiveResponse(req.h, nullptr)
            || !WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    nullptr, &status, &n, nullptr)) return false;
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            wchar_t location[8192];
            n = sizeof location;
            if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_LOCATION, nullptr, location, &n, nullptr)) return false;
            url.assign(location);
            continue;
        }
        if (status == 404 && !job.download) job.error = L"发布页暂无可验证的更新清单。";
        if (status != 200) return false;
        char chunk[32768];
        int last = 0;
        while (!job.cancelled && GetTickCount64() < deadline) {
            if (!WinHttpReadData(req.h, chunk, sizeof chunk, &n) || out.size()+n > limit) return false;
            if (!n) return !out.empty();
            out.append(chunk, n);
            int progress = (int)(out.size()*100/limit);
            if (job.download && last != progress) {
                last = progress;
                PostMessageW(job.window, WM_UPDATE_PROGRESS, progress, 0);
            }
        }
        return false;
    }
    return false;
}

bool acceptAttachment(const std::wstring& path, const std::wstring& url) {
#ifdef MDREADER_TEST
    if (getenv("MDREADER_TEST_FEED")) return true; // local fixtures only
#endif
    ComPtr<IAttachmentExecute> att;
    return SUCCEEDED(CoCreateInstance(CLSID_AttachmentServices, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(att.put()))) &&
           SUCCEEDED(att->SetLocalPath(path.c_str())) && SUCCEEDED(att->SetSource(url.c_str())) &&
           SUCCEEDED(att->Save());
}

void discardStage(const std::wstring& stage) {
    if (stage.empty() || (GetFileAttributesW(stage.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    DeleteFileW((stage + L"\\update.txt").c_str());
    DeleteFileW((stage + L"\\new.exe").c_str());
    DeleteFileW((stage + L"\\apply.exe").c_str());
    RemoveDirectoryW(stage.c_str());
}

void checkOrDownload(UpdateJob& job) {
    Release& r = job.release;
    job.error = L"无法连接 GitHub，请检查网络后重试。";
    if (!job.download && !fetch(job, std::wstring(releases)+L"latest/download/update.txt",
                                maxFeed, job.manifest)) return;
    if (!parseRelease(job.manifest, r) || r.number < installedVersion()) {
        job.error = L"更新清单签名无效、版本过旧或格式不正确。";
        return;
    }
    if (!job.download) { job.error.clear(); return; }
    if (r.number == installedVersion()) { job.error = L"该版本已安装。"; return; }
    std::wstring exe = self(), dir = directory(exe);
    GUID guid;
    wchar_t id[40];
    job.error = L"请在可写目录使用 MdReader.exe，或从发布页手动下载。";
    if (dir.empty() || _wcsicmp(exe.c_str()+dir.size(), L"MdReader.exe") ||
        (GetFileAttributesW(exe.c_str()) & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, ARRAYSIZE(id))) return;
    std::wstring stage = dir + prefix + id;
    if (!CreateDirectoryW(stage.c_str(), nullptr)) return;
    job.stage = stage;
    const std::wstring url = std::wstring(releases)+L"download/v"+r.version+L"/MdReader.exe";
    Bytes data;
    job.error = L"下载失败，请检查网络或稍后重试。";
    if (!fetch(job,url,r.bytes,data) || job.cancelled) return;
    Digest hash;
    job.error = L"下载文件不完整或校验失败，已停止更新。";
    if (data.size() != r.bytes || !sha256(data,hash) || hash != r.digest) return;
    const std::wstring path = stage+L"\\new.exe";
    job.error = L"无法写入更新文件，请检查磁盘空间和目录权限。";
    if (!writeBytes(stage+L"\\update.txt",job.manifest) || !writeBytes(path,data)) return;
    job.error = L"系统安全检查或版本校验未通过，已停止更新。";
    if (!acceptAttachment(path,url) || !validExe(path,r)) return;
    job.error.clear();
}

DWORD WINAPI runJob(void* param) {
    auto& job = *static_cast<UpdateJob*>(param);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    checkOrDownload(job);
    if (SUCCEEDED(hr)) CoUninitialize();
    HWND window = job.window;
    job.done = true;
    PostMessageW(window, WM_UPDATE_DONE, 0, 0);
    return 0;
}
} // namespace

void startUpdateJob(App& app, bool download) {
    UpdateState& u = app.update;
    if (u.job) return;
    auto* job = new UpdateJob{};
    job->window = app.hwnd;
    job->download = download;
    if (download) job->manifest = u.manifest;
    u.job = job;
    u.progress = 0;
    u.page = download ? UpdatePage::Downloading : UpdatePage::Checking;
    HANDLE thread = CreateThread(nullptr, 0, runJob, job, 0, nullptr);
    if (thread) CloseHandle(thread);
    else {
        delete job;
        u.job = nullptr;
        u.page = UpdatePage::Error;
        u.error = L"无法启动更新任务，请稍后重试。";
    }
}

void finishUpdateJob(App& app) {
    UpdateState& u = app.update;
    auto* j = u.job;
    if (!j || !j->done) return;
    if (j->cancelled || !j->error.empty()) {
        discardStage(j->stage);
        u.page = j->cancelled ? UpdatePage::Closed : UpdatePage::Error;
        u.error = std::move(j->error);
    } else if (j->download) {
        u.stage = std::move(j->stage);
        u.page = UpdatePage::Ready;
    } else {
        u.manifest = std::move(j->manifest);
        u.version = std::move(j->release.version);
        u.notes = std::move(j->release.notes);
        u.page = j->release.number == installedVersion() ? UpdatePage::Current : UpdatePage::Available;
    }
    delete j;
    u.job = nullptr;
    u.focus = 1;
    u.hover = 0;
    InvalidateRect(app.hwnd, nullptr, FALSE);
    if (u.closeWhenIdle) {
        u.closeWhenIdle = false;
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    }
}

void cancelUpdate(App& app) {
    UpdateState& u = app.update;
    if (u.job) u.job->cancelled = true;
    discardStage(u.stage);
    u.stage.clear();
    u.page = u.job ? UpdatePage::Cancelling : UpdatePage::Closed;
    u.installing = false;
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

namespace {
bool validToken(const std::wstring& token) {
    GUID g;
    return token.size() == 38 && token.front() == L'{' && token.back() == L'}'
        && SUCCEEDED(CLSIDFromString(token.c_str(), &g));
}

bool sameImage(const std::wstring& a, const std::wstring& b) {
    Bytes x, y;
    return readBytes(a,maxExe,x) && readBytes(b,maxExe,y) && x == y;
}

HANDLE spawn(const std::wstring& exe, const std::wstring& args) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    auto cmd = L"\"" + exe + L"\" " + args;
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        directory(exe).c_str(), &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

// A new window alone is not success. Wait for Direct2D and the first document frame.
enum class Startup { Failed, Ready, Pending };
Startup restart(const std::wstring& exe, const std::wstring& token, HANDLE ready, bool rollback = false) {
    ResetEvent(ready);
    File child{spawn(exe,(rollback ? L"--after-rollback " : L"--after-update ")+token)};
    if (!child.h) return Startup::Failed;
    HANDLE handles[] = {ready,child.h};
    DWORD result = WaitForMultipleObjects(2,handles,FALSE,60000);
    if (result == WAIT_OBJECT_0) return Startup::Ready;
    // A slow startup still owns the executable. Never terminate a running editor.
    return WaitForSingleObject(child.h,0) == WAIT_OBJECT_0 ? Startup::Failed : Startup::Pending;
}
} // namespace

bool launchUpdateHelper(App& app) {
    auto& u = app.update;
    auto exe = self();
    auto helper = u.stage + L"\\apply.exe";
    Release release;
    if (u.stage.empty() || (GetFileAttributesW(u.stage.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (GetFileAttributesW(exe.c_str()) & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !parseRelease(u.manifest,release) ||
        release.number <= installedVersion() || !validExe(u.stage+L"\\new.exe",release) ||
        !CopyFileW(exe.c_str(),helper.c_str(),TRUE)) return false;
    // Hold a read-only handle until CreateProcess has mapped our exact copy.
    File lock{CreateFileW(helper.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (lock.h == INVALID_HANDLE_VALUE || !sameImage(helper,exe)) return false;
    File process{spawn(helper,L"--apply-update "+std::to_wstring(GetCurrentProcessId()))};
    return process.h != nullptr;
}

int applyUpdate(DWORD pid) {
    // Never take arbitrary file names or commands from the command line.
    const auto helper = self();
    auto stage = directory(helper);
    if (!pid || stage.empty() || helper != stage+L"apply.exe") return 1;
    stage.pop_back();
    auto dir = directory(stage);
    auto name = stage.substr(dir.size());
    if (!name.starts_with(prefix) || (GetFileAttributesW(stage.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) return 1;
    auto token = name.substr(wcslen(prefix));
    if (!validToken(token)) return 1;
    const auto exe = dir+L"MdReader.exe", next = stage+L"\\new.exe", old = stage+L"\\old.exe";
    File parent{OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)};
    if (parent.h && WaitForSingleObject(parent.h,0) == WAIT_TIMEOUT) {
        wchar_t image[32768];
        DWORD n = ARRAYSIZE(image);
        if (QueryFullProcessImageNameW(parent.h,0,image,&n) && _wcsicmp(exe.c_str(),image)) return 1;
        if (WaitForSingleObject(parent.h,30000) != WAIT_OBJECT_0) {
            MessageBoxW(nullptr,L"原程序未退出，已停止更新。",L"MdReader",MB_ICONWARNING);
            return 1;
        }
    }
    File ready{CreateEventW(nullptr,TRUE,FALSE,(eventPrefix+token).c_str())};
    if (!ready.h || GetLastError() == ERROR_ALREADY_EXISTS || !sameImage(exe, helper)) {
        MessageBoxW(nullptr,L"无法核对原程序，已停止更新。请重新打开 MdReader。",L"MdReader",MB_ICONERROR);
        return 1;
    }
    Release release;
    Bytes manifest;
    bool verified = readBytes(stage+L"\\update.txt",maxFeed,manifest) &&
        parseRelease(manifest,release) && release.number > installedVersion() &&
        validExe(next,release);
    bool replaced = false;
    if (verified) {
        for (int i = 0; i < 20; ++i) {
            replaced = ReplaceFileW(exe.c_str(),next.c_str(),old.c_str(),0,nullptr,nullptr) != FALSE;
            if (replaced || GetLastError() != ERROR_SHARING_VIOLATION) break;
            Sleep(100);
        }
    }
    Startup launched = Startup::Failed;
    if (replaced) {
        File lock{CreateFileW(exe.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
        if (lock.h != INVALID_HANDLE_VALUE && validExe(exe,release)) launched = restart(exe,token,ready.h);
    }
    if (launched == Startup::Ready) {
        DeleteFileW(old.c_str());
    } else if (launched == Startup::Pending) {
        MessageBoxW(nullptr,(L"新版启动时间较长，旧版备份已保留在\n"+old).c_str(),L"MdReader",MB_ICONWARNING);
    } else {
        // ReplaceFile can move the original to the backup even when the final rename fails.
        if (!sameImage(exe,helper) && sameImage(old,helper))
            MoveFileExW(old.c_str(),exe.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
        if (!sameImage(exe,helper) || restart(exe,token,ready.h,true) == Startup::Failed) {
            MessageBoxW(nullptr,(L"更新失败，请从发布页重新下载。备份目录为\n"+stage).c_str(),L"MdReader",MB_ICONERROR);
            return 1;
        }
    }
    DeleteFileW((stage+L"\\update.txt").c_str());
    DeleteFileW(next.c_str());
    return launched == Startup::Ready ? 0 : 1;
}

void prepareUpdateRestart(App& app, const wchar_t* token) {
    if (!validToken(token)) return;
    HANDLE event = OpenEventW(EVENT_MODIFY_STATE,FALSE,(std::wstring(eventPrefix)+token).c_str());
    if (!event) return;
    app.update.ready = event;
    app.update.token = token;
}

void updateFirstPaint(App& app) {
    UpdateState& u = app.update;
    if (!u.ready) return;
    SetEvent(u.ready);
    CloseHandle(u.ready);
    u.ready = nullptr;
    SetTimer(app.hwnd,UPDATE_CLEANUP_TIMER,500,nullptr);
}

void cleanupUpdateHelper(App& app) {
    auto& token = app.update.token;
    static int attempts = 0;
    if (!token.empty()) {
        const auto stage = directory(self()) + prefix + token;
        if (!(GetFileAttributesW(stage.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) {
            DeleteFileW((stage+L"\\apply.exe").c_str());
            if (!RemoveDirectoryW(stage.c_str()) && ++attempts < 20) return;
        }
    }
    KillTimer(app.hwnd,UPDATE_CLEANUP_TIMER);
    token.clear();
}
