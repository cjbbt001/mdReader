#include "app.h"
#include "chrome.h"
#include "files.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <imm.h>
#include <mmsystem.h>
#include <sstream>

namespace {

std::wstring exePath() {
    wchar_t buf[1024];
    GetModuleFileNameW(nullptr, buf, 1024);
    return buf;
}

std::wstring statePath() {
    wchar_t* p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) {
        dir = p;
        CoTaskMemFree(p);
    }
    if (dir.empty()) return {};
    dir += L"\\MDReader";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\state.txt";
}

UINT dpiOf(HWND h) {
    using Fn = UINT(WINAPI*)(HWND);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    UINT d = fn ? fn(h) : 96;
    return d ? d : 96;
}

bool systemDark() {
    DWORD v = 1, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS)
        return false;
    return v == 0;
}

void setDwmAttr(HWND h, DWORD attr, const void* val, DWORD sz) {
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static HMODULE mod = LoadLibraryW(L"dwmapi.dll");
    static Fn fn = mod ? (Fn)GetProcAddress(mod, "DwmSetWindowAttribute") : nullptr;
    if (fn) fn(h, attr, val, sz);
}

void applyWindowChrome(HWND h, bool dark) {
    int roundPref = 2;  // DWMWCP_ROUND
    setDwmAttr(h, 33, &roundPref, sizeof(roundPref));
    BOOL v = dark ? TRUE : FALSE;
    setDwmAttr(h, 20, &v, sizeof(v));
    setDwmAttr(h, 19, &v, sizeof(v));
}

void updateViewport(App& app) {
    RECT rc = {};
    GetClientRect(app.hwnd, &rc);
    app.vw = (float)(rc.right - rc.left) * 96.f / app.dpi;
    app.vh = (float)(rc.bottom - rc.top) * 96.f / app.dpi;
    clampOutlineWidth(app);
}

std::wstring fileNameOf(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

float dipX(const App& app, int px) { return (float)px * 96.f / app.dpi; }
float dipY(const App& app, int px) { return (float)px * 96.f / app.dpi; }

bool hitRect(D2D1_RECT_F r, float x, float y) {
    return r.right > r.left && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

bool onOutlineSash(const App& app, float x, float y) {
    return app.hasTab() && app.showOutline && hitRect(app.outlineSashRect(), x, y);
}

void updatePathReferences(App& app, const std::wstring& oldPath, const std::wstring& newPath) {
    if (_wcsicmp(app.lastFile.c_str(), oldPath.c_str()) == 0) app.lastFile = newPath;
    for (auto& pos : app.readingPositions) {
        if (_wcsicmp(pos.path.c_str(), oldPath.c_str()) == 0) pos.path = newPath;
    }
}

void checkExternalFile(App& app, int index) {
    Tab& tab = app.tabs[(size_t)index];
    if (tab.path.empty() ||
        (index == app.active && (app.composing || app.selecting || app.dragThumb || app.dragOutline)))
        return;
    auto disk = fileStamp(tab.path);
    if (!disk) return;

    bool pathUpdated = false;
    if (disk->exists) {
        if (auto canon = canonicalFilePath(tab.path)) {
            if (_wcsicmp(canon->c_str(), tab.path.c_str()) == 0 && *canon != tab.path) {
                updatePathReferences(app, tab.path, *canon);
                tab.path = *canon;
                tab.name = fileNameOf(*canon);
                pathUpdated = true;
            }
        }
    } else if (tab.fileStamp.exists) {
        if (auto renamed = findRenamedPath(tab.path, tab.fileStamp)) {
            updatePathReferences(app, tab.path, *renamed);
            tab.path = *renamed;
            tab.name = fileNameOf(*renamed);
            pathUpdated = true;
            auto newDisk = fileStamp(tab.path);
            if (newDisk) disk = newDisk;
            if (disk->exists && disk->modified == tab.fileStamp.modified &&
                disk->size == tab.fileStamp.size) {
                tab.fileStamp = *disk;
                tab.diskChanged = false;
                tab.diskChangeDismissed = false;
                tab.ignoredDiskStamp = {};
                InvalidateRect(app.hwnd, nullptr, FALSE);
                return;
            }
        }
    }

    const bool changed = *disk != tab.fileStamp;
    if (!changed) {
        tab.diskChangeDismissed = false;
        tab.ignoredDiskStamp = {};
    } else if (tab.diskChangeDismissed && *disk != tab.ignoredDiskStamp) {
        tab.diskChangeDismissed = false;
        tab.ignoredDiskStamp = {};
    }
    if (changed != tab.diskChanged || pathUpdated) {
        tab.diskChanged = changed;
        if (index == app.active || pathUpdated) InvalidateRect(app.hwnd, nullptr, FALSE);
    }
    if (!changed || tab.dirty || !disk->exists) return;

    std::wstring text;
    bool bom = false;
    FileStamp loaded;
    if (!readDocument(tab.path, text, bom, loaded)) return;
    if (documentText(tab) != (bom ? L"\uFEFF" + text : text)) reloadTabFromDisk(app, index, text);
    setEncoding(tab, text, bom);
    tab.fileStamp = loaded;
    tab.diskChanged = false;
    tab.diskChangeDismissed = false;
    tab.ignoredDiskStamp = {};
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

bool openDocument(App& app, const std::wstring& pathIn, bool showError) {
    std::wstring path = pathIn;
    DWORD length = GetFullPathNameW(pathIn.c_str(), 0, nullptr, nullptr);
    if (length) {
        std::wstring full(length, L'\0');
        DWORD used = GetFullPathNameW(pathIn.c_str(), length, full.data(), nullptr);
        if (used && used < length) { full.resize(used); path = std::move(full); }
    }
    for (int i = 0; i < (int)app.tabs.size(); ++i) {
        if (_wcsicmp(app.tabs[(size_t)i].path.c_str(), path.c_str()) == 0) {
            selectTab(app, i);
            return true;
        }
    }
    std::wstring text;
    bool bom = false;
    FileStamp stamp;
    if (!readDocument(path, text, bom, stamp)) {
        if (showError)
            MessageBoxW(app.hwnd, L"无法读取文件，或文件不是 UTF-8 文本。", L"MdReader", MB_ICONWARNING);
        return false;
    }
    newTab(app, path, text);
    app.tab().fileStamp = stamp;
    setEncoding(app.tab(), text, bom);
    app.lastFile = path;
    if (!app.findOpen) restoreReadingPosition(app);
    return true;
}

bool confirmClose(App& app, int index) {
    if (!app.tabs[(size_t)index].dirty) return true;
    selectTab(app, index);
    std::wstring name = app.tab().name.empty() ? L"无标题" : app.tab().name;
    std::wstring msg = name + L" 尚未保存，要保存吗？";
    int r = MessageBoxW(app.hwnd, msg.c_str(), L"MdReader", MB_YESNOCANCEL | MB_ICONWARNING);
    if (r == IDYES) return saveTab(app);
    return r == IDNO;
}

void prepareEditor(App& app) {
    Tab& tab = app.tab();
    if (tab.mode == Mode::Preview && tab.editFirst < 0) {
        if (tab.ed.hasSelection()) return;
        const int block = blockAtScroll(app);
        if (!tab.doc.blocks.empty())
            tab.ed.moveTo({tab.doc.blocks[(size_t)block].firstLine, 0}, false);
        startPreviewEdit(app, tab.ed.caret, false);
    }
}

bool isImageExt(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot);
    for (auto& c : ext) c = (wchar_t)towlower((wint_t)c);
    static const wchar_t* kExts[] = {L".png", L".jpg", L".jpeg", L".gif", L".bmp", L".webp", L".tif", L".tiff"};
    for (const wchar_t* e : kExts)
        if (ext == e) return true;
    return false;
}

std::wstring encodeMdLinkPath(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t c : s) {
        if (c == L'\\') out += L'/';
        else if (c == L' ') out += L"%20";
        else if (c == L'(') out += L"%28";
        else if (c == L')') out += L"%29";
        else out += c;
    }
    return out;
}

std::wstring decodeMdLinkPath(const std::wstring& s) {
    if (s.empty()) return {};
    DWORD len = (DWORD)s.size() + 1;
    std::wstring out(len, L'\0');
    if (SUCCEEDED(UrlUnescapeW(const_cast<wchar_t*>(s.c_str()), out.data(), &len, URL_UNESCAPE_AS_UTF8))) {
        out.resize(len);
        return out;
    }
    return s;
}

bool assetsDirForPath(const std::wstring& docPath, std::wstring* dir, std::wstring* rel) {
    size_t slash = docPath.find_last_of(L"\\/");
    std::wstring base = (slash == std::wstring::npos) ? std::wstring() : docPath.substr(0, slash + 1);
    std::wstring name = (slash == std::wstring::npos) ? docPath : docPath.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    std::wstring stem = (dot == std::wstring::npos || dot == 0) ? name : name.substr(0, dot);
    std::wstring folder = stem.empty() ? L"assets" : (stem + L".assets");
    std::wstring fullFolder = base + folder;
    if (!CreateDirectoryW(fullFolder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    *dir = fullFolder + L"\\";
    *rel = encodeMdLinkPath(folder) + L"/";
    return true;
}

bool ensureDraftImgDir(Tab& tab) {
    if (!tab.draftImgDir.empty()) return true;
    wchar_t tmp[MAX_PATH] = L"";
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) return false;
    static unsigned seq = 0;
    std::wstring dir = std::wstring(tmp) + L"MdReader-draft-" +
                       std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++seq);
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    tab.draftImgDir = dir + L"\\";
    return true;
}

void cleanupDraftImgDir(Tab& tab) {
    if (tab.draftImgDir.empty()) return;
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW((tab.draftImgDir + L"*").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0)
                DeleteFileW((tab.draftImgDir + fd.cFileName).c_str());
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    std::wstring dir = tab.draftImgDir;
    if (!dir.empty() && dir.back() == L'\\') dir.pop_back();
    RemoveDirectoryW(dir.c_str());
    tab.draftImgDir.clear();
}

bool attachmentDir(App& app, std::wstring* dir, std::wstring* rel) {
    if (!app.hasTab()) return false;
    Tab& tab = app.tab();
    if (tab.path.empty()) {
        if (!ensureDraftImgDir(tab)) return false;
        *dir = tab.draftImgDir;
        *rel = L".draft/";
        return true;
    }
    if (!assetsDirForPath(tab.path, dir, rel)) {
        MessageBoxW(app.hwnd, L"无法在当前目录创建图片文件夹，请先将文档另存到可写目录。",
                    L"MdReader", MB_ICONWARNING);
        return false;
    }
    return true;
}

std::wstring uniqueAttachName(const std::wstring& dir, const std::wstring& wanted) {
    std::wstring stem = wanted, ext;
    size_t dot = wanted.find_last_of(L'.');
    if (dot != std::wstring::npos) { stem = wanted.substr(0, dot); ext = wanted.substr(dot); }
    std::wstring candidate = wanted;
    for (int n = 1; n < 1000; ++n) {
        if (GetFileAttributesW((dir + candidate).c_str()) == INVALID_FILE_ATTRIBUTES) return candidate;
        candidate = stem + L"-" + std::to_wstring(n) + ext;
    }
    return wanted;
}

std::wstring timestampImageName() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t raw[64];
    swprintf(raw, 64, L"image-%02d%02d%02d-%02d%02d%02d.png",
             st.wYear % 100, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return raw;
}

void insertImageRef(App& app, const std::wstring& relLink) {
    prepareEditor(app);
    std::wstring line = L"![](" + relLink + L")";
    if (app.tab().ed.caret.col > 0) line.insert(0, 1, L'\n');
    edInsertText(app, line + L'\n');
}

bool insertImageFile(App& app, const std::wstring& srcFile) {
    if (!app.hasTab()) newTab(app, L"", L"");
    std::wstring dir, rel;
    if (!attachmentDir(app, &dir, &rel)) return false;
    std::wstring name = uniqueAttachName(dir, fileNameOf(srcFile));
    if (!CopyFileW(srcFile.c_str(), (dir + name).c_str(), TRUE)) return false;
    insertImageRef(app, rel + encodeMdLinkPath(name));
    return true;
}

void migrateDraftImages(Tab& tab, const std::wstring& destDocPath) {
    if (tab.draftImgDir.empty()) return;
    const std::wstring prefix = L".draft/";
    bool hasRef = false;
    for (const auto& l : tab.ed.lines) {
        if (l.find(prefix) != std::wstring::npos) { hasRef = true; break; }
    }
    if (!hasRef) { cleanupDraftImgDir(tab); return; }

    std::wstring dir, rel;
    if (!assetsDirForPath(destDocPath, &dir, &rel)) return;

    std::vector<std::pair<std::wstring, std::wstring>> moved;
    auto resolveMoved = [&](const std::wstring& encodedName) -> std::wstring {
        for (const auto& kv : moved) if (kv.first == encodedName) return kv.second;
        std::wstring rawName = decodeMdLinkPath(encodedName);
        std::wstring src = tab.draftImgDir + rawName;
        if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) return {};
        std::wstring finalName = uniqueAttachName(dir, rawName);
        std::wstring dst = dir + finalName;
        if (!MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) return {};
        std::wstring replacement = rel + encodeMdLinkPath(finalName);
        moved.push_back({encodedName, replacement});
        return replacement;
    };

    bool changed = false;
    for (auto& l : tab.ed.lines) {
        size_t pos = 0;
        while ((pos = l.find(prefix, pos)) != std::wstring::npos) {
            size_t end = pos + prefix.size();
            while (end < l.size() && l[end] != L')' && !iswspace(l[end]) && l[end] != L'"' && l[end] != L'\'')
                ++end;
            std::wstring encodedName = l.substr(pos + prefix.size(), end - (pos + prefix.size()));
            std::wstring rep = resolveMoved(encodedName);
            if (!rep.empty()) {
                l.replace(pos, end - pos, rep);
                pos += rep.size();
                changed = true;
            } else {
                pos = end;
            }
        }
    }
    cleanupDraftImgDir(tab);
    if (changed) {
        tab.ed.touch();
        updateCharCount(tab);
        parseText(tab.ed.text(), tab.doc);
        buildToc(tab.doc, tab.toc);
        tab.previewStale = false;
        tab.src.invalidate();
    }
}

bool pasteImageFiles(App& app) {
    if (!OpenClipboard(app.hwnd)) return false;
    HANDLE h = GetClipboardData(CF_HDROP);
    std::vector<std::wstring> files;
    if (h) {
        HDROP hd = (HDROP)h;
        UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; ++i) {
            wchar_t buf[1024] = L"";
            if (DragQueryFileW(hd, i, buf, 1024) && isImageExt(buf)) files.push_back(buf);
        }
    }
    CloseClipboard();
    if (files.empty()) return false;

    for (const auto& f : files) insertImageFile(app, f);
    return true;
}

bool pastePngStream(App& app) {
    UINT fmt = RegisterClipboardFormatW(L"PNG");
    if (!fmt || !IsClipboardFormatAvailable(fmt) || !OpenClipboard(app.hwnd)) return false;
    HANDLE h = GetClipboardData(fmt);
    std::vector<BYTE> bytes;
    if (h) {
        SIZE_T size = GlobalSize(h);
        const BYTE* p = (const BYTE*)GlobalLock(h);
        if (p && size > 8 && p[0] == 0x89 && p[1] == 0x50 && p[2] == 0x4E && p[3] == 0x47)
            bytes.assign(p, p + size);
        if (p) GlobalUnlock(h);
    }
    CloseClipboard();
    if (bytes.empty()) return false;

    std::wstring dir, rel;
    if (!attachmentDir(app, &dir, &rel)) return true;
    std::wstring name = uniqueAttachName(dir, timestampImageName());
    std::ofstream f((dir + name).c_str(), std::ios::binary | std::ios::trunc);
    if (!f) return true;
    f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
    f.close();
    insertImageRef(app, rel + encodeMdLinkPath(name));
    return true;
}

bool pasteDib(App& app) {
    std::wstring dir, rel;
    if (!attachmentDir(app, &dir, &rel)) return true;
    std::wstring name = uniqueAttachName(dir, timestampImageName());
    if (saveClipboardImage(app.hwnd, dir + name)) insertImageRef(app, rel + encodeMdLinkPath(name));
    return true;
}

std::wstring lowerCopy(const std::wstring& s) {
    std::wstring r = s;
    for (auto& c : r) c = (wchar_t)towlower((wint_t)c);
    return r;
}

void collectMatches(App& app, const std::wstring& text, const std::wstring& needle, int block, int cell = -1) {
    std::wstring folded = lowerCopy(text);
    for (size_t pos = folded.find(needle); pos != std::wstring::npos;
         pos = folded.find(needle, pos + needle.size()))
        app.matches.push_back({pos, block, cell});
}

void regWriteStr(const wchar_t* subkey, const wchar_t* name, const std::wstring& value) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return;
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)value.c_str(),
                   (DWORD)((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}

void clearImeComp(App& app) {
    app.composing = false;
    app.imeComp.clear();
    app.imeCompCursor = 0;
}

void positionIme(App& app) {
    if (!app.hasTab()) return;
    HIMC imc = ImmGetContext(app.hwnd);
    if (!imc) return;
    float x = app.contentLeft(), y = app.contentTop(), height = app.sourceLineHeight();
    if (app.findOpen) {
        const auto in = findInputRect(app);
        x = in.left;
        y = in.top;
        height = in.bottom - in.top;
        std::wstring prefix = app.findQuery;
        if (!app.imeComp.empty()) {
            int cur = std::clamp(app.imeCompCursor, 0, (int)app.imeComp.size());
            prefix += app.imeComp.substr(0, (size_t)cur);
        }
        if (!prefix.empty()) {
            ComPtr<IDWriteTextLayout> tl;
            if (SUCCEEDED(app.dwrite->CreateTextLayout(prefix.c_str(), (UINT32)prefix.size(),
                                                       app.fmtStatus.get(), 10000.f, 40.f, tl.put()))) {
                DWRITE_TEXT_METRICS m = {};
                tl->GetMetrics(&m);
                x = std::min(in.right - 2.f, x + m.widthIncludingTrailingWhitespace);
            }
        }
    } else if (app.tab().mode == Mode::Source) {
        srcCaretPoint(app, x, y, height);
    } else {
        previewCaretPoint(app, x, y, height);
    }
    const LONG px = (LONG)(x * app.dpi / 96.f);
    const LONG py = (LONG)(y * app.dpi / 96.f);
    const LONG ph = std::max(1L, (LONG)(height * app.dpi / 96.f));
    COMPOSITIONFORM cf = {};
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos = {px, py};
    ImmSetCompositionWindow(imc, &cf);
    CANDIDATEFORM cand = {};
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos = {px, py + ph};
    cand.rcArea = {px, py, px + 2, py + ph};
    ImmSetCandidateWindow(imc, &cand);
    LOGFONTW lf = {};
    lf.lfHeight = -std::max(12L, (LONG)(height * 0.72f * app.dpi / 96.f));
    wcscpy_s(lf.lfFaceName, L"Segoe UI");
    ImmSetCompositionFontW(imc, &lf);
    ImmReleaseContext(app.hwnd, imc);
}

void toggleTheme(App& app) {
    app.themeDark = !app.themeDark;
    app.forceTheme = app.themeDark ? 1 : 2;
    applyTheme(app);
    applyWindowChrome(app.hwnd, app.themeDark);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void reloadCurrentTab(App& app) {
    if (!app.hasTab()) return;
    Tab& t = app.tab();
    if (t.path.empty()) return;
    if (t.dirty) {
        const int ans = MessageBoxW(
            app.hwnd,
            L"当前文档有未保存的修改，重新加载将丢弃这些更改。\n\n是否从磁盘重新加载？",
            L"MdReader",
            MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING);
        if (ans != IDYES) return;
    }
    std::wstring text;
    bool bom = false;
    FileStamp loaded;
    if (!readDocument(t.path, text, bom, loaded)) {
        MessageBoxW(app.hwnd, L"无法读取磁盘文件。", L"MdReader", MB_ICONWARNING);
        return;
    }
    if (t.dirty || documentText(t) != (bom ? L"\uFEFF" + text : text))
        reloadTabFromDisk(app, app.active, text);
    setEncoding(t, text, bom);
    t.fileStamp = loaded;
    t.dirty = t.diskChanged = t.ed.modified = t.diskChangeDismissed = false;
    t.ignoredDiskStamp = {};
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void handleChrome(App& app, ChromeAction a, int index) {
    switch (a) {
    case ChromeAction::NewTab: newTab(app, L"", L""); break;
    case ChromeAction::TabMenu: {
        HMENU menu = CreatePopupMenu();
        if (!menu) break;
        for (size_t i = 0; i < app.tabs.size(); ++i) {
            const Tab& tab = app.tabs[i];
            std::wstring label = tab.name.empty() ? L"无标题" : tab.name;
            for (size_t at = label.find(L'&'); at != std::wstring::npos; at = label.find(L'&', at + 2))
                label.insert(at, 1, L'&');
            if (tab.dirty) label += L" *";
            AppendMenuW(menu, MF_STRING | ((int)i == app.active ? MF_CHECKED : 0),
                        (UINT_PTR)i + 1, label.c_str());
        }
        const auto bounds = tabOverflowRect(app);
        POINT pt = {(LONG)(bounds.left * app.dpi / 96.f), (LONG)(bounds.bottom * app.dpi / 96.f)};
        ClientToScreen(app.hwnd, &pt);
        const UINT selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                             pt.x, pt.y, 0, app.hwnd, nullptr);
        DestroyMenu(menu);
        if (selected) selectTab(app, (int)selected - 1);
        break;
    }
    case ChromeAction::CloseTab: closeTab(app, index); break;
    case ChromeAction::SelectTab: selectTab(app, index); break;
    case ChromeAction::Outline: toggleOutline(app); break;
    case ChromeAction::ToggleMode: toggleMode(app); break;
    case ChromeAction::FontSize: {
        HMENU menu = CreatePopupMenu();
        if (!menu) break;
        const auto label = L"字号  " + std::to_wstring(app.zoom) + L"%";
        AppendMenuW(menu, MF_GRAYED, 0, label.c_str());
        AppendMenuW(menu, app.zoom == App::maxZoom ? MF_GRAYED : MF_STRING, 1, L"放大\tCtrl++");
        AppendMenuW(menu, app.zoom == App::minZoom ? MF_GRAYED : MF_STRING, 2, L"缩小\tCtrl+-");
        AppendMenuW(menu, MF_STRING, 3, L"恢复默认\tCtrl+0");
        const auto bounds = fontButtonRect(app);
        POINT pt = {(LONG)(bounds.right * app.dpi / 96.f), (LONG)(bounds.bottom * app.dpi / 96.f)};
        ClientToScreen(app.hwnd, &pt);
        const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN,
                                        pt.x, pt.y, 0, app.hwnd, nullptr);
        DestroyMenu(menu);
        if (cmd == 1) setZoom(app, app.zoom + App::zoomStep);
        if (cmd == 2) setZoom(app, app.zoom - App::zoomStep);
        if (cmd == 3) setZoom(app, 100);
        break;
    }
    case ChromeAction::ToggleTheme: toggleTheme(app); break;
    case ChromeAction::FindNext: findNext(app, 1); break;
    case ChromeAction::FindPrev: findNext(app, -1); break;
    case ChromeAction::CloseFind: findClose(app); break;
    case ChromeAction::ReloadFile: reloadCurrentTab(app); break;
    case ChromeAction::DismissDiskChange:
        if (app.hasTab()) {
            Tab& t = app.tab();
            t.diskChangeDismissed = true;
            if (auto disk = fileStamp(t.path)) t.ignoredDiskStamp = *disk;
            InvalidateRect(app.hwnd, nullptr, FALSE);
        }
        break;
    case ChromeAction::Open: {
        wchar_t buf[1024] = L"";
        OPENFILENAMEW ofn = {};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = app.hwnd;
        ofn.lpstrFilter = L"Markdown\0*.md;*.markdown;*.mdown;*.mkd\0所有文件\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = 1024;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) openPath(app, buf);
        break;
    }
    default:
        break;
    }
}

bool selectWordAtCaret(App& app) {
    if (!app.hasTab()) return false;
    Tab& t = app.tab();
    if (t.mode == Mode::Preview && t.editFirst < 0) return false;
    Editor& ed = t.ed;
    if (ed.caret.line < 0 || ed.caret.line >= ed.lineCount()) return false;
    const std::wstring& line = ed.line(ed.caret.line);
    if (line.empty()) return false;

    int col = std::clamp(ed.caret.col, 0, (int)line.size());
    auto isAsciiWord = [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
               (c >= L'0' && c <= L'9') || c == L'\'' || c == L'-';
    };
    auto isCjk = [](wchar_t c) { return c >= 0x4E00 && c <= 0x9FFF; };

    int idx = col;
    if (idx >= (int)line.size() || (!isAsciiWord(line[(size_t)idx]) && !isCjk(line[(size_t)idx]))) {
        if (idx > 0 && (isAsciiWord(line[(size_t)idx - 1]) || isCjk(line[(size_t)idx - 1])))
            --idx;
        else
            return false;
    }

    int a = idx, b = idx + 1;
    if (isAsciiWord(line[(size_t)idx])) {
        while (a > 0 && isAsciiWord(line[(size_t)a - 1])) --a;
        while (b < (int)line.size() && isAsciiWord(line[(size_t)b])) ++b;
        while (a < b && (line[(size_t)a] == L'-' || line[(size_t)a] == L'\'')) ++a;
        while (b > a && (line[(size_t)b - 1] == L'-' || line[(size_t)b - 1] == L'\'')) --b;
    } else if (isCjk(line[(size_t)idx])) {
        while (a > 0 && isCjk(line[(size_t)a - 1]) && (b - a) < 8) --a;
        while (b < (int)line.size() && isCjk(line[(size_t)b]) && (b - a) < 8) ++b;
    }
    if (b <= a) return false;
    ed.anchor = {ed.caret.line, a};
    ed.caret = {ed.caret.line, b};
    InvalidateRect(app.hwnd, nullptr, FALSE);
    return true;
}

void onKeyDown(App& app, WPARAM vk, bool ctrl, bool shift) {
    if (ctrl && !(GetKeyState(VK_MENU) & 0x8000)) {
        switch (vk) {
        case VK_OEM_PLUS: case VK_ADD: setZoom(app, app.zoom + App::zoomStep); return;
        case VK_OEM_MINUS: case VK_SUBTRACT: setZoom(app, app.zoom - App::zoomStep); return;
        case '0': case VK_NUMPAD0: setZoom(app, 100); return;
        }
    }
    if (vk == VK_ESCAPE && translateHasOverlay(app)) {
        translateDismissAll(app);
        return;
    }

    if (app.findOpen) {
        if (ctrl && vk == 'S') { saveTab(app); return; }
        if (vk == VK_ESCAPE) { findClose(app); return; }
        if (vk == VK_RETURN || vk == VK_F3) { findNext(app, shift ? -1 : 1); return; }
        if (vk == VK_BACK) { findBackspace(app); return; }
        return;
    }

    if (vk == VK_F3) { findNext(app, shift ? -1 : 1); return; }
    if (vk == VK_F4 && !ctrl && !shift && (GetKeyState(VK_MENU) & 0x8000) == 0) {
        reloadCurrentTab(app);
        return;
    }

    if (ctrl) {
        if (shift && vk == 'T') {
            if (app.translate.enabled && app.hasTab()) {
                if (!app.tab().ed.hasSelection()) selectWordAtCaret(app);
                translateTriggerSelection(app);
            }
            return;
        }
        switch (vk) {
        case 'N': newTab(app, L"", L""); return;
        case 'O': handleChrome(app, ChromeAction::Open, -1); return;
        case 'S': saveTab(app); return;
        case 'E': toggleMode(app); return;
        case 'J': toggleOutline(app); return;
        case 'F': findOpenBar(app); return;
        case 'B': case 'I': case 'K': {
            if (!app.hasTab()) return;
            prepareEditor(app);
            auto& ed = app.tab().ed;
            if (vk == 'B') ed.wrapSelection(L"**", L"**");
            else if (vk == 'I') ed.wrapSelection(L"*", L"*");
            else ed.wrapSelection(L"[", L"](https://)");
            updatePreviewEditor(app, true);
            return;
        }
        case 'Z': edUndo(app); return;
        case 'Y': edRedo(app); return;
        case 'A': if (app.hasTab()) edSelectAll(app); return;
        case 'C': edCopy(app, false); return;
        case 'X': edCopy(app, true); return;
        case 'V': edPaste(app); return;
        case VK_TAB:
            if (!app.tabs.empty()) selectTab(app, (app.active + 1) % (int)app.tabs.size());
            return;
        default: break;
        }
    }

    if (app.hasTab() && app.tab().mode == Mode::Preview && app.tab().editFirst < 0 &&
        app.tab().ed.hasSelection()) {
        Tab& tab = app.tab();
        if (vk == VK_ESCAPE) {
            tab.ed.moveTo(tab.ed.caret, false);
            InvalidateRect(app.hwnd, nullptr, FALSE);
            return;
        }
        if (vk == VK_BACK || vk == VK_DELETE) {
            tab.ed.snapshot(GetTickCount64());
            tab.ed.deleteSelection();
            updatePreviewEditor(app, true);
            return;
        }
    }

    if (app.hasTab() && (app.tab().mode == Mode::Source || app.tab().editFirst >= 0 ||
                         (app.tab().doc.blocks.empty() && vk == VK_RETURN))) {
        if (vk == VK_ESCAPE && app.tab().mode == Mode::Preview) {
            finishPreviewEdit(app);
            return;
        }
        prepareEditor(app);
        edKey(app, vk, ctrl, shift);
        positionIme(app);
        return;
    }

    if (!app.hasTab()) return;
    switch (vk) {
    case VK_NEXT:
    case VK_SPACE: scrollTo(app, app.tab().scrollY + app.viewH() * 0.92f); break;
    case VK_PRIOR: scrollTo(app, app.tab().scrollY - app.viewH() * 0.92f); break;
    case VK_HOME: scrollTo(app, 0.f); break;
    case VK_END: scrollTo(app, app.tab().lay.contentH); break;
    case VK_DOWN: scrollTo(app, app.tab().scrollY + 48.f); break;
    case VK_UP: scrollTo(app, app.tab().scrollY - 48.f); break;
    default: break;
    }
}

}  // namespace

void updateCharCount(Tab& tab) {
    int count = 0;
    for (const auto& l : tab.ed.lines) {
        for (wchar_t c : l)
            if (!iswspace(c)) ++count;
    }
    tab.charCount = count;
}

void newTab(App& app, const std::wstring& path, const std::wstring& text) {
    Tab t;
    t.path = path;
    t.name = path.empty() ? std::wstring() : fileNameOf(path);
    if (app.hasTab()) finishPreviewEdit(app);
    t.ed.setText(text);
    updateCharCount(t);
    parseText(text, t.doc);
    buildToc(t.doc, t.toc);
    app.tabs.push_back(std::move(t));
    app.active = (int)app.tabs.size() - 1;
    app.outlineScroll = 0.f;
    layoutReset(app);
    ensureLayoutForView(app);
    if (app.findOpen) { findRefresh(app); findJump(app); }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

bool openPath(App& app, const std::wstring& path) { return openDocument(app, path, true); }

void selectTab(App& app, int index) {
    if (index < 0 || index >= (int)app.tabs.size()) return;
    clearImeComp(app);
    translateDismissAll(app);
    if (app.hasTab() && app.active != index) finishPreviewEdit(app);
    app.active = index;
    if (!app.tab().path.empty()) app.lastFile = app.tab().path;
    checkExternalFile(app, index);
    app.pendingSurrogate = 0;
    if (!app.findOpen) app.matches.clear();
    else { findRefresh(app); findJump(app); }
    app.outlineScroll = 0.f;
    ensureLayoutForView(app);
    if (app.tab().mode == Mode::Source) srcSyncLayout(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void closeTab(App& app, int index) {
    if (index < 0 || index >= (int)app.tabs.size() || !confirmClose(app, index)) return;
    clearImeComp(app);
    translateDismissAll(app);
    if (app.active == index) finishPreviewEdit(app);
    rememberReadingPosition(app, app.tabs[(size_t)index]);
    cleanupDraftImgDir(app.tabs[(size_t)index]);
    app.tabs.erase(app.tabs.begin() + index);
    if (app.tabs.empty()) app.active = -1;
    else if (app.active >= (int)app.tabs.size()) app.active = (int)app.tabs.size() - 1;
    else if (app.active > index) app.active--;
    if (app.hasTab() && !app.tab().path.empty()) app.lastFile = app.tab().path;
    if (app.findOpen) { findRefresh(app); findJump(app); }
    ensureLayoutForView(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void switchMode(App& app, Mode mode) {
    if (!app.hasTab() || app.tab().mode == mode) return;
    clearImeComp(app);
    translateDismissAll(app);
    Tab& t = app.tab();
    if (mode == Mode::Preview) {
        imageRetryFailed();
        t.mode = mode;
        syncEditorToPreview(app);
    } else {
        finishPreviewEdit(app);
        const int block = t.pendingBlock >= 0 ? t.pendingBlock : blockAtScroll(app);
        int targetLine = !t.doc.blocks.empty() ? std::max(0, t.doc.blocks[(size_t)block].firstLine) : 0;
        t.mode = mode;
        srcScrollToLine(app, targetLine);
        t.ed.moveTo({targetLine, 0}, false);
    }
    if (app.findOpen) { findRefresh(app); findJump(app); }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void toggleMode(App& app) {
    if (!app.hasTab()) return;
    switchMode(app, app.tab().mode == Mode::Preview ? Mode::Source : Mode::Preview);
}

bool saveTab(App& app) {
    if (!app.hasTab()) return true;
    Tab& t = app.tab();
    if (!t.dirty && !t.path.empty()) { checkExternalFile(app, app.active); return true; }
    if (t.path.empty()) return saveTabAs(app);
    const auto disk = fileStamp(t.path);
    if (!disk) {
        MessageBoxW(app.hwnd, L"无法确认文件当前状态，保存未完成。", L"MdReader", MB_ICONWARNING);
        return false;
    }
    if (*disk != t.fileStamp) {
        const int answer = MessageBoxW(app.hwnd,
            L"磁盘上的文件已被其他程序修改或移走。\n\n是：用当前内容覆盖原路径\n否：另存为\n取消：继续编辑",
            L"MdReader", MB_YESNOCANCEL | MB_DEFBUTTON3 | MB_ICONWARNING);
        if (answer == IDNO) return saveTabAs(app);
        if (answer != IDYES) return false;
    }
    if (!writeAllText(t.path, documentText(t), &*disk, &t.fileStamp)) {
        DWORD attrs = GetFileAttributesW(t.path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
            int ans = MessageBoxW(app.hwnd,
                L"当前文件为只读，无法直接覆盖。\n\n是否另存为新文件？",
                L"MdReader", MB_YESNO | MB_ICONWARNING);
            if (ans == IDYES) return saveTabAs(app);
            return false;
        }
        MessageBoxW(app.hwnd, L"保存失败", L"MdReader", MB_ICONWARNING);
        return false;
    }
    t.dirty = t.diskChanged = t.ed.modified = t.diskChangeDismissed = false;
    t.ignoredDiskStamp = {};
    InvalidateRect(app.hwnd, nullptr, FALSE);
    return true;
}

bool saveTabAs(App& app) {
    if (!app.hasTab()) return false;
    wchar_t buf[1024] = L"";
    Tab& t = app.tab();
    wcsncpy_s(buf, t.name.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = app.hwnd;
    ofn.lpstrFilter = L"Markdown\0*.md;*.markdown\0所有文件\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 1024;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    ofn.lpstrDefExt = L"md";
    if (!GetSaveFileNameW(&ofn)) return false;
    migrateDraftImages(t, buf);
    if (!writeAllText(buf, documentText(t), nullptr, &t.fileStamp)) {
        MessageBoxW(app.hwnd, L"保存失败", L"MdReader", MB_ICONWARNING);
        return false;
    }
    t.path = buf;
    t.name = fileNameOf(buf);
    app.lastFile = t.path;
    t.dirty = t.diskChanged = t.ed.modified = t.diskChangeDismissed = false;
    t.ignoredDiskStamp = {};
    if (t.mode == Mode::Preview) reflowAnchor(app);
    else srcSyncLayout(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
    return true;
}

void edInsertText(App& app, const std::wstring& s) {
    if (!app.hasTab() || s.empty()) return;
    translateDismiss(app);
    prepareEditor(app);
    Tab& tab = app.tab();
    tab.ed.snapshot(GetTickCount64());
    tab.ed.insert(s);
    updatePreviewEditor(app, true);
}

void edSelectAll(App& app) {
    if (!app.hasTab()) return;
    if (app.tab().mode == Mode::Preview) exitPreviewInlineEdit(app);
    Editor& ed = app.tab().ed;
    ed.anchor = {0, 0};
    ed.caret = {ed.lineCount() - 1, (int)ed.lines.back().size()};
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void edCopy(App& app, bool cut) {
    if (!app.hasTab()) return;
    Editor& ed = app.tab().ed;
    std::wstring sel = ed.selectedText();
    if (sel.empty()) return;
    bool copied = false;
    if (OpenClipboard(app.hwnd)) {
        EmptyClipboard();
        size_t bytes = (sel.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            if (void* p = GlobalLock(h)) {
                memcpy(p, sel.c_str(), bytes);
                GlobalUnlock(h);
                copied = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
            }
            if (!copied) GlobalFree(h);
        }
        CloseClipboard();
    }
    if (cut && copied) {
        ed.snapshot(GetTickCount64());
        ed.deleteSelection();
        updatePreviewEditor(app, true);
    }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void edPaste(App& app) {
    if (!app.hasTab()) return;
    if (IsClipboardFormatAvailable(CF_HDROP) && pasteImageFiles(app)) return;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        if (!OpenClipboard(app.hwnd)) return;
        std::wstring s;
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (const wchar_t* p = (const wchar_t*)GlobalLock(h)) { s = p; GlobalUnlock(h); }
        }
        CloseClipboard();
        if (!s.empty()) edInsertText(app, s);
        return;
    }
    if (pastePngStream(app)) return;
    if (IsClipboardFormatAvailable(CF_DIB)) pasteDib(app);
}

void edUndo(App& app) {
    if (!app.hasTab() || !app.tab().ed.undoStep()) return;
    if (app.tab().mode == Mode::Preview) app.tab().editFirst = app.tab().editLast = -1;
    updatePreviewEditor(app, true);
}

void edRedo(App& app) {
    if (!app.hasTab() || !app.tab().ed.redoStep()) return;
    if (app.tab().mode == Mode::Preview) app.tab().editFirst = app.tab().editLast = -1;
    updatePreviewEditor(app, true);
}

void edMouseDown(App& app, float x, float y, bool extend) {
    if (!app.hasTab()) return;
    if (app.tab().mode == Mode::Preview) {
        if (!previewMouseDown(app, x, y, extend)) return;
    } else {
        if (x < app.mainCardRect().left + srcGutterW(app)) return;
        Pos p;
        srcHitTestPoint(app, x, y, &p);
        app.tab().ed.moveTo(p, extend);
    }
    app.selecting = true;
    SetCapture(app.hwnd);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void edMouseDrag(App& app, float x, float y) {
    if (!app.hasTab()) return;
    Tab& tab = app.tab();
    Pos p;
    if (tab.mode == Mode::Preview) {
        if (y < app.contentTop() + 14.f) scrollTo(app, tab.scrollY - 24.f);
        else if (y > app.cardBottom() - 14.f) scrollTo(app, tab.scrollY + 24.f);
        if (!previewHitPoint(app, x, y, p)) return;
        tab.ed.moveTo(p, true);
        Pos a, b;
        tab.ed.selRange(&a, &b);
        if (tab.editFirst >= 0 && (a.line < tab.editFirst || b.line > tab.editLast)) {
            exitPreviewInlineEdit(app);
        }
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    srcHitTestPoint(app, x, y, &p);
    tab.ed.moveTo(p, true);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void edKey(App& app, WPARAM vk, bool ctrl, bool shift) {
    if (!app.hasTab()) return;
    Tab& t = app.tab();
    Editor& ed = t.ed;
    bool changed = false;

    auto moveVert = [&](int rows) {
        if (t.mode == Mode::Source) {
            srcMoveVertical(app, rows, shift);
        } else if (!previewMoveVertical(app, rows, shift)) {
            ed.moveBy(rows > 0 ? 1 : -1, 0, shift);
        }
    };

    switch (vk) {
    case VK_LEFT:
        if (ctrl) {
            int col = ed.caret.col;
            const std::wstring& l = ed.line(ed.caret.line);
            while (col > 0 && iswspace(l[(size_t)col - 1])) --col;
            while (col > 0 && !iswspace(l[(size_t)col - 1])) --col;
            ed.moveTo({ed.caret.line, col}, shift);
        } else {
            ed.moveBy(0, -1, shift);
        }
        break;
    case VK_RIGHT:
        if (ctrl) {
            int col = ed.caret.col;
            const std::wstring& l = ed.line(ed.caret.line);
            while (col < (int)l.size() && !iswspace(l[(size_t)col])) ++col;
            while (col < (int)l.size() && iswspace(l[(size_t)col])) ++col;
            ed.moveTo({ed.caret.line, col}, shift);
        } else {
            ed.moveBy(0, 1, shift);
        }
        break;
    case VK_UP: moveVert(-1); break;
    case VK_DOWN: moveVert(1); break;
    case VK_HOME:
    case VK_END:
        if (ctrl) ed.moveDocEdge(vk == VK_END, shift);
        else ed.moveLineEdge(vk == VK_END, shift);
        break;
    case VK_PRIOR:
    case VK_NEXT: {
        int step = std::max(1, (int)std::floor(app.viewH() / app.sourceLineHeight()) - 2);
        moveVert(vk == VK_NEXT ? step : -step);
        break;
    }
    case VK_BACK:
        if (!ed.hasSelection() && ed.caret == Pos{}) break;
        if (ctrl && !ed.hasSelection() && ed.caret.col > 0) {
            Pos a = ed.caret;
            int col = a.col;
            const std::wstring& l = ed.line(a.line);
            while (col > 0 && iswspace(l[(size_t)col - 1])) --col;
            while (col > 0 && !iswspace(l[(size_t)col - 1])) --col;
            ed.anchor = {a.line, col};
            ed.caret = a;
            ed.snapshot(GetTickCount64());
            ed.deleteSelection();
        } else {
            ed.backspace();
        }
        changed = true;
        break;
    case VK_DELETE:
        if (!ed.hasSelection() && ed.caret.line == ed.lineCount() - 1 &&
            ed.caret.col == (int)ed.lines.back().size()) break;
        ed.deleteForward();
        changed = true;
        break;
    case VK_RETURN:
        ed.insertNewline(true, true);
        changed = true;
        break;
    case VK_TAB:
        ed.snapshot(GetTickCount64());
        ed.insert(L"    ");
        changed = true;
        break;
    default:
        break;
    }
    updatePreviewEditor(app, changed);
}

void findRefresh(App& app) {
    app.matches.clear();
    if (app.hasTab() && !app.findQuery.empty()) {
        const Tab& tab = app.tab();
        const std::wstring needle = lowerCopy(app.findQuery);
        if (tab.mode == Mode::Source) {
            collectMatches(app, tab.ed.text(), needle, -1);
        } else {
            for (int i = 0; i < (int)tab.doc.blocks.size(); ++i) {
                const Block& block = tab.doc.blocks[(size_t)i];
                if (block.kind == BKind::Table) {
                    int cols = 0;
                    for (const auto& row : block.cells) cols = std::max(cols, (int)row.size());
                    for (int r = 0; r < (int)block.cells.size(); ++r) {
                        for (int c = 0; c < (int)block.cells[(size_t)r].size(); ++c) {
                            std::wstring text;
                            for (const auto& run : block.cells[(size_t)r][(size_t)c]) text += run.text;
                            collectMatches(app, text, needle, i, r * cols + c);
                        }
                    }
                } else {
                    std::wstring text = block.code;
                    for (const auto& run : block.runs) text += run.text;
                    collectMatches(app, text, needle, i);
                }
            }
        }
    }
    app.findCount = (int)app.matches.size();
    app.findIndex = app.matches.empty() ? -1 : 0;
}

void findOpenBar(App& app) {
    if (app.hasTab()) finishPreviewEdit(app);
    app.findOpen = true;
    if (app.hasTab() && app.tab().mode == Mode::Source) {
        const auto selected = app.tab().ed.selectedText();
        if (!selected.empty() && selected.find(L'\n') == std::wstring::npos) app.findQuery = selected;
    }
    findRefresh(app);
    findJump(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void findClose(App& app) {
    clearImeComp(app);
    app.findOpen = false;
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void findType(App& app, wchar_t ch) {
    app.findQuery += ch;
    findRefresh(app);
    findJump(app);
}

void findBackspace(App& app) {
    if (app.findQuery.empty()) return;
    if (IS_LOW_SURROGATE(app.findQuery.back()) && app.findQuery.size() > 1 &&
        IS_HIGH_SURROGATE(app.findQuery[app.findQuery.size() - 2]))
        app.findQuery.pop_back();
    app.findQuery.pop_back();
    findRefresh(app);
    findJump(app);
}

void findJump(App& app) {
    if (!app.hasTab() || app.findIndex < 0 || app.findIndex >= app.findCount) return;
    Tab& tab = app.tab();
    const auto& match = app.matches[(size_t)app.findIndex];
    if (tab.mode == Mode::Source) {
        const Pos start = tab.ed.indexToPos(match.offset);
        tab.ed.moveTo(start, false);
        tab.ed.moveTo(tab.ed.indexToPos(match.offset + app.findQuery.size()), true);
        srcScrollToLine(app, std::max(0, start.line - 2));
        edEnsureCaretVisible(app);
    } else {
        scrollToBlock(app, match.block);
    }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void findNext(App& app, int dir) {
    if (!app.hasTab() || app.findQuery.empty()) return;
    if (!app.findOpen) {
        finishPreviewEdit(app);
        if (app.matches.empty()) findRefresh(app);
        app.findOpen = true;
    }
    if (app.findCount <= 0) return;
    app.findIndex = (app.findIndex + dir + app.findCount) % app.findCount;
    findJump(app);
}

void loadState(App& app) {
    std::ifstream f(statePath().c_str());
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("win=", 0) == 0) {
            int l, t, w, h;
            if (sscanf_s(line.c_str() + 4, "%d,%d,%d,%d", &l, &t, &w, &h) == 4 && w > 240 && h > 200)
                SetWindowPos(app.hwnd, nullptr, l, t, w, h, SWP_NOZORDER);
        } else if (line.rfind("outline=", 0) == 0) {
            app.showOutline = line.size() > 8 && line[8] == '1';
        } else if (line.rfind("outlineW=", 0) == 0) {
            float w = 0.f;
            if (sscanf_s(line.c_str() + 9, "%f", &w) == 1 && std::isfinite(w))
                app.outlineW = std::clamp(w, App::kOutlineMinW, App::kOutlineMaxW);
        } else if (line.rfind("zoom=", 0) == 0) {
            int zoom;
            if (std::istringstream(line.substr(5)) >> zoom) setZoom(app, zoom);
        } else if (line.rfind("translate=", 0) == 0) {
            app.translate.enabled = line.size() > 10 && line[10] == '1';
        } else if (line.rfind("theme=", 0) == 0 && app.forceTheme == 0) {
            if (line.compare(6, 4, "dark") == 0) { app.themeDark = true; app.forceTheme = 1; }
            else if (line.compare(6, 5, "light") == 0) { app.themeDark = false; app.forceTheme = 2; }
        } else if (line.rfind("last=", 0) == 0) {
            std::istringstream record(line.substr(5));
            std::string path;
            if (record >> std::quoted(path)) app.lastFile = widen(path.data(), path.size());
        } else if (line.rfind("read=", 0) == 0 && app.readingPositions.size() < 100) {
            std::istringstream record(line.substr(5));
            std::string path;
            int row;
            float offset;
            if (record >> row >> offset >> std::quoted(path) &&
                row >= 0 && std::isfinite(offset) && !path.empty())
                app.readingPositions.push_back({widen(path.data(), path.size()), row, offset});
        }
    }
    if (app.lastFile.empty() && !app.readingPositions.empty())
        app.lastFile = app.readingPositions.back().path;
}

void saveState(App& app) {
    RECT rc = {};
    GetWindowRect(app.hwnd, &rc);
    std::wostringstream f;
    f << "win=" << rc.left << "," << rc.top << "," << (rc.right - rc.left) << ","
      << (rc.bottom - rc.top) << "\n";
    f << "outline=" << (app.showOutline ? 1 : 0) << "\n";
    f << "outlineW=" << (int)std::round(app.outlineW) << "\n";
    f << "zoom=" << app.zoom << "\n";
    f << "translate=" << (app.translate.enabled ? 1 : 0) << "\n";
    f << "theme=" << (app.themeDark ? "dark" : "light") << "\n";
    f << "last=" << std::quoted(app.lastFile) << '\n';
    for (const auto& pos : app.readingPositions)
        f << "read=" << pos.line << ' ' << pos.offset << ' ' << std::quoted(pos.path) << '\n';
    const std::wstring path = statePath();
    if (!path.empty()) writeAllText(path, f.str());
}

void registerShell(bool install) {
    const wchar_t* kProgId = L"MdReader.md";
    if (!install) {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\MdReader.md");
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\MdReader.exe");
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.md\\OpenWithProgids", 0, KEY_WRITE, &k) == ERROR_SUCCESS) {
            RegDeleteValueW(k, kProgId);
            RegCloseKey(k);
        }
        return;
    }
    std::wstring exe = exePath();
    std::wstring quoted = L"\"" + exe + L"\" \"%1\"";
    regWriteStr(L"Software\\Classes\\MdReader.md", nullptr, L"Markdown Document");
    regWriteStr(L"Software\\Classes\\MdReader.md\\DefaultIcon", nullptr, exe + L",0");
    regWriteStr(L"Software\\Classes\\MdReader.md\\shell\\open\\command", nullptr, quoted);
    regWriteStr(L"Software\\Classes\\Applications\\MdReader.exe\\shell\\open\\command", nullptr, quoted);
    regWriteStr(L"Software\\Classes\\Applications\\MdReader.exe\\Application", L"FriendlyAppName", L"MdReader");
    regWriteStr(L"Software\\Classes\\Applications\\MdReader.exe\\Application", L"ApplicationName", L"MdReader.exe");
    regWriteStr(L"Software\\Classes\\.md\\OpenWithList", L"a", L"MdReader.exe");
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.md\\OpenWithProgids", 0, nullptr, 0,
                        KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, kProgId, 0, REG_NONE, nullptr, 0);
        RegCloseKey(k);
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = (CREATESTRUCTW*)lp;
        auto* app = (App*)cs->lpCreateParams;
        app->hwnd = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)app);
        return DefWindowProcW(h, msg, wp, lp);
    }

    App* app = (App*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!app) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_NCCALCSIZE:
        if (!wp) {
            GetWindowRect(h, (RECT*)lp);
        } else if (IsZoomed(h)) {
            auto* p = (NCCALCSIZE_PARAMS*)lp;
            int bx = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            int by = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            p->rgrc[0].left += bx;
            p->rgrc[0].right -= bx;
            p->rgrc[0].top += by;
            p->rgrc[0].bottom -= by;
        }
        return 0;

    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &pt);
        RECT rc = {};
        GetClientRect(h, &rc);
        int b = (int)(6.f * app->dpi / 96.f);
        if (!IsZoomed(h)) {
            bool left = pt.x < b, right = pt.x >= rc.right - b;
            bool top = pt.y < b, bottom = pt.y >= rc.bottom - b;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }
        float x = dipX(*app, pt.x), y = dipY(*app, pt.y);
        if (hitRect(captionMinRect(*app), x, y) || hitRect(captionMaxRect(*app), x, y) ||
            hitRect(captionCloseRect(*app), x, y))
            return HTCLIENT;
        return captionIsEmpty(*app, x, y) ? HTCAPTION : HTCLIENT;
    }

    case WM_GETMINMAXINFO: {
        auto* info = (MINMAXINFO*)lp;
        const float scale = app->dpi / 96.f;
        info->ptMinTrackSize.x = (LONG)(460.f * scale);
        info->ptMinTrackSize.y = (LONG)(280.f * scale);
        return 0;
    }

    case WM_NCACTIVATE:
        InvalidateRect(h, nullptr, FALSE);
        break;

    case WM_SIZE:
        translateDismiss(*app);
        app->maximized = IsZoomed(h) != 0;
        app->dpi = (float)dpiOf(h);
        updateViewport(*app);
        if (app->hwndRt) {
            RECT rc = {};
            GetClientRect(h, &rc);
            app->hwndRt->SetDpi(app->dpi, app->dpi);
            app->hwndRt->Resize({(UINT)rc.right, (UINT)rc.bottom});
            if (app->hasTab()) {
                if (app->tab().mode == Mode::Preview) reflowAnchor(*app);
                else srcSyncLayout(*app);
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;

    case WM_DPICHANGED: {
        app->dpi = (float)HIWORD(wp);
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_ERASEBKGND:
        if (!app->rt) {
            HBRUSH b = CreateSolidBrush(themeBgColorRef(app->themeDark));
            RECT rc = {};
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, b);
            DeleteObject(b);
        }
        return 1;

    case WM_APP_INIT:
        if (!initGraphics(*app)) {
            MessageBoxW(h, L"Direct2D 初始化失败", L"MdReader", MB_ICONERROR);
            return 0;
        }
        app->dpi = (float)dpiOf(h);
        updateViewport(*app);
        createTarget(*app);
        DragAcceptFiles(h, TRUE);
        if (!app->pendingFile.empty()) openPath(*app, app->pendingFile);
        else if (!app->lastFile.empty()) openDocument(*app, app->lastFile, false);
        if (!app->hasTab()) newTab(*app, L"", L"");
        SetTimer(h, 3, 1000, nullptr);
        InvalidateRect(h, nullptr, FALSE);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        if (app->hasTab() && app->tab().mode == Mode::Preview) ensureLayoutForView(*app);
        paint(*app);
        EndPaint(h, &ps);
        return 0;
    }

    case WM_TIMER:
        if (wp == 1) {
            if (app->hasTab() && app->tab().mode == Mode::Preview) {
                layoutStep(*app, 1e9f, 8);
                if (app->tab().lay.edit.block < 0) layoutPreviewEditor(*app);
                resolvePendingScroll(*app);
                revealPreviewCaret(*app);
            }
            if (!app->hasTab() || app->tab().mode != Mode::Preview || app->tab().lay.done)
                KillTimer(h, 1);
            InvalidateRect(h, nullptr, FALSE);
        } else if (wp == 2) {
            app->caretOn = !app->caretOn;
            if ((app->hasTab() && (app->tab().mode == Mode::Source || app->tab().editFirst >= 0)) || app->findOpen)
                InvalidateRect(h, nullptr, FALSE);
        } else if (wp == 3 && !app->closing) {
            for (int i = 0; i < (int)app->tabs.size(); ++i) checkExternalFile(*app, i);
        }
        return 0;

    case WM_APP_IMAGE:
        imagePoll(*app);
        InvalidateRect(h, nullptr, FALSE);
        return 0;

    case WM_APP_TRANSLATE:
        translatePoll(*app);
        return 0;

    case MM_MCINOTIFY:
        if (wp == MCI_NOTIFY_SUCCESSFUL || wp == MCI_NOTIFY_FAILURE)
            translateOnAudioNotify(*app);
        return 0;

    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU && app->translate.suppressAltMenu) {
            app->translate.suppressAltMenu = false;
            return 0;
        }
        break;

    case WM_LBUTTONDBLCLK: {
        float x = dipX(*app, GET_X_LPARAM(lp));
        float y = dipY(*app, GET_Y_LPARAM(lp));
        if (translateMouseDown(*app, x, y)) return 0;
        if (y < app->cardTop() || y > app->cardBottom() || !app->hasTab()) return 0;
        if (app->showOutline && x >= app->outlineCardRect().left) return 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        edMouseDown(*app, x, y, false);
        app->selecting = false;
        ReleaseCapture();
        if (selectWordAtCaret(*app) && alt && app->translate.enabled) {
            app->translate.suppressAltMenu = true;
            translateTriggerSelection(*app);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        float x = dipX(*app, GET_X_LPARAM(lp));
        float y = dipY(*app, GET_Y_LPARAM(lp));
        if (hitRect(captionCloseRect(*app), x, y)) { PostMessageW(h, WM_CLOSE, 0, 0); return 0; }
        if (hitRect(captionMaxRect(*app), x, y)) {
            ShowWindow(h, IsZoomed(h) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        if (hitRect(captionMinRect(*app), x, y)) { ShowWindow(h, SW_MINIMIZE); return 0; }
        if (translateMouseDown(*app, x, y)) return 0;

        ChromeHit hit = chromeHitTest(*app, x, y);
        if (hit.action != ChromeAction::None) {
            if (hit.action == ChromeAction::SelectTab) {
                selectTab(*app, hit.index);
                if (app->tabs.size() > 1) {
                    D2D1_RECT_F tr = tabRectAt(*app, hit.index);
                    if (tr.right > tr.left) {
                        app->dragTab = hit.index;
                        app->draggingTab = false;
                        app->dragTabStartX = x;
                        app->dragTabGrabX = x - tr.left;
                        app->dragTabX = tr.left;
                        SetCapture(h);
                    }
                }
                return 0;
            }
            handleChrome(*app, hit.action, hit.index);
            return 0;
        }
        if (app->findOpen && hitRect(findBarRect(*app), x, y)) return 0;
        if (y < app->cardTop() || y > app->cardBottom()) {
            if (app->hasTab()) finishPreviewEdit(*app);
            return 0;
        }

        // Resizable outline sash drag
        if (onOutlineSash(*app, x, y)) {
            app->dragOutline = true;
            app->dragOutlineStartX = x;
            app->dragOutlineStartW = app->outlineW;
            SetCapture(h);
            return 0;
        }

        if (!app->hasTab()) return 0;

        // Outline item click (works in both Preview and Source modes)
        if (app->showOutline && x >= app->outlineCardRect().left) {
            finishPreviewEdit(*app);
            int oi = outlineHit(*app, x, y);
            if (oi >= 0) scrollToBlock(*app, app->tab().toc[(size_t)oi].blockIndex);
            return 0;
        }

        // Scrollbar drag (works in both Preview and Source modes)
        ScrollGeom g = scrollGeom(*app);
        if (g.visible && x >= g.trackX - 6.f && x <= g.trackX + g.trackW + 6.f) {
            app->dragGrab = (y >= g.thumbY && y <= g.thumbY + g.thumbH) ? (y - g.thumbY) : (g.thumbH * 0.5f);
            if (y < g.thumbY || y > g.thumbY + g.thumbH) scrollToThumb(*app, y - app->dragGrab);
            app->dragThumb = true;
            SetCapture(h);
            return 0;
        }

        // Item horizontal scrollbar drag (tables, wide math, diagrams)
        if (app->tab().mode == Mode::Preview) {
            int hBlock = -1;
            float thumbX = 0.f, thumbW = 0.f, trackX = 0.f, trackW = 0.f, maxScroll = 0.f;
            if (previewHitHScrollBar(*app, x, y, hBlock, thumbX, thumbW, trackX, trackW, maxScroll)) {
                app->dragHScrollGrab = (x >= thumbX && x <= thumbX + thumbW) ? (x - thumbX) : (thumbW * 0.5f);
                if (x < thumbX || x > thumbX + thumbW) {
                    float span = std::max(1.f, trackW - thumbW);
                    float t = std::clamp((x - app->dragHScrollGrab - trackX) / span, 0.f, 1.f);
                    app->tab().hScroll[hBlock] = t * maxScroll;
                }
                app->dragHScrollBlock = hBlock;
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
        }

        if (app->findOpen) findClose(*app);

        const bool extend = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        app->translate.altSelectArmed = alt;
        if (!alt) {
            if (app->tab().mode == Mode::Preview) {
                if (!extend && ctrl) {
                    std::wstring target;
                    if (previewEditLinkAt(*app, x, y, &target)) { openLinkTarget(*app, std::move(target)); return 0; }
                }
                int link = previewLinkAt(*app, x, y);
                if (link >= 0 && !extend && !ctrl) { openPreviewLink(*app, link); return 0; }
            } else if (ctrl && !extend) {
                std::wstring target;
                if (srcLinkAt(*app, x, y, &target)) { openLinkTarget(*app, std::move(target)); return 0; }
            }
        }
        edMouseDown(*app, x, y, extend);
        positionIme(*app);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            const float x = dipX(*app, pt.x), y = dipY(*app, pt.y);
            if (app->dragOutline || onOutlineSash(*app, x, y)) {
                SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_SIZEWE));
                return TRUE;
            }
            if (translateHoverInteractive(*app, x, y) || chromeHoverButtonAt(*app, x, y) >= 16) {
                SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_HAND));
                return TRUE;
            }
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if ((!ctrl && previewLinkAt(*app, x, y) >= 0) ||
                (ctrl && (previewEditLinkAt(*app, x, y) || srcLinkAt(*app, x, y)))) {
                SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_HAND));
                return TRUE;
            }
        }
        break;

    case WM_CAPTURECHANGED:
        app->dragThumb = app->selecting = app->dragOutline = false;
        app->dragHScrollBlock = -1;
        app->dragTab = -1;
        app->draggingTab = false;
        app->translate.altSelectArmed = false;
        return 0;

    case WM_KILLFOCUS:
        translateDismissAll(*app);
        if (app->hasTab()) {
            clearImeComp(*app);
            app->pendingSurrogate = 0;
            finishPreviewEdit(*app);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;

    case WM_LBUTTONUP: {
        const bool wasSelecting = app->selecting;
        const bool altTriggered = app->translate.altSelectArmed || ((GetKeyState(VK_MENU) & 0x8000) != 0);
        app->translate.altSelectArmed = false;
        if (app->dragTab >= 0 || app->draggingTab) {
            app->dragTab = -1;
            app->draggingTab = false;
            ReleaseCapture();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (app->dragThumb || app->selecting || app->dragOutline || app->dragHScrollBlock >= 0) {
            app->dragThumb = app->selecting = app->dragOutline = false;
            app->dragHScrollBlock = -1;
            ReleaseCapture();
            if (wasSelecting && app->translate.enabled && altTriggered &&
                app->hasTab() && app->tab().ed.hasSelection()) {
                app->translate.suppressAltMenu = true;
                translateTriggerSelection(*app);
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        float x = dipX(*app, GET_X_LPARAM(lp));
        float y = dipY(*app, GET_Y_LPARAM(lp));
        if (app->dragTab >= 0) {
            if (!app->draggingTab && std::fabs(x - app->dragTabStartX) >= 5.f)
                app->draggingTab = true;
            if (app->draggingTab) {
                int target = tabDropTargetAt(*app, x - app->dragTabGrabX, &app->dragTabX);
                if (target >= 0 && target != app->dragTab && target < (int)app->tabs.size()) {
                    if (target < app->dragTab) {
                        std::rotate(app->tabs.begin() + target,
                                    app->tabs.begin() + app->dragTab,
                                    app->tabs.begin() + app->dragTab + 1);
                    } else {
                        std::rotate(app->tabs.begin() + app->dragTab,
                                    app->tabs.begin() + app->dragTab + 1,
                                    app->tabs.begin() + target + 1);
                    }
                    app->dragTab = target;
                    app->active = target;
                    app->hoverTab = target;
                }
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        if (app->dragOutline) {
            app->outlineW = app->dragOutlineStartW + (app->dragOutlineStartX - x);
            clampOutlineWidth(*app);
            if (app->hasTab()) {
                if (app->tab().mode == Mode::Preview) reflowAnchor(*app);
                else srcSyncLayout(*app);
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (app->dragThumb) { scrollToThumb(*app, y - app->dragGrab); return 0; }
        if (app->dragHScrollBlock >= 0 && app->hasTab()) {
            const Tab& tab = app->tab();
            for (const auto& it : tab.lay.items) {
                if (it.blockIndex == app->dragHScrollBlock && it.tableW > it.w + 1.f) {
                    const float trackX = it.x + 8.f;
                    const float trackW = std::max(24.f, it.w - 16.f);
                    const float thumbW = std::min(trackW, std::max(36.f, trackW * (it.w / it.tableW)));
                    const float maxScroll = std::max(1.f, it.tableW - it.w);
                    const float span = std::max(1.f, trackW - thumbW);
                    float t = std::clamp((x - app->dragHScrollGrab - trackX) / span, 0.f, 1.f);
                    app->tab().hScroll[it.blockIndex] = t * maxScroll;
                    InvalidateRect(h, nullptr, FALSE);
                    break;
                }
            }
            return 0;
        }
        if (app->selecting) { edMouseDrag(*app, x, y); return 0; }
        translateMouseMove(*app, x, y);

        int nc = 0;
        if (hitRect(captionMinRect(*app), x, y)) nc = 1;
        else if (hitRect(captionMaxRect(*app), x, y)) nc = 2;
        else if (hitRect(captionCloseRect(*app), x, y)) nc = 3;

        int hover = chromeHoverButtonAt(*app, x, y);
        ChromeHit hit = chromeHitTest(*app, x, y);
        int hTab = (hit.action == ChromeAction::SelectTab || hit.action == ChromeAction::CloseTab) ? hit.index : -1;
        int closeTab = hit.action == ChromeAction::CloseTab ? hit.index : -1;
        bool sash = onOutlineSash(*app, x, y);
        std::wstring hLink;
        if (app->hasTab()) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (app->tab().mode == Mode::Preview) {
                if (ctrl && previewEditLinkAt(*app, x, y, &hLink)) {
                    // hover link inside inline-edited block while holding Ctrl
                } else {
                    int li = previewLinkAt(*app, x, y);
                    if (li >= 0 && (size_t)li < app->tab().doc.links.size())
                        hLink = app->tab().doc.links[(size_t)li];
                }
            } else if (ctrl) {
                srcLinkAt(*app, x, y, &hLink);
            }
        }

        int hoverH = -1;
        if (app->hasTab() && app->tab().mode == Mode::Preview) {
            float tx, tw, rx, rw, ms;
            previewHitHScrollBar(*app, x, y, hoverH, tx, tw, rx, rw, ms);
        }

        if (nc != app->ncHover || hover != app->hoverBtn || hTab != app->hoverTab ||
            closeTab != app->hoverCloseTab || sash != app->hoverSash ||
            hoverH != app->hoverHScrollBlock || hLink != app->hoverLink) {
            app->ncHover = nc;
            app->hoverBtn = hover;
            app->hoverTab = hTab;
            app->hoverCloseTab = closeTab;
            app->hoverSash = sash;
            app->hoverHScrollBlock = hoverH;
            app->hoverLink = std::move(hLink);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSEWHEEL:
        if (wp & MK_CONTROL) {
            app->zoomWheel += GET_WHEEL_DELTA_WPARAM(wp);
            const int steps = app->zoomWheel / WHEEL_DELTA;
            app->zoomWheel %= WHEEL_DELTA;
            if (steps) setZoom(*app, app->zoom + steps * App::zoomStep);
            return 0;
        }
        translateDismissAll(*app);
        if (app->hasTab()) {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            float x = dipX(*app, pt.x);
            float y = dipY(*app, pt.y);
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if ((GetKeyState(VK_SHIFT) & 0x8000) != 0 &&
                previewScrollItemHorizAt(*app, x, y, -delta / 120.f * 64.f)) {
                return 0;
            }
            if (app->showOutline && x >= app->outlineCardRect().left) {
                scrollOutline(*app, -delta / 120.f * 78.f);
                return 0;
            }
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            if (lines == 0) lines = 3;
            float dy = -(float)delta / 120.f * (float)lines * app->sourceLineHeight();
            if (app->tab().mode == Mode::Source) srcScrollBy(*app, dy);
            else scrollTo(*app, app->tab().scrollY + dy);
        }
        return 0;

    case WM_MOUSEHWHEEL:
        translateDismissAll(*app);
        if (app->hasTab()) {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            float x = dipX(*app, pt.x);
            float y = dipY(*app, pt.y);
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (previewScrollItemHorizAt(*app, x, y, delta / 120.f * 64.f)) return 0;
        }
        return 0;

    case WM_CHAR: {
        wchar_t c = (wchar_t)wp;
        if (app->findOpen) {
            if (c >= 32 && c != 127) findType(*app, c);
            return 0;
        }
        if (app->hasTab()) {
            if (c == L'\r' || c == L'\t') return 0;
            if (c == L' ' && app->tab().mode == Mode::Preview && app->tab().editFirst < 0 &&
                !app->tab().doc.blocks.empty()) return 0;
            if (IS_HIGH_SURROGATE(c)) {
                app->pendingSurrogate = c;
            } else if (c >= 32 && c != 127) {
                std::wstring text;
                if (IS_LOW_SURROGATE(c)) {
                    if (!app->pendingSurrogate) return 0;
                    text += app->pendingSurrogate;
                }
                app->pendingSurrogate = 0;
                text += c;
                edInsertText(*app, text);
            }
        }
        return 0;
    }

    case WM_IME_STARTCOMPOSITION:
        app->composing = true;
        app->imeComp.clear();
        app->imeCompCursor = 0;
        if (!app->findOpen && app->hasTab()) prepareEditor(*app);
        positionIme(*app);
        return 0;

    case WM_IME_ENDCOMPOSITION: {
        const bool hadComp = !app->imeComp.empty();
        clearImeComp(*app);
        if (hadComp) {
            if (!app->findOpen && app->hasTab() && app->tab().mode == Mode::Preview &&
                app->tab().editFirst >= 0) {
                layoutPreviewEditor(*app);
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }

    case WM_IME_COMPOSITION: {
        bool refreshPreview = false;
        if (HIMC imc = ImmGetContext(h)) {
            if (lp & GCS_RESULTSTR) {
                LONG bytes = ImmGetCompositionStringW(imc, GCS_RESULTSTR, nullptr, 0);
                app->imeComp.clear();
                app->imeCompCursor = 0;
                if (bytes > 0) {
                    std::wstring s((size_t)(bytes / sizeof(wchar_t)), L'\0');
                    ImmGetCompositionStringW(imc, GCS_RESULTSTR, &s[0], bytes);
                    while (!s.empty() && s.back() == L'\0') s.pop_back();
                    if (!s.empty()) {
                        if (app->findOpen) {
                            app->findQuery += s;
                            findRefresh(*app);
                            findJump(*app);
                        } else {
                            edInsertText(*app, s);
                        }
                    }
                }
                refreshPreview = true;
            }
            if (lp & GCS_COMPSTR) {
                LONG bytes = ImmGetCompositionStringW(imc, GCS_COMPSTR, nullptr, 0);
                app->imeComp.clear();
                if (bytes > 0) {
                    app->imeComp.resize((size_t)(bytes / sizeof(wchar_t)), L'\0');
                    ImmGetCompositionStringW(imc, GCS_COMPSTR, &app->imeComp[0], bytes);
                    while (!app->imeComp.empty() && app->imeComp.back() == L'\0') app->imeComp.pop_back();
                }
                LONG cpos = ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0);
                app->imeCompCursor = std::clamp((int)cpos, 0, (int)app->imeComp.size());
                refreshPreview = true;
            } else if (lp == 0) {
                app->imeComp.clear();
                app->imeCompCursor = 0;
                refreshPreview = true;
            }
            ImmReleaseContext(h, imc);
        }
        if (refreshPreview) {
            if (!app->findOpen && app->hasTab() && app->tab().mode == Mode::Preview &&
                app->tab().editFirst >= 0) {
                layoutPreviewEditor(*app);
                revealPreviewCaret(*app, true);
            } else if (!app->findOpen && app->hasTab() && app->tab().mode == Mode::Source) {
                edEnsureCaretVisible(*app);
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        positionIme(*app);
        return 0;
    }

    case WM_KEYDOWN:
        onKeyDown(*app, wp, (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                  (GetKeyState(VK_SHIFT) & 0x8000) != 0);
        return 0;

    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; ++i) {
            wchar_t path[1024] = L"";
            DragQueryFileW(hd, i, path, 1024);
            if (isImageExt(path)) insertImageFile(*app, path);
            else openPath(*app, path);
        }
        DragFinish(hd);
        return 0;
    }

    case WM_COPYDATA: {
        auto* cds = (COPYDATASTRUCT*)lp;
        if (cds && cds->dwData == 1 && cds->lpData) openPath(*app, (const wchar_t*)cds->lpData);
        return 1;
    }

    case WM_SETTINGCHANGE:
        if (!app->forceTheme && lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0) {
            bool dark = systemDark();
            if (dark != app->themeDark) {
                app->themeDark = dark;
                applyTheme(*app);
                applyWindowChrome(h, dark);
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        return 0;

    case WM_CLOSE: {
        if (app->closing) return 0;
        app->closing = true;
        const int prevActive = app->active;
        const std::wstring prevLast = app->lastFile;
        for (int i = 0; i < (int)app->tabs.size(); ++i)
            if (!confirmClose(*app, i)) { app->closing = false; return 0; }
        if (app->hasTab()) finishPreviewEdit(*app);
        for (auto& tab : app->tabs) {
            rememberReadingPosition(*app, tab);
            cleanupDraftImgDir(tab);
        }
        if (prevActive >= 0 && prevActive < (int)app->tabs.size() && !app->tabs[(size_t)prevActive].path.empty())
            app->lastFile = app->tabs[(size_t)prevActive].path;
        else if (!prevLast.empty())
            app->lastFile = prevLast;
        saveState(*app);
        DestroyWindow(h);
        return 0;
    }

    case WM_DESTROY:
        translateShutdown(*app);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nShow) {
    using SetDpiCtx = BOOL(WINAPI*)(HANDLE);
    if (auto fn = (SetDpiCtx)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))
        fn((HANDLE)-4);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    App app;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring openArg;
    bool hasDark = false, hasLight = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--dark") hasDark = true;
            else if (a == L"--light") hasLight = true;
            else if (a == L"--register") { registerShell(true); LocalFree(argv); return 0; }
            else if (a == L"--unregister") { registerShell(false); LocalFree(argv); return 0; }
            else if (!a.empty() && a[0] != L'-') openArg = a;
        }
        LocalFree(argv);
    }
    app.forceTheme = hasDark ? 1 : (hasLight ? 2 : 0);
    app.themeDark = hasDark || (!hasLight && systemDark());

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"MDReader.SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND prev = FindWindowW(L"MdReaderWindow", nullptr)) {
            if (!openArg.empty()) {
                COPYDATASTRUCT cds = {1, (DWORD)((openArg.size() + 1) * sizeof(wchar_t)), (void*)openArg.c_str()};
                SendMessageW(prev, WM_COPYDATA, 0, (LPARAM)&cds);
            }
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        return 0;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"MdReaderWindow";
    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(0, L"MdReaderWindow", L"MdReader", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1180, 820, nullptr, nullptr, hInst, &app);
    if (!hwnd) return 1;

    app.pendingFile = openArg;
    loadState(app);
    applyWindowChrome(hwnd, app.themeDark);
    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);
    PostMessageW(hwnd, WM_APP_INIT, 0, 0);
    SetTimer(hwnd, 2, 530, nullptr);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        // Some keyboard layouts produce printable characters for zoom shortcuts.
        const bool zoomKey = m.message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000)
            && !(GetKeyState(VK_MENU) & 0x8000)
            && (m.wParam == VK_OEM_PLUS || m.wParam == VK_ADD || m.wParam == VK_OEM_MINUS
                || m.wParam == VK_SUBTRACT || m.wParam == '0' || m.wParam == VK_NUMPAD0);
        if (!zoomKey) TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (mutex) CloseHandle(mutex);
    return 0;
}
