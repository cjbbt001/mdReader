#include "app.h"
#include <wincodec.h>
#include <shlwapi.h>
#include <winhttp.h>
#include <condition_variable>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr size_t kMaxRemoteBytes = 24 * 1024 * 1024;
constexpr UINT kMaxImageDim = 16384;
constexpr uint64_t kMaxImagePixels = 64000000;
constexpr int kMaxNetDownloads = 4;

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

bool fetchOnce(const std::wstring& url, std::vector<BYTE>& out) {
    std::wstring cleanUrl = url;
    size_t hash = cleanUrl.find(L'#');
    if (hash != std::wstring::npos) cleanUrl.resize(hash);

    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = L"";
    wchar_t path[4096] = L"";
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(cleanUrl.c_str(), (DWORD)cleanUrl.size(), 0, &uc) || !uc.dwHostNameLength)
        return false;

    const wchar_t* ua = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
    HINTERNET session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) return false;

    WinHttpSetTimeouts(session, 6000, 10000, 10000, 20000);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));

    bool ok = false;
    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (connect) {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        const wchar_t* reqPath = uc.dwUrlPathLength ? path : L"/";
        HINTERNET request = WinHttpOpenRequest(connect, L"GET", reqPath, nullptr,
                                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (request) {
            // Prefer formats supported natively by Windows WIC (avoid AVIF negotiation)
            WinHttpAddRequestHeaders(request, L"Accept: image/webp,image/png,image/jpeg,image/gif,*/*;q=0.8\r\n",
                                     (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request, nullptr)) {
                DWORD status = 0, sz = sizeof(status);
                if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX) &&
                    status >= 200 && status < 300) {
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
            WinHttpCloseHandle(request);
        }
        WinHttpCloseHandle(connect);
    }
    WinHttpCloseHandle(session);
    return ok;
}

bool downloadRemoteImage(const std::wstring& url, std::vector<BYTE>& out) {
    NetSlot slot;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (fetchOnce(url, out)) return true;
        out.clear();
    }
    return false;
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
