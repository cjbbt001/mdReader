#include "app.h"
#include "translate.h"
#include <mmsystem.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace {

constexpr size_t kMaxQueryChars = 600;
constexpr size_t kMaxCacheEntries = 64;
constexpr float kWordCardMaxW = 368.f;
constexpr float kSentCardMaxW = 436.f;
constexpr float kStateCardW = 340.f;
constexpr float kCardRadius = 12.f;
constexpr float kMenuW = 222.f;
constexpr float kMenuH = 92.f;
constexpr wchar_t kAudioAlias[] = L"mdreader_tts";

// ============================================================================
// Minimal UTF-8 JSON parser (no exceptions, no RTTI)
// ============================================================================
struct JVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;

    const JVal* get(const char* key) const {
        if (type != Obj) return nullptr;
        for (const auto& kv : obj)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    const JVal* at(size_t idx) const {
        if (type != Arr || idx >= arr.size()) return nullptr;
        return &arr[idx];
    }
    std::wstring wstr() const {
        return type == Str ? widen(s.data(), s.size()) : std::wstring();
    }
};

struct JParser {
    const char* p = nullptr;
    const char* end = nullptr;
    int depth = 0;

    void skipWs() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(uint32_t& out) {
        if (end - p < 4) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = p[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        p += 4;
        out = v;
        return true;
    }

    bool parseStr(std::string& out) {
        if (p >= end || *p != '"') return false;
        ++p;
        out.clear();
        while (p < end) {
            char c = *p++;
            if (c == '"') return true;
            if (c == '\\') {
                if (p >= end) return false;
                char e = *p++;
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t u1 = 0;
                    if (!parseHex4(u1)) return false;
                    if (u1 >= 0xD800 && u1 <= 0xDBFF && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        p += 2;
                        uint32_t u2 = 0;
                        if (!parseHex4(u2)) return false;
                        if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                            uint32_t cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                            appendUtf8(out, cp);
                            break;
                        }
                    }
                    appendUtf8(out, u1);
                    break;
                }
                default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseVal(JVal& out) {
        if (++depth > 64) { --depth; return false; }
        skipWs();
        if (p >= end) { --depth; return false; }
        bool ok = false;
        char c = *p;
        if (c == '"') {
            out.type = JVal::Str;
            ok = parseStr(out.s);
        } else if (c == '{') {
            out.type = JVal::Obj;
            ++p;
            skipWs();
            if (p < end && *p == '}') {
                ++p;
                ok = true;
            } else {
                for (;;) {
                    skipWs();
                    std::string k;
                    if (!parseStr(k)) break;
                    skipWs();
                    if (p >= end || *p != ':') break;
                    ++p;
                    JVal v;
                    if (!parseVal(v)) break;
                    out.obj.push_back({std::move(k), std::move(v)});
                    skipWs();
                    if (p < end && *p == ',') { ++p; continue; }
                    if (p < end && *p == '}') { ++p; ok = true; }
                    break;
                }
            }
        } else if (c == '[') {
            out.type = JVal::Arr;
            ++p;
            skipWs();
            if (p < end && *p == ']') {
                ++p;
                ok = true;
            } else {
                for (;;) {
                    JVal v;
                    if (!parseVal(v)) break;
                    out.arr.push_back(std::move(v));
                    skipWs();
                    if (p < end && *p == ',') { ++p; continue; }
                    if (p < end && *p == ']') { ++p; ok = true; }
                    break;
                }
            }
        } else if (c == 't' && end - p >= 4 && memcmp(p, "true", 4) == 0) {
            out.type = JVal::Bool; out.b = true; p += 4; ok = true;
        } else if (c == 'f' && end - p >= 5 && memcmp(p, "false", 5) == 0) {
            out.type = JVal::Bool; out.b = false; p += 5; ok = true;
        } else if (c == 'n' && end - p >= 4 && memcmp(p, "null", 4) == 0) {
            out.type = JVal::Null; p += 4; ok = true;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            char* ep = nullptr;
            out.type = JVal::Num;
            out.n = std::strtod(p, &ep);
            if (ep > p && ep <= end) { p = ep; ok = true; }
        }
        --depth;
        return ok;
    }
};

// ============================================================================
// String / URL helpers
// ============================================================================
std::wstring trimWs(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring cleanQuery(std::wstring raw) {
    std::wstring s;
    s.reserve(std::min(raw.size(), kMaxQueryChars));
    bool prevSpace = false;
    for (wchar_t ch : raw) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == L' ') {
            if (!s.empty() && !prevSpace) s.push_back(L' ');
            prevSpace = true;
        } else if (ch >= 0x20) {
            s.push_back(ch);
            prevSpace = false;
        }
        if (s.size() >= kMaxQueryChars) break;
    }
    s = trimWs(s);
    if (s.empty()) return {};

    // Strip outer markdown syntax tokens cleanly (e.g. **engine**, `engine`, # heading)
    bool hasSpace = s.find(L' ') != std::wstring::npos;
    auto isMdWrap = [&](wchar_t c) {
        if (c == L'*' || c == L'_' || c == L'`' || c == L'~') return true;
        if (!hasSpace) {
            return c == L'"' || c == L'\'' || c == L'(' || c == L')' ||
                   c == L'[' || c == L']' || c == L'{' || c == L'}' ||
                   c == L',' || c == L'.' || c == L';' || c == L':' ||
                   c == L'!' || c == L'?' || c == L'<' || c == L'>' ||
                   c == L'\u201C' || c == L'\u201D' || c == L'\u2018' || c == L'\u2019' ||
                   c == L'\u3002' || c == L'\uFF0C' || c == L'\uFF1B' || c == L'\uFF1A';
        }
        return false;
    };
    while (!s.empty() && (isMdWrap(s.front()) || s.front() == L'#' || s.front() == L'>')) {
        s.erase(s.begin());
        s = trimWs(s);
    }
    while (!s.empty() && isMdWrap(s.back())) {
        s.pop_back();
        s = trimWs(s);
    }
    return s;
}

std::wstring urlEncodeUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string utf8((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), utf8.data(), need, nullptr, nullptr);
    static const wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(utf8.size() * 2);
    for (unsigned char b : utf8) {
        if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') ||
            b == '-' || b == '_' || b == '.' || b == '~') {
            out.push_back((wchar_t)b);
        } else {
            out.push_back(L'%');
            out.push_back(kHex[(b >> 4) & 0xF]);
            out.push_back(kHex[b & 0xF]);
        }
    }
    return out;
}

uint64_t fnv1a64(const std::wstring& s) {
    uint64_t h = 14695981039346656037ULL;
    for (wchar_t c : s) {
        h ^= (uint64_t)(c & 0xFF); h *= 1099511628211ULL;
        h ^= (uint64_t)((c >> 8) & 0xFF); h *= 1099511628211ULL;
    }
    return h;
}

void splitLeadingPos(std::wstring& pos, std::wstring& tran) {
    tran = trimWs(tran);
    if (!pos.empty() || tran.empty()) return;
    static const wchar_t* kPosList[] = {
        L"prep.", L"conj.", L"pron.", L"abbr.", L"adj.", L"adv.",
        L"art.", L"aux.", L"int.", L"num.", L"vt.", L"vi.", L"n.", L"v.", L"a.",
    };
    for (const wchar_t* p : kPosList) {
        size_t len = wcslen(p);
        if (tran.size() > len && _wcsnicmp(tran.c_str(), p, len) == 0 &&
            (iswspace(tran[len]) || tran[len] > 0x7F)) {
            pos = p;
            tran = trimWs(tran.substr(len));
            return;
        }
    }
}

bool hasAsciiLetter(const std::wstring& s) {
    for (wchar_t c : s)
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) return true;
    return false;
}

bool parseYoudaoJson(const std::wstring& query, const std::vector<BYTE>& bytes, TranslateResult& out) {
    out = {};
    out.query = query;
    JParser parser;
    parser.p = (const char*)bytes.data();
    parser.end = parser.p + bytes.size();
    JVal root;
    if (!parser.parseVal(root) || root.type != JVal::Obj) return false;

    // 1. English -> Chinese dictionary entry (ec.word)
    if (const JVal* ec = root.get("ec")) {
        const JVal* w = ec->get("word");
        if (w && w->type == JVal::Arr) w = w->at(0);
        if (w && w->type == JVal::Obj) {
            std::wstring hw = w->get("return-phrase") ? w->get("return-phrase")->wstr() : L"";
            out.headword = hw.empty() ? query : hw;
            if (const JVal* up = w->get("usphone")) out.usPhone = up->wstr();
            if (const JVal* kp = w->get("ukphone")) out.ukPhone = kp->wstr();
            if (out.usPhone.empty() && out.ukPhone.empty()) {
                if (const JVal* p = w->get("phone")) out.usPhone = p->wstr();
            }
            out.usAudioText = out.headword;
            out.ukAudioText = out.headword;

            if (const JVal* trs = w->get("trs"); trs && trs->type == JVal::Arr) {
                for (const auto& item : trs->arr) {
                    if (out.entries.size() >= 5) break;
                    std::wstring pos, tran;
                    if (const JVal* jp = item.get("pos")) pos = trimWs(jp->wstr());
                    if (const JVal* jt = item.get("tran")) tran = trimWs(jt->wstr());
                    if (tran.empty()) {
                        if (const JVal* trArr = item.get("tr"); trArr && trArr->at(0)) {
                            if (const JVal* l = trArr->at(0)->get("l")) {
                                if (const JVal* ia = l->get("i"); ia && ia->at(0))
                                    tran = trimWs(ia->at(0)->wstr());
                            }
                        }
                    }
                    splitLeadingPos(pos, tran);
                    if (!tran.empty()) out.entries.push_back({std::move(pos), std::move(tran)});
                }
            }
            if (!out.entries.empty()) {
                out.status = TranslateStatus::Word;
                return true;
            }
        }
    }

    // 2. Chinese -> English word entry (ce.word)
    if (const JVal* ce = root.get("ce")) {
        const JVal* w = ce->get("word");
        if (w && w->type == JVal::Arr) w = w->at(0);
        if (w && w->type == JVal::Obj) {
            std::wstring hw = w->get("return-phrase") ? w->get("return-phrase")->wstr() : L"";
            out.headword = hw.empty() ? query : hw;
            if (const JVal* trs = w->get("trs"); trs && trs->type == JVal::Arr) {
                for (const auto& item : trs->arr) {
                    if (out.entries.size() >= 4) break;
                    std::wstring en = item.get("#text") ? trimWs(item.get("#text")->wstr()) : L"";
                    std::wstring zh = item.get("#tran") ? trimWs(item.get("#tran")->wstr()) : L"";
                    if (!en.empty()) {
                        if (out.usAudioText.empty()) out.usAudioText = en;
                        std::wstring line = en;
                        if (!zh.empty()) line += L"  (" + zh + L")";
                        out.entries.push_back({L"", std::move(line)});
                    }
                }
            }
            if (!out.entries.empty()) {
                out.status = TranslateStatus::Word;
                return true;
            }
        }
    }

    // 3. Sentence translation (fanyi.tran)
    if (const JVal* fy = root.get("fanyi")) {
        std::wstring tran = fy->get("tran") ? trimWs(fy->get("tran")->wstr()) : L"";
        if (!tran.empty()) {
            out.sentenceTran = tran;
            std::wstring type = fy->get("type") ? fy->get("type")->wstr() : L"";
            if (_wcsnicmp(type.c_str(), L"zh", 2) == 0 && hasAsciiLetter(tran))
                out.sentenceAudioText = tran;
            else if (hasAsciiLetter(query))
                out.sentenceAudioText = query;
            else
                out.sentenceAudioText = tran;
            out.status = TranslateStatus::Sentence;
            return true;
        }
    }

    // 4. Web translation fallback for technical terms
    if (const JVal* wt = root.get("web_trans")) {
        if (const JVal* arr = wt->get("web-translation"); arr && arr->at(0)) {
            if (const JVal* trs = arr->at(0)->get("trans"); trs && trs->type == JVal::Arr) {
                std::wstring joined;
                int count = 0;
                for (const auto& t : trs->arr) {
                    if (count >= 3) break;
                    std::wstring v = t.get("value") ? trimWs(t.get("value")->wstr()) : L"";
                    if (!v.empty()) {
                        if (!joined.empty()) joined += L"；";
                        joined += v;
                        ++count;
                    }
                }
                if (!joined.empty()) {
                    out.headword = query;
                    if (hasAsciiLetter(query)) out.usAudioText = query;
                    out.entries.push_back({L"", std::move(joined)});
                    out.status = TranslateStatus::Word;
                    return true;
                }
            }
        }
    }

    out.status = TranslateStatus::Empty;
    return true;
}

// ============================================================================
// Worker state, cache & audio queue
// ============================================================================
struct PendingLookup {
    uint64_t seq = 0;
    TranslateResult result;
};

struct PendingAudio {
    uint64_t seq = 0;
    int slot = 0;
    std::wstring filePath;
    bool ok = false;
};

std::mutex g_mu;
std::vector<PendingLookup> g_lookups;
std::vector<PendingAudio> g_audios;
std::vector<std::wstring> g_tempFiles;
std::unordered_map<std::wstring, TranslateResult> g_cache;
std::vector<std::wstring> g_cacheOrder;

std::wstring audioTempPath(const std::wstring& text, int type) {
    wchar_t tmp[MAX_PATH] = L"";
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH - 40) return {};
    std::wstring key = text + L"|" + std::to_wstring(type);
    wchar_t name[64];
    swprintf(name, 64, L"mdreader_tts_%016llx.mp3", (unsigned long long)fnv1a64(key));
    return std::wstring(tmp, n) + name;
}

void rememberTempFile(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (std::find(g_tempFiles.begin(), g_tempFiles.end(), path) == g_tempFiles.end())
        g_tempFiles.push_back(path);
}

void stopAudio(App& app) {
    mciSendStringW(L"close mdreader_tts", nullptr, 0, nullptr);
    app.translate.playingAudio = 0;
}

void playAudioFile(App& app, const std::wstring& path, int slot) {
    if (!app.hwnd) return;
    mciSendStringW(L"close mdreader_tts", nullptr, 0, nullptr);
    std::wstring openCmd = L"open \"" + path + L"\" type mpegvideo alias ";
    openCmd += kAudioAlias;
    if (mciSendStringW(openCmd.c_str(), nullptr, 0, nullptr) != 0) {
        app.translate.playingAudio = 0;
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    std::wstring playCmd = std::wstring(L"play ") + kAudioAlias + L" from 0 notify";
    if (mciSendStringW(playCmd.c_str(), nullptr, 0, app.hwnd) != 0) {
        mciSendStringW(L"close mdreader_tts", nullptr, 0, nullptr);
        app.translate.playingAudio = 0;
    } else {
        app.translate.playingAudio = slot;
    }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void requestAudio(App& app, const std::wstring& text, int type, int slot) {
    if (text.empty()) return;
    std::wstring path = audioTempPath(text, type);
    if (path.empty()) return;

    uint64_t seq = ++app.translate.audioSeq;
    app.translate.playingAudio = slot;
    InvalidateRect(app.hwnd, nullptr, FALSE);

    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) && fad.nFileSizeLow > 256) {
        playAudioFile(app, path, slot);
        return;
    }

    HWND notify = app.hwnd;
    std::wstring url = L"https://dict.youdao.com/dictvoice?audio=" + urlEncodeUtf8(text) +
                       L"&type=" + (type == 1 ? L"1" : L"2");
    std::thread([seq, slot, url, path, notify]() {
        std::vector<BYTE> bytes;
        bool ok = httpFetchBytes(url, L"Accept: audio/mpeg,*/*;q=0.8", bytes) && bytes.size() > 256;
        if (ok) {
            std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
            if (f) {
                f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
                ok = f.good();
            } else {
                ok = false;
            }
            if (ok) rememberTempFile(path);
        }
        {
            std::lock_guard<std::mutex> lock(g_mu);
            g_audios.push_back({seq, slot, path, ok});
        }
        if (notify) PostMessageW(notify, WM_APP_TRANSLATE, 0, 0);
    }).detach();
}

void autoPlayWordAudio(App& app) {
    if (app.translate.status != TranslateStatus::Word) return;
    const auto& r = app.translate.result;
    if (!r.usAudioText.empty()) requestAudio(app, r.usAudioText, 2, 1);
    else if (!r.ukAudioText.empty()) requestAudio(app, r.ukAudioText, 1, 2);
}

void startLookup(App& app, const std::wstring& query) {
    stopAudio(app);
    uint64_t seq = ++app.translate.requestSeq;
    app.translate.result = {};
    app.translate.result.query = query;

    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_cache.find(query);
        if (it != g_cache.end()) {
            app.translate.result = it->second;
            app.translate.status = it->second.status;
            autoPlayWordAudio(app);
            InvalidateRect(app.hwnd, nullptr, FALSE);
            return;
        }
    }

    app.translate.status = TranslateStatus::Loading;
    InvalidateRect(app.hwnd, nullptr, FALSE);

    HWND notify = app.hwnd;
    std::wstring url = L"https://dict.youdao.com/jsonapi_s?doctype=json&jsonversion=4&q=" +
                       urlEncodeUtf8(query) + L"&le=en";
    std::thread([seq, query, url, notify]() {
        TranslateResult res;
        res.query = query;
        std::vector<BYTE> bytes;
        if (!httpFetchBytes(url, L"Accept: application/json,*/*;q=0.8", bytes)) {
            res.status = TranslateStatus::Error;
        } else if (!parseYoudaoJson(query, bytes, res)) {
            res.status = TranslateStatus::Error;
        }
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (res.status == TranslateStatus::Word || res.status == TranslateStatus::Sentence) {
                if (g_cache.find(query) == g_cache.end()) {
                    if (g_cacheOrder.size() >= kMaxCacheEntries) {
                        g_cache.erase(g_cacheOrder.front());
                        g_cacheOrder.erase(g_cacheOrder.begin());
                    }
                    g_cacheOrder.push_back(query);
                }
                g_cache[query] = res;
            }
            g_lookups.push_back({seq, std::move(res)});
        }
        if (notify) PostMessageW(notify, WM_APP_TRANSLATE, 0, 0);
    }).detach();
}

// ============================================================================
// DirectWrite text format & Direct2D drawing helpers
// ============================================================================
struct TransFormats {
    ComPtr<IDWriteTextFormat> title, body, sent, pos, phon, smallBold, smallReg, hint;
    IDWriteFactory* factory = nullptr;

    void ensure(IDWriteFactory* dw) {
        if (!dw || (factory == dw && title)) return;
        factory = dw;
        auto mk = [&](float sz, DWRITE_FONT_WEIGHT w, float lineMul, bool wrap) {
            ComPtr<IDWriteTextFormat> f;
            if (SUCCEEDED(dw->CreateTextFormat(L"Microsoft YaHei UI", nullptr, w,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               sz, L"", f.put()))) {
                f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
                f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, sz * lineMul, sz * lineMul * 0.78f);
                f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            }
            return f;
        };
        title = mk(17.f, DWRITE_FONT_WEIGHT_BOLD, 1.3f, false);
        body = mk(13.f, DWRITE_FONT_WEIGHT_NORMAL, 1.48f, true);
        sent = mk(14.f, DWRITE_FONT_WEIGHT_NORMAL, 1.55f, true);
        pos = mk(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.48f, false);
        phon = mk(12.f, DWRITE_FONT_WEIGHT_NORMAL, 1.25f, false);
        smallBold = mk(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.25f, false);
        smallReg = mk(11.5f, DWRITE_FONT_WEIGHT_NORMAL, 1.45f, true);
        hint = mk(11.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.2f, false);
        if (hint) hint->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (smallBold) smallBold->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
};

TransFormats& fmts() {
    static TransFormats f;
    return f;
}

bool hitPt(D2D1_RECT_F r, float x, float y) {
    return r.right > r.left && r.bottom > r.top &&
           x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

float measureWidth(IDWriteFactory* dw, IDWriteTextFormat* fmt, const std::wstring& s) {
    if (!dw || !fmt || s.empty()) return 0.f;
    ComPtr<IDWriteTextLayout> tl;
    if (FAILED(dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt, 2000.f, 40.f, tl.put()))) return 0.f;
    DWRITE_TEXT_METRICS m = {};
    tl->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

ComPtr<IDWriteTextLayout> makeLayout(IDWriteFactory* dw, IDWriteTextFormat* fmt,
                                     const std::wstring& s, float maxW, float* outH = nullptr) {
    ComPtr<IDWriteTextLayout> tl;
    if (!dw || !fmt) return tl;
    if (SUCCEEDED(dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt,
                                       std::max(20.f, maxW), 2000.f, tl.put()))) {
        if (outH) {
            DWRITE_TEXT_METRICS m = {};
            tl->GetMetrics(&m);
            *outH = m.height;
        }
    }
    return tl;
}

D2D1_COLOR_F posAccentColor(const std::wstring& pos, bool dark) {
    if (pos.empty()) return dark ? rgb(0x8E8E93) : rgb(0x6E6E73);
    if (_wcsnicmp(pos.c_str(), L"n.", 2) == 0)
        return dark ? rgb(0x7BA7D6) : rgb(0x3B6FA6);
    if (_wcsnicmp(pos.c_str(), L"v.", 2) == 0 || _wcsnicmp(pos.c_str(), L"vt.", 3) == 0 ||
        _wcsnicmp(pos.c_str(), L"vi.", 3) == 0 || _wcsnicmp(pos.c_str(), L"aux.", 4) == 0)
        return dark ? rgb(0x77BF94) : rgb(0x2E7D52);
    if (_wcsnicmp(pos.c_str(), L"adj.", 4) == 0 || _wcsnicmp(pos.c_str(), L"a.", 2) == 0)
        return dark ? rgb(0xD4A56A) : rgb(0x9A6B2F);
    if (_wcsnicmp(pos.c_str(), L"adv.", 4) == 0 || _wcsnicmp(pos.c_str(), L"ad.", 3) == 0)
        return dark ? rgb(0xB493D6) : rgb(0x7A5699);
    return dark ? rgb(0x8E8E93) : rgb(0x6E6E73);
}

void drawSpeakerIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br,
                     float x, float cy, bool active, bool dark) {
    D2D1_COLOR_F mainCol = active
        ? (dark ? rgb(0xF5F5F7) : rgb(0x1D1D1F))
        : (dark ? rgb(0xA1A1A6) : rgb(0x5A5A5E));
    D2D1_COLOR_F wave2Col = mainCol;
    wave2Col.a = active ? 1.f : 0.55f;

    br->SetColor(mainCol);
    rt->FillRectangle(rect(x, cy - 2.f, x + 2.5f, cy + 2.f), br);
    rt->FillRectangle(rect(x + 2.5f, cy - 4.f, x + 5.f, cy + 4.f), br);
    rt->FillRectangle(rect(x + 7.f, cy - 2.8f, x + 8.3f, cy + 2.8f), br);
    br->SetColor(wave2Col);
    rt->FillRectangle(rect(x + 10.f, cy - 4.6f, x + 11.3f, cy + 4.6f), br);
}

void drawCardChrome(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, D2D1_RECT_F rc, bool dark) {
    // Soft two-layer ambient elevation shadow
    br->SetColor(dark ? rgb(0x000000, 0.34f) : rgb(0x1D1D1F, 0.06f));
    rt->FillRoundedRectangle({rect(rc.left - 2.f, rc.top + 4.f, rc.right + 2.f, rc.bottom + 7.f),
                              kCardRadius + 2.f, kCardRadius + 2.f}, br);
    br->SetColor(dark ? rgb(0x000000, 0.22f) : rgb(0x1D1D1F, 0.04f));
    rt->FillRoundedRectangle({rect(rc.left - 1.f, rc.top + 1.5f, rc.right + 1.f, rc.bottom + 3.f),
                              kCardRadius + 1.f, kCardRadius + 1.f}, br);

    br->SetColor(dark ? rgb(0x232326) : rgb(0xFFFFFF));
    rt->FillRoundedRectangle({rc, kCardRadius, kCardRadius}, br);

    br->SetColor(dark ? rgb(0x38383C) : rgb(0xDFDFE4));
    rt->DrawRoundedRectangle({rc, kCardRadius, kCardRadius}, br, 1.f);
}

D2D1_RECT_F placePopover(const App& app, float w, float h) {
    D2D1_RECT_F anchor = app.translate.anchorRect;
    D2D1_RECT_F bounds = app.mainCardRect();
    float minX = bounds.left + 12.f;
    float maxX = std::max(minX, bounds.right - 12.f - w);
    float x = std::clamp(anchor.left, minX, maxX);

    constexpr float kGap = 12.f;
    float minY = bounds.top + app.toolbarInset() + 10.f;
    float maxY = std::max(minY, bounds.bottom - 10.f - h);
    float y = anchor.top - kGap - h;
    if (y < minY) {
        float below = anchor.bottom + kGap;
        y = (below + h <= bounds.bottom - 8.f) ? below : std::clamp(y, minY, maxY);
    }
    return rect(std::floor(x), std::floor(y), std::floor(x + w), std::floor(y + h));
}

void drawWordCard(App& app, ID2D1SolidColorBrush* br) {
    auto& ts = app.translate;
    const auto& r = ts.result;
    const bool dark = app.themeDark;
    auto& f = fmts();
    f.ensure(app.dwrite.get());

    const float padX = 18.f;
    const float padTop = 14.f;
    const float padBot = 16.f;
    const float w = std::min(kWordCardMaxW, std::max(240.f, (app.mainCardRect().right - app.mainCardRect().left) - 24.f));
    const float innerW = w - padX * 2.f;

    // Measure header & phonetic pills
    float y = padTop + 24.f;
    const bool hasUs = !r.usPhone.empty() || !r.usAudioText.empty();
    const bool hasUk = !r.ukPhone.empty() && !r.ukAudioText.empty();
    const bool showPhonRow = hasUs || hasUk;

    std::wstring usLabel = r.usPhone.empty() ? L"发音" : (L"美 [" + r.usPhone + L"]");
    std::wstring ukLabel = L"英 [" + r.ukPhone + L"]";
    float usPillW = hasUs ? std::min(innerW, measureWidth(app.dwrite.get(), f.phon.get(), usLabel) + 34.f) : 0.f;
    float ukPillW = hasUk ? std::min(innerW, measureWidth(app.dwrite.get(), f.phon.get(), ukLabel) + 34.f) : 0.f;
    if (showPhonRow) y += 6.f + 26.f;

    float divY = y + 10.f;
    y = divY + 1.f + 11.f;

    // Determine POS column width if any entry has a POS tag
    float posColW = 0.f;
    for (const auto& e : r.entries) {
        if (!e.pos.empty())
            posColW = std::max(posColW, measureWidth(app.dwrite.get(), f.pos.get(), e.pos) + 10.f);
    }
    if (posColW > 0.f) posColW = std::max(posColW, 28.f);

    struct RowLayout {
        std::wstring pos;
        ComPtr<IDWriteTextLayout> tl;
        float y = 0.f;
        float h = 0.f;
    };
    std::vector<RowLayout> rows;
    rows.reserve(r.entries.size());
    for (const auto& e : r.entries) {
        float rh = 19.f;
        auto tl = makeLayout(app.dwrite.get(), f.body.get(), e.tran, innerW - posColW, &rh);
        rows.push_back({e.pos, std::move(tl), y, rh});
        y += rh + 6.f;
    }
    if (!rows.empty()) y -= 6.f;
    float totalH = y + padBot;

    D2D1_RECT_F card = placePopover(app, w, totalH);
    ts.cardRect = card;
    drawCardChrome(app.rt.get(), br, card, dark);

    // Title
    br->SetColor(app.th.text);
    app.rt->DrawText(r.headword.c_str(), (UINT32)r.headword.size(), f.title.get(),
                     rect(card.left + padX, card.top + padTop, card.right - padX, card.top + padTop + 26.f),
                     br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    // Phonetic / pronunciation pills
    if (showPhonRow) {
        float px = card.left + padX;
        float py = card.top + padTop + 30.f;
        auto drawPhonPill = [&](const std::wstring& label, float pw, int hoverId, int audioSlot, D2D1_RECT_F& outRc) {
            D2D1_RECT_F pr = rect(px, py, px + pw, py + 26.f);
            outRc = pr;
            bool active = (ts.playingAudio == audioSlot) || (ts.hoverPart == hoverId);
            br->SetColor(active ? (dark ? rgb(0x323238) : rgb(0xEFEFF2))
                                : (dark ? rgb(0x2B2B30, 0.65f) : rgb(0xF5F5F7)));
            app.rt->FillRoundedRectangle({pr, 6.f, 6.f}, br);
            if (active) {
                br->SetColor(dark ? rgb(0x4A4A52) : rgb(0xC8C8CE));
                app.rt->DrawRoundedRectangle({pr, 6.f, 6.f}, br, 1.f);
            }
            br->SetColor(active ? app.th.text : (dark ? rgb(0xD1D1D6) : rgb(0x4A4A4F)));
            app.rt->DrawText(label.c_str(), (UINT32)label.size(), f.phon.get(),
                             rect(pr.left + 9.f, pr.top + 5.f, pr.right - 22.f, pr.bottom - 2.f),
                             br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            drawSpeakerIcon(app.rt.get(), br, pr.right - 19.f, (pr.top + pr.bottom) * 0.5f,
                            ts.playingAudio == audioSlot, dark);
            px += pw + 8.f;
        };
        if (hasUs) drawPhonPill(usLabel, usPillW, 2, 1, ts.usPillRect);
        if (hasUk && px + ukPillW <= card.right - padX + 1.f)
            drawPhonPill(ukLabel, ukPillW, 3, 2, ts.ukPillRect);
    }

    // Divider
    br->SetColor(dark ? rgb(0x303034) : rgb(0xEFEFF2));
    app.rt->FillRectangle(rect(card.left + padX, card.top + divY, card.right - padX, card.top + divY + 1.f), br);

    // Definitions
    for (const auto& row : rows) {
        float ry = card.top + row.y;
        if (!row.pos.empty()) {
            br->SetColor(posAccentColor(row.pos, dark));
            app.rt->DrawText(row.pos.c_str(), (UINT32)row.pos.size(), f.pos.get(),
                             rect(card.left + padX, ry, card.left + padX + posColW, ry + 22.f),
                             br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (row.tl) {
            br->SetColor(dark ? rgb(0xE5E5EA) : app.th.text);
            app.rt->DrawTextLayout({card.left + padX + posColW, ry}, row.tl.get(), br);
        }
    }
}

void drawSentenceCard(App& app, ID2D1SolidColorBrush* br) {
    auto& ts = app.translate;
    const auto& r = ts.result;
    const bool dark = app.themeDark;
    auto& f = fmts();
    f.ensure(app.dwrite.get());

    const float padX = 18.f;
    const float w = std::min(kSentCardMaxW, std::max(260.f, (app.mainCardRect().right - app.mainCardRect().left) - 24.f));
    const float innerW = w - padX * 2.f;

    float bodyH = 22.f;
    auto tl = makeLayout(app.dwrite.get(), f.sent.get(), r.sentenceTran, innerW, &bodyH);
    const float divY = 44.f;
    const float bodyY = 56.f;
    const float totalH = bodyY + bodyH + 16.f;

    D2D1_RECT_F card = placePopover(app, w, totalH);
    ts.cardRect = card;
    drawCardChrome(app.rt.get(), br, card, dark);

    // Header: minimal "翻译" label
    br->SetColor(app.th.muted);
    app.rt->DrawText(L"翻译", 2, f.smallBold.get(),
                     rect(card.left + padX, card.top + 10.f, card.right - padX, card.top + 34.f),
                     br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    // Divider
    br->SetColor(dark ? rgb(0x303034) : rgb(0xEFEFF2));
    app.rt->FillRectangle(rect(card.left + padX, card.top + divY, card.right - padX, card.top + divY + 1.f), br);

    // Translation body
    if (tl) {
        br->SetColor(dark ? rgb(0xEBEBF0) : app.th.text);
        app.rt->DrawTextLayout({card.left + padX, card.top + bodyY}, tl.get(), br);
    }
}

void drawStateCard(App& app, ID2D1SolidColorBrush* br) {
    auto& ts = app.translate;
    const bool dark = app.themeDark;
    auto& f = fmts();
    f.ensure(app.dwrite.get());

    const float padX = 18.f;
    const float w = std::min(kStateCardW, std::max(240.f, (app.mainCardRect().right - app.mainCardRect().left) - 24.f));

    if (ts.status == TranslateStatus::Loading) {
        const float h = 108.f;
        D2D1_RECT_F card = placePopover(app, w, h);
        ts.cardRect = card;
        drawCardChrome(app.rt.get(), br, card, dark);

        std::wstring q = ts.result.query;
        if (q.size() > 24) q = q.substr(0, 23) + L"\u2026";
        br->SetColor(app.th.text);
        app.rt->DrawText(q.c_str(), (UINT32)q.size(), f.title.get(),
                         rect(card.left + padX, card.top + 13.f, card.right - 74.f, card.top + 37.f),
                         br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        br->SetColor(app.th.muted);
        app.rt->DrawText(L"查询中…", 4, f.hint.get(),
                         rect(card.right - 72.f, card.top + 14.f, card.right - padX, card.top + 34.f),
                         br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

        D2D1_COLOR_F sk = dark ? rgb(0x2E2E33) : rgb(0xEFEFF2);
        br->SetColor(sk);
        float innerW = w - padX * 2.f;
        app.rt->FillRoundedRectangle({rect(card.left + padX, card.top + 48.f, card.left + padX + innerW * 0.42f, card.top + 58.f), 5.f, 5.f}, br);
        app.rt->FillRoundedRectangle({rect(card.left + padX, card.top + 68.f, card.left + padX + innerW, card.top + 78.f), 5.f, 5.f}, br);
        br->SetColor(dark ? rgb(0x29292E) : rgb(0xF4F4F7));
        app.rt->FillRoundedRectangle({rect(card.left + padX, card.top + 86.f, card.left + padX + innerW * 0.68f, card.top + 96.f), 5.f, 5.f}, br);
        return;
    }

    if (ts.status == TranslateStatus::Error) {
        const float h = 118.f;
        D2D1_RECT_F card = placePopover(app, w, h);
        ts.cardRect = card;
        drawCardChrome(app.rt.get(), br, card, dark);

        br->SetColor(app.th.text);
        app.rt->DrawText(L"有道词典请求超时", 8, f.pos.get(),
                         rect(card.left + padX, card.top + 16.f, card.right - padX, card.top + 38.f),
                         br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        br->SetColor(app.th.muted);
        app.rt->DrawText(L"请检查网络连接或系统代理", 12, f.smallReg.get(),
                         rect(card.left + padX, card.top + 42.f, card.right - padX, card.top + 64.f),
                         br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

        D2D1_RECT_F btn = rect(card.left + padX, card.top + 74.f, card.left + padX + 74.f, card.top + 102.f);
        ts.retryBtnRect = btn;
        br->SetColor(ts.hoverPart == 5 ? (dark ? rgb(0xE5E5EA) : rgb(0x323236)) : app.th.text);
        app.rt->FillRoundedRectangle({btn, 7.f, 7.f}, br);
        br->SetColor(app.th.bg);
        app.rt->DrawText(L"重新查询", 4, f.hint.get(),
                         rect(btn.left + 14.f, btn.top, btn.right - 8.f, btn.bottom),
                         br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }

    if (ts.status == TranslateStatus::Empty) {
        const float h = 92.f;
        D2D1_RECT_F card = placePopover(app, w, h);
        ts.cardRect = card;
        drawCardChrome(app.rt.get(), br, card, dark);

        std::wstring q = ts.result.query;
        if (q.size() > 18) q = q.substr(0, 17) + L"\u2026";
        std::wstring heading = L"未找到 \u201C" + q + L"\u201D 的释义";
        br->SetColor(app.th.text);
        app.rt->DrawText(heading.c_str(), (UINT32)heading.size(), f.pos.get(),
                         rect(card.left + padX, card.top + 16.f, card.right - padX, card.top + 38.f),
                         br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        br->SetColor(app.th.muted);
        auto sub = makeLayout(app.dwrite.get(), f.smallReg.get(),
                              L"仅单词或中英短句触发查词；代码标识符可先去除符号后再试",
                              w - padX * 2.f);
        if (sub) app.rt->DrawTextLayout({card.left + padX, card.top + 44.f}, sub.get(), br);
    }
}

void drawPluginMenu(App& app, ID2D1SolidColorBrush* br) {
    auto& ts = app.translate;
    const bool dark = app.themeDark;
    auto& f = fmts();
    f.ensure(app.dwrite.get());

    float right = std::min(app.vw - 12.f, std::max(kMenuW + 12.f, translateStatusPillRect(app).right + 48.f));
    float bottom = app.vh - app.statusH - 8.f;
    D2D1_RECT_F mr = rect(std::floor(right - kMenuW), std::floor(bottom - kMenuH),
                          std::floor(right), std::floor(bottom));
    ts.menuRect = mr;
    drawCardChrome(app.rt.get(), br, mr, dark);

    // Title + Monochrome toggle switch
    br->SetColor(app.th.text);
    app.rt->DrawText(L"划词翻译", 4, f.pos.get(),
                     rect(mr.left + 14.f, mr.top + 12.f, mr.right - 56.f, mr.top + 34.f),
                     br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    D2D1_RECT_F sw = rect(mr.right - 14.f - 32.f, mr.top + 13.f, mr.right - 14.f, mr.top + 31.f);
    ts.switchRect = sw;
    br->SetColor(ts.enabled ? app.th.text : app.th.surfaceStrong);
    app.rt->FillRoundedRectangle({sw, 9.f, 9.f}, br);
    float knobX = ts.enabled ? (sw.right - 16.f) : (sw.left + 2.f);
    br->SetColor(ts.enabled ? app.th.bg : (dark ? rgb(0x8E8E93) : rgb(0xFFFFFF)));
    app.rt->FillRoundedRectangle({rect(knobX, sw.top + 2.f, knobX + 14.f, sw.top + 16.f), 7.f, 7.f}, br);

    // Divider
    br->SetColor(dark ? rgb(0x303034) : rgb(0xEFEFF2));
    app.rt->FillRectangle(rect(mr.left + 14.f, mr.top + 42.f, mr.right - 14.f, mr.top + 43.f), br);

    // Compact active trigger row ("✓  Alt + 划词")
    D2D1_RECT_F row = rect(mr.left + 12.f, mr.top + 50.f, mr.right - 12.f, mr.top + 78.f);
    br->SetColor(dark ? rgb(0x2C2C30) : rgb(0xF3F3F6));
    app.rt->FillRoundedRectangle({row, 6.f, 6.f}, br);
    br->SetColor(ts.enabled ? app.th.text : app.th.muted);
    const wchar_t* opt = ts.enabled ? L"\u2713   Alt + 划词" : L"     Alt + 划词（已关闭）";
    app.rt->DrawText(opt, (UINT32)wcslen(opt), f.smallBold.get(),
                     rect(row.left + 10.f, row.top, row.right - 8.f, row.bottom),
                     br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

}  // namespace

void translateShutdown(App& app) {
    stopAudio(app);
    std::vector<std::wstring> files;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        files.swap(g_tempFiles);
    }
    for (const auto& f : files) DeleteFileW(f.c_str());
}

void translatePoll(App& app) {
    std::vector<PendingLookup> lookups;
    std::vector<PendingAudio> audios;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        lookups.swap(g_lookups);
        audios.swap(g_audios);
    }

    for (auto& lk : lookups) {
        if (lk.seq != app.translate.requestSeq || app.translate.status == TranslateStatus::Hidden)
            continue;
        app.translate.result = std::move(lk.result);
        app.translate.status = app.translate.result.status;
        autoPlayWordAudio(app);
    }

    for (auto& au : audios) {
        if (au.seq != app.translate.audioSeq) continue;
        if (au.ok && app.translate.status != TranslateStatus::Hidden) {
            playAudioFile(app, au.filePath, au.slot);
        } else {
            app.translate.playingAudio = 0;
        }
    }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void translateOnAudioNotify(App& app) {
    stopAudio(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void translateTriggerSelection(App& app) {
    if (!app.translate.enabled || !app.hasTab()) return;
    Tab& t = app.tab();
    if (!t.ed.hasSelection()) return;

    std::wstring q = cleanQuery(t.ed.selectedText());
    if (q.empty()) return;

    D2D1_RECT_F selRc = {};
    bool gotRect = (t.mode == Mode::Source) ? srcSelectionRect(app, selRc) : previewSelectionRect(app, selRc);
    if (!gotRect) {
        D2D1_RECT_F card = app.mainCardRect();
        selRc = rect(card.left + 80.f, card.top + 180.f, card.left + 160.f, card.top + 202.f);
    }
    app.translate.menuOpen = false;
    app.translate.anchorRect = selRc;
    startLookup(app, q);
}

void translateDismiss(App& app) {
    if (app.translate.status == TranslateStatus::Hidden) return;
    ++app.translate.requestSeq;
    ++app.translate.audioSeq;
    stopAudio(app);
    app.translate.status = TranslateStatus::Hidden;
    app.translate.cardRect = {};
    app.translate.usPillRect = {};
    app.translate.ukPillRect = {};
    app.translate.retryBtnRect = {};
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void translateDismissAll(App& app) {
    bool changed = app.translate.menuOpen || app.translate.status != TranslateStatus::Hidden;
    app.translate.menuOpen = false;
    app.translate.menuRect = {};
    app.translate.switchRect = {};
    translateDismiss(app);
    if (changed) InvalidateRect(app.hwnd, nullptr, FALSE);
}

bool translateHasOverlay(const App& app) {
    return app.translate.menuOpen || app.translate.status != TranslateStatus::Hidden;
}

D2D1_RECT_F translateStatusPillRect(const App& app) {
    if (app.vw < 360.f) return {};
    float y = app.vh - app.statusH;
    float right = app.vw - 74.f;
    return rect(right - 42.f, y + 3.f, right, app.vh - 3.f);
}

void translateDrawStatusPill(App& app) {
    D2D1_RECT_F pr = translateStatusPillRect(app);
    if (pr.right <= pr.left || !app.rt) return;

    ComPtr<ID2D1SolidColorBrush> br;
    if (FAILED(app.rt->CreateSolidColorBrush(app.th.surface, br.put()))) return;
    auto& f = fmts();
    f.ensure(app.dwrite.get());

    const bool dark = app.themeDark;
    const bool active = app.translate.menuOpen || app.translate.hoverPart == 1;
    br->SetColor(active ? (dark ? rgb(0x2E2E33) : rgb(0xE8E8ED))
                        : (dark ? rgb(0x232327) : rgb(0xECECF0)));
    app.rt->FillRoundedRectangle({pr, 6.f, 6.f}, br.get());
    br->SetColor(active ? (dark ? rgb(0x45454C) : rgb(0xCFCFD6))
                        : (dark ? rgb(0x343439) : rgb(0xDDDDE2)));
    app.rt->DrawRoundedRectangle({pr, 6.f, 6.f}, br.get(), 1.f);

    float cy = (pr.top + pr.bottom) * 0.5f;
    br->SetColor(app.translate.enabled
        ? (dark ? rgb(0x6BD38A) : rgb(0x1B7F3A))
        : (dark ? rgb(0x6E6E73) : rgb(0xB4B4BC)));
    app.rt->FillRoundedRectangle({rect(pr.left + 8.f, cy - 3.f, pr.left + 14.f, cy + 3.f), 3.f, 3.f}, br.get());

    br->SetColor(app.translate.enabled ? app.th.text : app.th.muted);
    app.rt->DrawText(L"译", 1, f.hint.get(),
                     rect(pr.left + 18.f, pr.top, pr.right - 4.f, pr.bottom),
                     br.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void translateDraw(App& app) {
    if (!app.rt) return;
    auto& ts = app.translate;
    ts.cardRect = {};
    ts.usPillRect = {};
    ts.ukPillRect = {};
    ts.retryBtnRect = {};
    ts.menuRect = {};
    ts.switchRect = {};

    if (!translateHasOverlay(app)) return;

    ComPtr<ID2D1SolidColorBrush> br;
    if (FAILED(app.rt->CreateSolidColorBrush(app.th.text, br.put()))) return;

    if (ts.status == TranslateStatus::Word) drawWordCard(app, br.get());
    else if (ts.status == TranslateStatus::Sentence) drawSentenceCard(app, br.get());
    else if (ts.status != TranslateStatus::Hidden) drawStateCard(app, br.get());

    if (ts.menuOpen) drawPluginMenu(app, br.get());
}

bool translateMouseDown(App& app, float x, float y) {
    auto& ts = app.translate;

    // 1. Click on status bar "● 译" pill
    if (hitPt(translateStatusPillRect(app), x, y)) {
        ts.menuOpen = !ts.menuOpen;
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return true;
    }

    // 2. Click inside plugin toggle menu
    if (ts.menuOpen) {
        if (hitPt(ts.menuRect, x, y)) {
            if (hitPt(ts.switchRect, x, y) || y <= ts.menuRect.top + 42.f) {
                ts.enabled = !ts.enabled;
                if (!ts.enabled) translateDismiss(app);
                InvalidateRect(app.hwnd, nullptr, FALSE);
            }
            return true;
        }
        ts.menuOpen = false;
        InvalidateRect(app.hwnd, nullptr, FALSE);
        // Continue checking card click or fall through to dismiss
    }

    // 3. Click inside translation popover card
    if (ts.status != TranslateStatus::Hidden) {
        if (hitPt(ts.cardRect, x, y)) {
            if (hitPt(ts.usPillRect, x, y) && !ts.result.usAudioText.empty()) {
                requestAudio(app, ts.result.usAudioText, 2, 1);
            } else if (hitPt(ts.ukPillRect, x, y) && !ts.result.ukAudioText.empty()) {
                requestAudio(app, ts.result.ukAudioText, 1, 2);
            } else if (hitPt(ts.retryBtnRect, x, y) && !ts.result.query.empty()) {
                startLookup(app, ts.result.query);
            }
            return true;
        }
        translateDismiss(app);
    }
    return false;
}

bool translateMouseMove(App& app, float x, float y) {
    auto& ts = app.translate;
    int part = 0;
    if (hitPt(translateStatusPillRect(app), x, y)) part = 1;
    else if (ts.menuOpen && (hitPt(ts.switchRect, x, y) || (hitPt(ts.menuRect, x, y) && y <= ts.menuRect.top + 42.f)))
        part = 6;
    else if (ts.status != TranslateStatus::Hidden) {
        if (hitPt(ts.usPillRect, x, y)) part = 2;
        else if (hitPt(ts.ukPillRect, x, y)) part = 3;
        else if (hitPt(ts.retryBtnRect, x, y)) part = 5;
    }
    if (part != ts.hoverPart) {
        ts.hoverPart = part;
        InvalidateRect(app.hwnd, nullptr, FALSE);
    }
    return ts.menuOpen && hitPt(ts.menuRect, x, y) ||
           (ts.status != TranslateStatus::Hidden && hitPt(ts.cardRect, x, y));
}

bool translateHoverInteractive(const App& app, float x, float y) {
    const auto& ts = app.translate;
    if (hitPt(translateStatusPillRect(app), x, y)) return true;
    if (ts.menuOpen && hitPt(ts.menuRect, x, y) && y <= ts.menuRect.top + 42.f) return true;
    if (ts.status != TranslateStatus::Hidden) {
        if (hitPt(ts.usPillRect, x, y) || hitPt(ts.ukPillRect, x, y) ||
            hitPt(ts.retryBtnRect, x, y))
            return true;
    }
    return false;
}
