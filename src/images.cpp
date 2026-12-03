#include "app.h"
#include <wincodec.h>
#include <shlwapi.h>
#include <winhttp.h>
#include <atomic>
#include <condition_variable>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <vector>

#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_GZIP
#define WINHTTP_DECOMPRESSION_FLAG_GZIP 0x00000001
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_DEFLATE
#define WINHTTP_DECOMPRESSION_FLAG_DEFLATE 0x00000002
#endif
#ifndef WINHTTP_OPTION_IPV6_FAST_FALLBACK
#define WINHTTP_OPTION_IPV6_FAST_FALLBACK 134
#endif

namespace {

constexpr size_t kMaxRemoteBytes = 24 * 1024 * 1024;
constexpr UINT kMaxImageDim = 16384;
constexpr uint64_t kMaxImagePixels = 64000000;
constexpr int kMaxNetDownloads = 4;
constexpr wchar_t kUserAgent[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    L"(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
constexpr wchar_t kAcceptHeader[] =
    L"Accept: image/webp,image/png,image/jpeg,image/gif,*/*;q=0.8";

struct ImgEntry {
    ComPtr<ID2D1Bitmap> bmp;
    UINT w = 0, h = 0;
    bool ready = false;
    bool failed = false;
    bool pending = false;
};

struct Decoded {
    std::wstring path;
    UINT w = 0, h = 0;
    std::vector<BYTE> px;
    bool ok = false;
};

std::unordered_map<std::wstring, ImgEntry>& cache() {
    static std::unordered_map<std::wstring, ImgEntry> c;
    return c;
}

std::mutex& mu() {
    static std::mutex m;
    return m;
}

std::vector<Decoded*>& done() {
    static std::vector<Decoded*> d;
    return d;
}

HWND g_notify = nullptr;

bool isHttpUrl(const std::wstring& s) {
    return _wcsnicmp(s.c_str(), L"https://", 8) == 0 ||
           _wcsnicmp(s.c_str(), L"http://", 7) == 0;
}

struct NetSlot {
    static std::mutex& lock() { static std::mutex m; return m; }
    static std::condition_variable& cv() { static std::condition_variable c; return c; }
    static int& active() { static int n = 0; return n; }

    NetSlot() {
        std::unique_lock<std::mutex> g(lock());
        cv().wait(g, [] { return active() < kMaxNetDownloads; });
        ++active();
    }
    ~NetSlot() {
        {
            std::lock_guard<std::mutex> g(lock());
            --active();
        }
        cv().notify_one();
    }
};

std::wstring trimSpaces(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return {};
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::wstring normalizeHttpUrl(const std::wstring& raw) {
    std::wstring s = trimSpaces(raw);
    if (!isHttpUrl(s)) return {};
    size_t hash = s.find(L'#');
    if (hash != std::wstring::npos) s.resize(hash);
    for (wchar_t ch : s) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\0') return {};
    }
    int need = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string utf8((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), utf8.data(), need, nullptr, nullptr);

    static const wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(utf8.size());
    for (unsigned char b : utf8) {
        bool encode = (b <= 0x20 || b >= 0x7F || b == '"' || b == '<' || b == '>' ||
                       b == '\\' || b == '^' || b == '`' || b == '{' || b == '|' || b == '}');
        if (encode) {
            out.push_back(L'%');
            out.push_back(kHex[(b >> 4) & 0xF]);
            out.push_back(kHex[b & 0xF]);
        } else {
            out.push_back((wchar_t)b);
        }
    }
    return out;
}

std::wstring originReferer(const std::wstring& url) {
    size_t sep = url.find(L"://");
    if (sep == std::wstring::npos) return {};
    size_t slash = url.find(L'/', sep + 3);
    if (slash == std::wstring::npos) return url + L"/";
    return url.substr(0, slash + 1);
}

std::wstring extractHost(const std::wstring& url) {
    size_t sep = url.find(L"://");
    if (sep == std::wstring::npos) return {};
    size_t start = sep + 3;
    size_t end = url.find_first_of(L"/?#", start);
    std::wstring authority = (end == std::wstring::npos) ? url.substr(start) : url.substr(start, end - start);
    size_t at = authority.rfind(L'@');
    if (at != std::wstring::npos) authority = authority.substr(at + 1);
    if (!authority.empty() && authority.front() == L'[') {
        size_t close = authority.find(L']');
        if (close != std::wstring::npos) return authority.substr(1, close - 1);
    }
    size_t colon = authority.rfind(L':');
    if (colon != std::wstring::npos) authority.resize(colon);
    return authority;
}

bool wildcardMatchI(const wchar_t* pat, const wchar_t* str) {
    const wchar_t* star = nullptr;
    const wchar_t* ss = str;
    while (*str) {
        if (*pat == L'*') {
            star = pat++;
            ss = str;
        } else if (*pat == L'?' || towlower(*pat) == towlower(*str)) {
            ++pat;
            ++str;
        } else if (star) {
            pat = star + 1;
            str = ++ss;
        } else {
            return false;
        }
    }
    while (*pat == L'*') ++pat;
    return *pat == L'\0';
}

bool matchesBypassList(const std::wstring& host, const wchar_t* bypass) {
    if (!bypass || !*bypass || host.empty()) return false;
    std::wstring list(bypass);
    size_t pos = 0;
    while (pos < list.size()) {
        size_t next = list.find_first_of(L";, ", pos);
        if (next == std::wstring::npos) next = list.size();
        std::wstring rule = trimSpaces(list.substr(pos, next - pos));
        pos = next + 1;
        if (rule.empty()) continue;
        if (_wcsicmp(rule.c_str(), L"<local>") == 0) {
            if (host.find(L'.') == std::wstring::npos) return true;
            continue;
        }
        size_t sep = rule.find(L"://");
        if (sep != std::wstring::npos) rule = rule.substr(sep + 3);
        size_t colon = rule.rfind(L':');
        if (colon != std::wstring::npos && rule.find(L']') == std::wstring::npos)
            rule.resize(colon);
        if (!rule.empty() && wildcardMatchI(rule.c_str(), host.c_str())) return true;
    }
    return false;
}

std::wstring ensureProxyScheme(std::wstring val, const wchar_t* defaultScheme) {
    val = trimSpaces(val);
    if (val.empty()) return {};
    if (val.find(L"://") != std::wstring::npos) return val;
    return std::wstring(defaultScheme) + val;
}

std::wstring parseProxyForScheme(const wchar_t* raw, bool isHttps) {
    if (!raw || !*raw) return {};
    std::wstring s(raw);
    std::wstring exact, httpFallback, socksFallback, bare;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t next = s.find_first_of(L"; ", pos);
        if (next == std::wstring::npos) next = s.size();
        std::wstring tok = trimSpaces(s.substr(pos, next - pos));
        pos = next + 1;
        if (tok.empty()) continue;
        if (_wcsicmp(tok.c_str(), L"DIRECT") == 0) continue;
        size_t eq = tok.find(L'=');
        if (eq == std::wstring::npos) {
            if (bare.empty()) bare = ensureProxyScheme(tok, L"http://");
        } else {
            std::wstring key = trimSpaces(tok.substr(0, eq));
            std::wstring val = trimSpaces(tok.substr(eq + 1));
            if (val.empty()) continue;
            if ((isHttps && _wcsicmp(key.c_str(), L"https") == 0) ||
                (!isHttps && _wcsicmp(key.c_str(), L"http") == 0)) {
                exact = ensureProxyScheme(val, L"http://");
            } else if (_wcsicmp(key.c_str(), L"http") == 0) {
                httpFallback = ensureProxyScheme(val, L"http://");
            } else if (_wcsnicmp(key.c_str(), L"socks", 5) == 0) {
                socksFallback = ensureProxyScheme(val, L"socks5h://");
            }
        }
    }
    if (!exact.empty()) return exact;
    if (!bare.empty()) return bare;
    if (!httpFallback.empty()) return httpFallback;
    return socksFallback;
}

std::wstring resolveSystemProxy(const std::wstring& url) {
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie = {};
    if (!WinHttpGetIEProxyConfigForCurrentUser(&ie)) return {};

    bool isHttps = (_wcsnicmp(url.c_str(), L"https://", 8) == 0);
    std::wstring result;
    if (ie.lpszProxy && *ie.lpszProxy) {
        std::wstring host = extractHost(url);
        if (!matchesBypassList(host, ie.lpszProxyBypass))
            result = parseProxyForScheme(ie.lpszProxy, isHttps);
    } else if (ie.lpszAutoConfigUrl && *ie.lpszAutoConfigUrl) {
        HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) {
            WinHttpSetTimeouts(session, 3000, 3000, 3000, 3000);
            WINHTTP_AUTOPROXY_OPTIONS opts = {};
            opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
            opts.lpszAutoConfigUrl = ie.lpszAutoConfigUrl;
            opts.fAutoLogonIfChallenged = TRUE;
            WINHTTP_PROXY_INFO pinfo = {};
            if (WinHttpGetProxyForUrl(session, url.c_str(), &opts, &pinfo)) {
                if (pinfo.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY && pinfo.lpszProxy)
                    result = parseProxyForScheme(pinfo.lpszProxy, isHttps);
                if (pinfo.lpszProxy) GlobalFree(pinfo.lpszProxy);
                if (pinfo.lpszProxyBypass) GlobalFree(pinfo.lpszProxyBypass);
            }
            WinHttpCloseHandle(session);
        }
    }

    if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
    if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
    if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
    return result;
}

const std::wstring& systemCurlPath() {
    static std::wstring path = [] {
        wchar_t sysDir[MAX_PATH] = L"";
        UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (n > 0 && n < MAX_PATH - 10) {
            std::wstring p(sysDir, n);
            p += L"\\curl.exe";
            DWORD attr = GetFileAttributesW(p.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
                return p;
        }
        return std::wstring();
    }();
    return path;
}

std::wstring quoteArg(const std::wstring& arg) {
    std::wstring out;
    out.reserve(arg.size() + 2);
    out.push_back(L'"');
    size_t bs = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++bs;
        } else if (ch == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            if (bs) { out.append(bs, L'\\'); bs = 0; }
            out.push_back(ch);
        }
    }
    if (bs) out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}

bool fetchWithCurl(const std::wstring& url, const std::wstring& proxy,
                   const std::wstring& referer, const wchar_t* acceptHeader,
                   bool revokeBestEffort, std::vector<BYTE>& out, DWORD* exitCodeOut) {
    if (exitCodeOut) *exitCodeOut = 1;
    const std::wstring& curl = systemCurlPath();
    if (curl.empty()) return false;

    std::wstring cmd = quoteArg(curl);
    cmd += L" -s -S -f -L -g --max-redirs 8"
           L" --proto =http,https --proto-redir =http,https"
           L" --compressed --connect-timeout 10 --max-time 25"
           L" --max-filesize 25165824";
    if (revokeBestEffort) cmd += L" --ssl-revoke-best-effort";
    cmd += L" -A ";
    cmd += quoteArg(kUserAgent);
    if (acceptHeader && *acceptHeader) {
        cmd += L" -H ";
        cmd += quoteArg(acceptHeader);
    }
    if (!referer.empty()) {
        cmd += L" -e ";
        cmd += quoteArg(referer);
    }
    if (!proxy.empty()) {
        cmd += L" --proxy ";
        cmd += quoteArg(proxy);
    }
    cmd += L" -- ";
    cmd += quoteArg(url);

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE outRead = nullptr, outWrite = nullptr;
    if (!CreatePipe(&outRead, &outWrite, &sa, 0)) return false;
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul == INVALID_HANDLE_VALUE) {
        CloseHandle(outRead);
        CloseHandle(outWrite);
        return false;
    }

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul;
    si.hStdOutput = outWrite;
    si.hStdError = nul;

    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    BOOL created = CreateProcessW(curl.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(outWrite);
    CloseHandle(nul);
    if (!created) {
        CloseHandle(outRead);
        return false;
    }

    out.clear();
    BYTE buf[65536];
    DWORD read = 0;
    bool overflow = false;
    while (ReadFile(outRead, buf, sizeof(buf), &read, nullptr) && read > 0) {
        if (out.size() + read > kMaxRemoteBytes) {
            overflow = true;
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        out.insert(out.end(), buf, buf + read);
    }
    CloseHandle(outRead);

    DWORD wait = WaitForSingleObject(pi.hProcess, 5000);
    DWORD exitCode = 1;
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
    } else {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exitCodeOut) *exitCodeOut = exitCode;
    if (overflow || exitCode != 0 || out.empty()) {
        out.clear();
        return false;
    }
    return true;
}

bool fetchWithWinHttp(const std::wstring& url, const std::wstring& referer,
                      const wchar_t* acceptHeader, std::vector<BYTE>& out,
                      DWORD* httpStatusOut) {
    if (httpStatusOut) *httpStatusOut = 0;
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = L"";
    std::vector<wchar_t> path(url.size() + 2, L'\0');
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path.data();
    uc.dwUrlPathLength = (DWORD)path.size();
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc) || !uc.dwHostNameLength)
        return false;

    HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) return false;

    WinHttpSetTimeouts(session, 5000, 6000, 10000, 20000);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
    WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
    BOOL fastFallback = TRUE;
    WinHttpSetOption(session, WINHTTP_OPTION_IPV6_FAST_FALLBACK, &fastFallback, sizeof(fastFallback));

    bool ok = false;
    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (connect) {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        const wchar_t* reqPath = uc.dwUrlPathLength ? path.data() : L"/";
        HINTERNET request = WinHttpOpenRequest(connect, L"GET", reqPath, nullptr,
                                               referer.empty() ? WINHTTP_NO_REFERER : referer.c_str(),
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (request) {
            if (acceptHeader && *acceptHeader) {
                std::wstring accept = std::wstring(acceptHeader) + L"\r\n";
                WinHttpAddRequestHeaders(request, accept.c_str(), (DWORD)-1,
                                         WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            }
            if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request, nullptr)) {
                DWORD status = 0, sz = sizeof(status);
                if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
                    if (httpStatusOut) *httpStatusOut = status;
                    if (status >= 200 && status < 300) {
                        out.clear();
                        for (;;) {
                            DWORD avail = 0;
                            if (!WinHttpQueryDataAvailable(request, &avail)) break;
                            if (avail == 0) { ok = !out.empty(); break; }
                            if (out.size() + avail > kMaxRemoteBytes) { out.clear(); break; }
                            size_t offset = out.size();
                            out.resize(offset + avail);
                            DWORD read = 0;
                            if (!WinHttpReadData(request, out.data() + offset, avail, &read)) {
                                out.clear();
                                break;
                            }
                            out.resize(offset + read);
                            if (read == 0) { ok = !out.empty(); break; }
                        }
                    }
                }
            }
            WinHttpCloseHandle(request);
        }
        WinHttpCloseHandle(connect);
    }
    WinHttpCloseHandle(session);
    return ok;
}

bool downloadHttpBytes(const std::wstring& rawUrl, const wchar_t* acceptHeader,
                       std::vector<BYTE>& out) {
    std::wstring url = normalizeHttpUrl(rawUrl);
    if (url.empty()) return false;

    NetSlot slot;
    std::wstring proxy = resolveSystemProxy(url);
    std::wstring referer = originReferer(url);

    static std::atomic<bool> curlSupportsRevokeFlag{true};
    if (!systemCurlPath().empty()) {
        DWORD code = 0;
        bool useRevoke = curlSupportsRevokeFlag.load(std::memory_order_relaxed);
        if (fetchWithCurl(url, proxy, {}, acceptHeader, useRevoke, out, &code)) return true;
        if (code == 2 && useRevoke) {
            curlSupportsRevokeFlag.store(false, std::memory_order_relaxed);
            useRevoke = false;
            if (fetchWithCurl(url, proxy, {}, acceptHeader, false, out, &code)) return true;
        }
        if (code == 22) {
            // HTTP error (e.g. 403 hotlink check): retry with same-origin Referer
            if (!referer.empty() && fetchWithCurl(url, proxy, referer, acceptHeader, useRevoke, out, &code))
                return true;
        } else {
            // Transient network / TLS handshake error (e.g. cold TUN/proxy connection): retry once
            Sleep(300);
            if (fetchWithCurl(url, proxy, {}, acceptHeader, useRevoke, out, &code)) return true;
            if (code == 22 && !referer.empty() &&
                fetchWithCurl(url, proxy, referer, acceptHeader, useRevoke, out, &code))
                return true;
        }
    }

    DWORD status = 0;
    if (fetchWithWinHttp(url, {}, acceptHeader, out, &status)) return true;
    out.clear();
    if ((status == 401 || status == 403) && !referer.empty() &&
        fetchWithWinHttp(url, referer, acceptHeader, out, &status))
        return true;
    out.clear();
    return false;
}

bool downloadRemoteImage(const std::wstring& rawUrl, std::vector<BYTE>& out) {
    return downloadHttpBytes(rawUrl, kAcceptHeader, out);
}

void decodeFromDecoder(IWICImagingFactory* factory, IWICBitmapDecoder* dec, Decoded* out) {
    IWICBitmapFrameDecode* frame = nullptr;
    if (FAILED(dec->GetFrame(0, &frame))) return;
    IWICFormatConverter* conv = nullptr;
    if (SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(conv->GetSize(&w, &h)) && w && h &&
            w <= kMaxImageDim && h <= kMaxImageDim && (uint64_t)w * h <= kMaxImagePixels) {
            const UINT stride = w * 4;
            out->px.resize((size_t)stride * h);
            if (SUCCEEDED(conv->CopyPixels(nullptr, stride, (UINT)out->px.size(),
                                           out->px.data()))) {
                out->w = w;
                out->h = h;
                out->ok = true;
            }
        }
    }
    if (conv) conv->Release();
    frame->Release();
}

void decodeThread(std::wstring path) {
    Decoded* out = new Decoded();
    out->path = path;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    IWICImagingFactory* factory = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory)))) {
        IWICBitmapDecoder* dec = nullptr;
        if (isHttpUrl(path)) {
            std::vector<BYTE> bytes;
            if (downloadRemoteImage(path, bytes) && !bytes.empty()) {
                IWICStream* stream = nullptr;
                if (SUCCEEDED(factory->CreateStream(&stream))) {
                    if (SUCCEEDED(stream->InitializeFromMemory(bytes.data(), (DWORD)bytes.size())) &&
                        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr,
                                                                   WICDecodeMetadataCacheOnLoad, &dec))) {
                        decodeFromDecoder(factory, dec, out);
                        dec->Release();
                    }
                    stream->Release();
                }
            }
        } else if (SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                                WICDecodeMetadataCacheOnLoad, &dec))) {
            decodeFromDecoder(factory, dec, out);
            dec->Release();
        }
        factory->Release();
    }
    CoUninitialize();

    {
        std::lock_guard<std::mutex> lock(mu());
        done().push_back(out);
    }
    if (g_notify) PostMessageW(g_notify, WM_APP_IMAGE, 0, 0);
}

}  // namespace

std::wstring resolveImagePath(const Tab& t, const std::wstring& src) {
    if (src.empty()) return std::wstring();
    std::wstring s = src;
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return {};
    size_t b = s.find_last_not_of(L" \t\r\n");
    s = s.substr(a, b - a + 1);
    if (s.size() >= 2 && s.front() == L'<' && s.back() == L'>')
        s = s.substr(1, s.size() - 2);
    if (s.rfind(L"//", 0) == 0 && s.size() > 2 && s[2] != L'/')
        return L"https:" + s;
    if (isHttpUrl(s)) return s;
    if (_wcsnicmp(s.c_str(), L"file://", 7) == 0) {
        wchar_t buf[1024] = L"";
        DWORD len = 1024;
        if (SUCCEEDED(PathCreateFromUrlW(s.c_str(), buf, &len, 0))) return buf;
        s = s.substr(7);
    } else {
        DWORD len = (DWORD)s.size() + 1;
        std::wstring unescaped(len, L'\0');
        if (SUCCEEDED(UrlUnescapeW(const_cast<wchar_t*>(s.c_str()), unescaped.data(), &len, URL_UNESCAPE_AS_UTF8))) {
            unescaped.resize(len);
            s = std::move(unescaped);
        }
    }
    for (wchar_t& ch : s) if (ch == L'/') ch = L'\\';
    if (t.path.empty() && !t.draftImgDir.empty() && _wcsnicmp(s.c_str(), L".draft\\", 7) == 0)
        return t.draftImgDir + s.substr(7);
    if ((s.size() >= 2 && s[1] == L':') || (s.size() >= 2 && s[0] == L'\\' && s[1] == L'\\'))
        return s;
    size_t slash = t.path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return s;
    std::wstring joined = t.path.substr(0, slash + 1) + s;
    wchar_t full[1024];
    if (GetFullPathNameW(joined.c_str(), 1024, full, nullptr)) return full;
    return joined;
}

bool imageInfo(const std::wstring& path, UINT* w, UINT* h, int* state) {
    auto it = cache().find(path);
    if (it == cache().end()) {
        if (state) *state = 0;
        return false;
    }
    if (state) *state = it->second.ready ? 1 : (it->second.failed ? 2 : 0);
    *w = it->second.w;
    *h = it->second.h;
    return it->second.ready;
}

void requestImage(App& app, const std::wstring& path) {
    if (path.empty()) return;
    ImgEntry& e = cache()[path];
    if (e.ready || e.failed || e.pending) return;
    e.pending = true;
    g_notify = app.hwnd;
    std::thread(decodeThread, path).detach();
}

ID2D1Bitmap* imageBitmap(const std::wstring& path) {
    auto it = cache().find(path);
    if (it == cache().end() || !it->second.ready) return nullptr;
    return it->second.bmp.get();
}

void imageReleaseDeviceResources() {
    for (auto& kv : cache()) {
        kv.second.bmp.reset();
        if (kv.second.ready) kv.second.ready = false;
    }
}

void imageRetryFailed() {
    for (auto& kv : cache()) {
        if (kv.second.failed && !kv.second.pending) kv.second.failed = false;
    }
}

void imagePoll(App& app) {
    std::vector<Decoded*> items;
    {
        std::lock_guard<std::mutex> lock(mu());
        items.swap(done());
    }
    bool changed = false;
    for (Decoded* d : items) {
        ImgEntry& e = cache()[d->path];
        e.pending = false;
        e.w = d->w;
        e.h = d->h;
        if (d->ok && !app.rt) createTarget(app);
        if (!d->ok || !app.rt) {
            e.failed = true;
        } else {
            D2D1_BITMAP_PROPERTIES props = {};
            props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
            props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
            props.dpiX = 96.f;
            props.dpiY = 96.f;
            ComPtr<ID2D1Bitmap> bmp;
            if (SUCCEEDED(app.rt->CreateBitmap(D2D1_SIZE_U{d->w, d->h}, d->px.data(), d->w * 4,
                                               &props, bmp.put()))) {
                e.bmp = std::move(bmp);
                e.ready = true;
                e.failed = false;
            } else {
                e.failed = true;
            }
        }
        changed = true;
        delete d;
    }
    if (changed) {
        for (size_t i = 0; i < app.tabs.size(); ++i)
            if ((int)i != app.active) app.tabs[i].layoutWidth = -1.f;
        if (app.hasTab() && app.tab().mode == Mode::Preview) reflowAnchor(app);
    }
}

// Called from the painter for a block image.
void drawImageBlock(App& app, const Item& it, const std::wstring& path) {
    UINT w = 0, h = 0;
    int state = 0;
    imageInfo(path, &w, &h, &state);
    D2D1_RECT_F r = rect(it.x, it.y, it.x + it.w, it.y + it.h);
    if (state == 1) {
        if (ID2D1Bitmap* bmp = imageBitmap(path))
            app.rt->DrawBitmap(bmp, r, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return;
    }
    // placeholder
    D2D1_ROUNDED_RECT rr = {r, 10.f, 10.f};
    app.rt->FillRoundedRectangle(rr, app.brCodeBg.get());
    const wchar_t* label = state == 2 ? L"图片加载失败" : L"正在加载…";
    app.rt->DrawText(label, (UINT32)wcslen(label), app.fmtIcon.get(),
                     rect(r.left, (r.top + r.bottom) * 0.5f - 10.f, r.right,
                          (r.top + r.bottom) * 0.5f + 14.f),
                     app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// Pulls a CF_DIB off the clipboard and writes it as a PNG next to the
// document, so pasted screenshots become ordinary relative links.
bool saveClipboardImage(HWND owner, const std::wstring& file) {
    if (!OpenClipboard(owner)) return false;
    HANDLE h = GetClipboardData(CF_DIB);
    if (!h) {
        CloseClipboard();
        return false;
    }
    const BITMAPINFOHEADER* bi = (const BITMAPINFOHEADER*)GlobalLock(h);
    bool ok = false;
    if (bi && bi->biBitCount >= 24 && bi->biCompression == BI_RGB) {
        int w = (int)bi->biWidth;
        int hgt = (int)bi->biHeight;
        bool topDown = hgt < 0;
        if (topDown) hgt = -hgt;
        const BYTE* bits = (const BYTE*)bi + bi->biSize;
        const int srcBpp = bi->biBitCount / 8;
        const int srcStride = ((w * bi->biBitCount + 31) / 32) * 4;

        std::vector<BYTE> px((size_t)w * (size_t)hgt * 4, 0);
        bool anyAlpha = false;
        for (int y = 0; y < hgt; ++y) {
            const BYTE* row = bits + (size_t)(topDown ? y : hgt - 1 - y) * srcStride;
            BYTE* dst = px.data() + (size_t)y * w * 4;
            for (int x = 0; x < w; ++x) {
                dst[x * 4 + 0] = row[x * srcBpp + 0];
                dst[x * 4 + 1] = row[x * srcBpp + 1];
                dst[x * 4 + 2] = row[x * srcBpp + 2];
                BYTE a = srcBpp == 4 ? row[x * 4 + 3] : 255;
                dst[x * 4 + 3] = a;
                if (a) anyAlpha = true;
            }
        }
        if (!anyAlpha)
            for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;

        IWICImagingFactory* f = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&f)))) {
            IWICBitmap* bmp = nullptr;
            if (SUCCEEDED(f->CreateBitmapFromMemory((UINT)w, (UINT)hgt,
                                                    GUID_WICPixelFormat32bppBGRA, (UINT)w * 4,
                                                    (UINT)px.size(), px.data(), &bmp))) {
                IWICStream* stream = nullptr;
                if (SUCCEEDED(f->CreateStream(&stream)) &&
                    SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE))) {
                    IWICBitmapEncoder* enc = nullptr;
                    if (SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                        SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache))) {
                        IWICBitmapFrameEncode* frame = nullptr;
                        IPropertyBag2* props = nullptr;
                        if (SUCCEEDED(enc->CreateNewFrame(&frame, &props))) {
                            frame->Initialize(props);
                            frame->SetSize((UINT)w, (UINT)hgt);
                            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
                            frame->SetPixelFormat(&fmt);
                            if (SUCCEEDED(frame->WriteSource(bmp, nullptr)) &&
                                SUCCEEDED(frame->Commit()))
                                ok = SUCCEEDED(enc->Commit());
                            frame->Release();
                            if (props) props->Release();
                        }
                        enc->Release();
                    }
                    stream->Release();
                }
                bmp->Release();
            }
            f->Release();
        }
    }
    GlobalUnlock(h);
    CloseClipboard();
    return ok;
}

bool httpFetchBytes(const std::wstring& rawUrl, const wchar_t* acceptHeader, std::vector<BYTE>& out) {
    return downloadHttpBytes(rawUrl, acceptHeader, out);
}
