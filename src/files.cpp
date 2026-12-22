#include "files.h"
#include <algorithm>
#include <objbase.h>

namespace {

std::optional<FileStamp> stampFromHandle(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return std::nullopt;
    auto combine = [](DWORD high, DWORD low) { return (uint64_t(high) << 32) | low; };
    return FileStamp{combine(info.nFileIndexHigh, info.nFileIndexLow),
                     combine(info.nFileSizeHigh, info.nFileSizeLow),
                     combine(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime),
                     info.dwVolumeSerialNumber, true};
}

std::wstring normalizeWin32Path(std::wstring p) {
    if (_wcsnicmp(p.c_str(), L"\\\\?\\UNC\\", 8) == 0) {
        p.replace(0, 8, L"\\\\");
    } else if (_wcsnicmp(p.c_str(), L"\\\\?\\", 4) == 0) {
        p.erase(0, 4);
    }
    return p;
}

std::optional<std::wstring> finalPathFromHandle(HANDLE file) {
    DWORD need = GetFinalPathNameByHandleW(file, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!need) return std::nullopt;
    std::wstring buf((size_t)need, L'\0');
    DWORD got = GetFinalPathNameByHandleW(file, buf.data(), need, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!got || got >= need) return std::nullopt;
    buf.resize(got);
    return normalizeWin32Path(std::move(buf));
}

bool containsRecycleBin(const std::wstring& p) {
    std::wstring low = p;
    for (wchar_t& c : low) c = (wchar_t)towlower((wint_t)c);
    return low.find(L"\\$recycle.bin\\") != std::wstring::npos;
}

std::wstring uniqueId() {
    GUID id;
    wchar_t buf[40];
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, buf, 40)) return {};
    return buf;
}

HANDLE createExclusive(const std::wstring& path) {
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ,
                       nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// Delete by handle so a failed write cannot remove a different file at the same path.
void discard(HANDLE file) {
    FILE_DISPOSITION_INFO info{TRUE};
    SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info));
    CloseHandle(file);
}

bool writeBytes(HANDLE file, const void* bytes, DWORD size) {
    DWORD written = 0;
    return !size || (WriteFile(file, bytes, size, &written, nullptr) && written == size);
}

// Stream the original bytes, including BOMs or non-UTF-8 data, with bounded memory.
bool copyContents(HANDLE from, HANDLE to, uint64_t size) {
    if (!SetFilePointerEx(from, {}, nullptr, FILE_BEGIN) ||
        !SetFilePointerEx(to, {}, nullptr, FILE_BEGIN)) return false;
    BYTE buf[65536];
    while (size) {
        DWORD n = (DWORD)std::min<uint64_t>(size, sizeof(buf)), read = 0;
        if (!ReadFile(from, buf, n, &read, nullptr) || read != n || !writeBytes(to, buf, n))
            return false;
        size -= n;
    }
    return SetEndOfFile(to) && FlushFileBuffers(to);
}

bool writeHandleAll(HANDLE file, const std::string& utf8) {
    if (!SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) ||
        !writeBytes(file, utf8.data(), (DWORD)utf8.size())) return false;
    return SetEndOfFile(file) != 0 && FlushFileBuffers(file) != 0;
}

}  // namespace

std::optional<FileStamp> fileStamp(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return FileStamp{};
        return std::nullopt;
    }
    const auto stamp = stampFromHandle(file);
    CloseHandle(file);
    return stamp;
}

std::optional<std::wstring> canonicalFilePath(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        CloseHandle(file);
        return std::nullopt;
    }
    auto res = finalPathFromHandle(file);
    CloseHandle(file);
    return res;
}

std::optional<std::wstring> findRenamedPath(const std::wstring& oldPath, const FileStamp& oldStamp) {
    if (!oldStamp.exists || oldStamp.id == 0 || oldPath.empty()) return std::nullopt;
    size_t slash = oldPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::nullopt;
    std::wstring parentDir = oldPath.substr(0, slash + 1);

    // Primary path (NTFS): look up by file ID using OpenFileById.
    HANDLE hDir = CreateFileW(parentDir.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hDir != INVALID_HANDLE_VALUE) {
        FILE_ID_DESCRIPTOR desc = {};
        desc.dwSize = sizeof(desc);
        desc.Type = FileIdType;
        desc.FileId.QuadPart = (LONGLONG)oldStamp.id;
        HANDLE hFile = OpenFileById(hDir, &desc, FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, 0);
        CloseHandle(hDir);
        if (hFile != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION info = {};
            const bool isFile = GetFileInformationByHandle(hFile, &info) &&
                                !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                                info.dwVolumeSerialNumber == oldStamp.volume;
            auto resolved = isFile ? finalPathFromHandle(hFile) : std::nullopt;
            CloseHandle(hFile);
            if (resolved && !resolved->empty() && !containsRecycleBin(*resolved) &&
                *resolved != oldPath &&
                GetFileAttributesW(resolved->c_str()) != INVALID_FILE_ATTRIBUTES) {
                return resolved;
            }
        }
    }

    // Fallback (FAT32 / exFAT / network shares): scan parent directory for matching volume + file ID.
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW((parentDir + L"*").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring candidate = parentDir + fd.cFileName;
            auto st = fileStamp(candidate);
            if (st && st->exists && st->volume == oldStamp.volume && st->id == oldStamp.id) {
                FindClose(hf);
                if (candidate != oldPath) return candidate;
                return std::nullopt;
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    return std::nullopt;
}

bool readDocument(const std::wstring& path, std::wstring& text, bool& bom, FileStamp& stamp) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const auto current = stampFromHandle(file);
    if (!current || current->size > INT_MAX) { CloseHandle(file); return false; }
    std::string s((size_t)current->size, '\0');
    DWORD count = 0;
    const bool read = s.empty() || (ReadFile(file, s.data(), (DWORD)s.size(), &count, nullptr) && count == s.size());
    CloseHandle(file);
    if (!read) return false;
    bom = s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
        (unsigned char)s[2] == 0xBF;
    if (bom) s.erase(0, 3);
    stamp = *current;
    if (s.empty()) { text.clear(); return true; }
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                           (int)s.size(), nullptr, 0);
    if (!length) return false;
    text.resize(length);
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(),
                               text.data(), length) == length;
}

void setEncoding(Tab& tab, const std::wstring& text, bool bom) {
    tab.utf8Bom = bom;
    const size_t pos = text.find_first_of(L"\r\n");
    tab.lineEnding = LineEnding::LF;
    if (pos != std::wstring::npos && text[pos] == L'\r')
        tab.lineEnding = pos + 1 < text.size() && text[pos + 1] == L'\n'
                        ? LineEnding::CRLF : LineEnding::CR;
}

std::wstring documentText(const Tab& tab) {
    std::wstring text;
    if (tab.utf8Bom) text += L'\uFEFF';
    const wchar_t* newline = L"\n";
    if (tab.lineEnding == LineEnding::CRLF) newline = L"\r\n";
    if (tab.lineEnding == LineEnding::CR) newline = L"\r";
    for (int i = 0; i < tab.ed.lineCount(); ++i) {
        if (i) text += newline;
        text += tab.ed.line(i);
    }
    return text;
}

static bool commitText(const std::wstring& path, const std::wstring& text,
                       const FileStamp* expected, FileStamp* saved, std::wstring* error,
                       bool& keepAttachments) {
    if (error) error->clear();
    if (text.size() > INT_MAX) return false;
    int need = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(), (int)text.size(),
                                   nullptr, 0, nullptr, nullptr);
    if (!text.empty() && need <= 0) return false;
    std::string utf8((size_t)need, '\0');
    if (need && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(), (int)text.size(),
                                   utf8.data(), need, nullptr, nullptr) != need) return false;

    const auto before = expected ? std::optional<FileStamp>(*expected) : fileStamp(path);
    if (!before) return false;
    HANDLE file = before->exists
        ? CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
        : createExclusive(path);
    if (file == INVALID_HANDLE_VALUE) return false;

    // Keep the original file ID and hold the writer lock from stamp check through rollback.
    HANDLE backup = INVALID_HANDLE_VALUE;
    std::wstring backupPath;
    if (before->exists) {
        if (stampFromHandle(file) != before) {
            CloseHandle(file);
            return false;
        }
        const auto id = uniqueId();
        const auto base = path.find_last_of(L"\\/") + 1;
        // Leave room for the suffix on file systems with a 255-character name limit.
        backupPath = path.substr(0, base + 200) + L".mdreader-" + id + L".bak";
        if (!id.empty()) backup = createExclusive(backupPath);
        if (backup == INVALID_HANDLE_VALUE || !copyContents(file, backup, before->size)) {
            if (backup != INVALID_HANDLE_VALUE) discard(backup);
            CloseHandle(file);
            if (error) *error = L"无法创建恢复备份，原文件未修改。请检查目录权限和磁盘空间。";
            return false;
        }
    }

    if (!writeHandleAll(file, utf8)) {
        if (!before->exists) {
            discard(file);
            return false;
        }
        bool restored = copyContents(backup, file, before->size);
        if (restored) {
            FILETIME modified{(DWORD)before->modified, (DWORD)(before->modified >> 32)};
            SetFileTime(file, nullptr, nullptr, &modified);
        }
        if (CloseHandle(file) && restored) {
            discard(backup);
            if (error) *error = L"保存失败，已恢复磁盘上的原文件。";
        } else {
            keepAttachments = true;
            CloseHandle(backup);
            if (error) *error = L"保存失败，无法自动恢复。原文件备份位于\n" + backupPath;
        }
        return false;
    }
    // From here the new bytes may be on disk. Never discard images referenced by them.
    keepAttachments = true;
    const auto written = stampFromHandle(file);
    const bool closed = CloseHandle(file) != 0;
    const auto result = saved ? fileStamp(path) : written;
    if (!closed || !written || !result || !result->exists || result->id != written->id ||
        result->volume != written->volume || result->size != utf8.size()) {
        if (before->exists) {
            CloseHandle(backup);
            if (error) *error = L"无法确认保存结果。原文件备份位于\n" + backupPath;
        }
        return false;
    }
    if (before->exists) discard(backup);
    if (saved) *saved = *result;
    return true;
}

bool writeAllText(const std::wstring& path, const std::wstring& text,
                  const FileStamp* expected, FileStamp* saved, std::wstring* error) {
    bool unused = false;
    return commitText(path, text, expected, saved, error, unused);
}

std::wstring encodeMdLinkPath(const std::wstring& name) {
    std::wstring out;
    for (wchar_t c : name) {
        if (c == L'%') out += L"%25";
        else if (c == L' ') out += L"%20";
        else if (c == L'(') out += L"%28";
        else if (c == L')') out += L"%29";
        else if (c == L'#') out += L"%23";
        else out += c;
    }
    return out;
}

static bool plainDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool assetsDirForPath(const std::wstring& path, std::wstring* dir, std::wstring* rel, bool* created) {
    const size_t base = path.find_last_of(L"\\/") + 1;
    std::wstring name = path.substr(base);
    const size_t dot = name.find_last_of(L'.');
    if (dot && dot != std::wstring::npos) name.resize(dot);
    const std::wstring folder = name + L".assets";
    const std::wstring full = path.substr(0, base) + folder;
    const bool made = CreateDirectoryW(full.c_str(), nullptr) != 0;
    if (!made && !plainDirectory(full)) return false;
    if (created) *created = made;
    *dir = full + L"\\";
    *rel = encodeMdLinkPath(folder) + L"/";
    return true;
}

std::wstring uniqueAttachName(const std::wstring& dir, const std::wstring& wanted) {
    if (wanted.empty() || wanted.find_first_of(L"\\/:") != std::wstring::npos ||
        wanted.back() == L'.' || wanted.back() == L' ') return {};
    const size_t dot = wanted.find_last_of(L'.');
    const auto stem = wanted.substr(0, dot);
    const auto ext = wanted.substr(stem.size());
    for (int n = 0; n < 1000; ++n) {
        auto candidate = n ? stem + L"-" + std::to_wstring(n) + ext : wanted;
        if (GetFileAttributesW((dir + candidate).c_str()) == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() == ERROR_FILE_NOT_FOUND) return candidate;
            return {};
        }
    }
    return {};
}

bool writeNewImage(const std::wstring& path, const std::vector<BYTE>& bytes) {
    if (bytes.empty() || bytes.size() > MAXDWORD) return false;
    HANDLE file = createExclusive(path);
    if (file == INVALID_HANDLE_VALUE) return false;
    if (!writeBytes(file, bytes.data(), (DWORD)bytes.size()) || !FlushFileBuffers(file)) {
        discard(file);
        return false;
    }
    return CloseHandle(file) != 0;
}

bool ensureDraftImgDir(Tab& tab) {
    if (!tab.draftImgDir.empty()) return plainDirectory(tab.draftImgDir);
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    const auto id = uniqueId();
    if (!n || n >= MAX_PATH || id.empty()) return false;
    const auto dir = std::wstring(tmp) + L"MdReader-draft-" + id;
    if (!CreateDirectoryW(dir.c_str(), nullptr)) return false;
    tab.draftImgDir = dir + L"\\";
    return true;
}

// Only ever use names and identities recorded by our image insertion paths, never
// a path decoded from the document. Refuse replacements and reparse points.
static HANDLE openDraftImage(const Tab& tab, const std::wstring& name,
                             const FileStamp& expected, DWORD access) {
    if (name.empty() || name.find_first_of(L"\\/:") != std::wstring::npos ||
        !plainDirectory(tab.draftImgDir)) return INVALID_HANDLE_VALUE;
    HANDLE file = CreateFileW((tab.draftImgDir + name).c_str(), access | FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return file;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || stampFromHandle(file) != expected) {
        CloseHandle(file);
        return INVALID_HANDLE_VALUE;
    }
    return file;
}

void cleanupDraftImgDir(Tab& tab) {
    if (tab.draftImgDir.empty()) return;
    for (const auto& [name, stamp] : tab.draftImages) {
        HANDLE file = openDraftImage(tab, name, stamp, DELETE);
        if (file != INVALID_HANDLE_VALUE) discard(file);
    }
    if (plainDirectory(tab.draftImgDir)) RemoveDirectoryW(tab.draftImgDir.c_str());
    tab.draftImages.clear();
    tab.draftImgDir.clear();
}

namespace {

struct StagedImage {
    std::wstring from, to;
    HANDLE file = INVALID_HANDLE_VALUE;
};

// Match only a complete link destination, not text containing a .draft/ substring.
size_t findLink(const std::wstring& text, const std::wstring& link, size_t pos = 0) {
    while ((pos = text.find(link, pos)) != std::wstring::npos) {
        const auto end = pos + link.size();
        size_t i = pos;
        bool angle = i && text[i - 1] == L'<';
        if (angle) --i;
        while (i && (text[i - 1] == L' ' || text[i - 1] == L'\t')) --i;
        if (i >= 2 && text[i - 2] == L']' && text[i - 1] == L'(' && end < text.size() &&
            (angle ? text[end] == L'>' : text[end] == L')' || iswspace(text[end]))) return pos;
        pos = end;
    }
    return std::wstring::npos;
}

bool usedInHistory(const Editor& editor, const std::wstring& link) {
    for (const auto* history : {&editor.undo, &editor.redo})
        for (const auto& state : *history)
            for (const auto& line : state.lines)
                if (findLink(line, link) != std::wstring::npos) return true;
    return false;
}

void rewriteLinks(std::wstring& text, const StagedImage& image, int line = -1,
                  Pos* caret = nullptr, Pos* anchor = nullptr) {
    size_t pos = 0;
    while ((pos = findLink(text, image.from, pos)) != std::wstring::npos) {
        text.replace(pos, image.from.size(), image.to);
        for (auto* p : {caret, anchor}) {
            if (!p || p->line != line || p->col <= (int)pos) continue;
            if (p->col >= (int)(pos + image.from.size()))
                p->col += (int)image.to.size() - (int)image.from.size();
            else
                p->col = std::min(p->col, (int)(pos + image.to.size()));
        }
        pos += image.to.size();
    }
}

void applyLinks(Editor& editor, const std::vector<StagedImage>& images) {
    auto rewrite = [&](auto& state) {
        size_t bytes = state.lines.size() * sizeof(std::wstring);
        for (int i = 0; i < (int)state.lines.size(); ++i) {
            auto& line = state.lines[i];
            if (line.find(L".draft/") != std::wstring::npos)
                for (const auto& image : images)
                    rewriteLinks(line, image, i, &state.caret, &state.anchor);
            bytes += (line.size() + 1) * sizeof(wchar_t);
        }
        return bytes;
    };
    rewrite(editor);
    for (auto* history : {&editor.undo, &editor.redo})
        for (auto& state : *history) state.bytes = rewrite(state);
    editor.trimUndo();
    editor.touch();
}

} // namespace

bool saveDocument(Tab& tab, const std::wstring& path, const FileStamp& expected, std::wstring& error) {
    std::wstring text = documentText(tab);
    std::vector<StagedImage> staged;
    std::wstring dir, rel;
    bool ready = true, madeDir = false;
    for (const auto& [name, stamp] : tab.draftImages) {
        const auto link = L".draft/" + encodeMdLinkPath(name);
        if (findLink(text, link) == std::wstring::npos && !usedInHistory(tab.ed, link)) continue;
        if (dir.empty() && !assetsDirForPath(path, &dir, &rel, &madeDir)) { ready = false; break; }
        auto dest = uniqueAttachName(dir, name);
        if (dest.empty()) { ready = false; break; }
        HANDLE src = openDraftImage(tab, name, stamp, GENERIC_READ);
        if (src == INVALID_HANDLE_VALUE) { ready = false; break; }
        HANDLE dst = createExclusive(dir + dest);
        staged.push_back({link, rel + encodeMdLinkPath(dest), dst});
        ready = dst != INVALID_HANDLE_VALUE && copyContents(src, dst, stamp.size);
        CloseHandle(src);
        if (!ready) break;
        rewriteLinks(text, staged.back());
    }

    // Keep exclusive handles through commit. Rollback can only delete files this
    // attempt created, even when another process is modifying the assets folder.
    bool keep = false;
    if (!ready) error = L"无法复制暂存图片，保存已取消。草稿和原文件已保留。";
    const bool ok = ready && commitText(path, text, &expected, &tab.fileStamp, &error, keep);
    for (const auto& image : staged) {
        if (image.file == INVALID_HANDLE_VALUE) continue;
        if (keep) CloseHandle(image.file);
        else discard(image.file);
    }
    if (!keep && madeDir && plainDirectory(dir)) RemoveDirectoryW(dir.c_str());
    if (!ok) return false;
    if (!staged.empty()) applyLinks(tab.ed, staged);
    cleanupDraftImgDir(tab);
    return true;
}
