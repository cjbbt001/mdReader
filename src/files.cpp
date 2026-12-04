#include "files.h"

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

bool writeHandleAll(HANDLE file, const std::string& utf8) {
    const DWORD size = static_cast<DWORD>(utf8.size());
    DWORD written = 0;
    if (size && (!WriteFile(file, utf8.data(), size, &written, nullptr) || written != size))
        return false;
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

bool writeAllText(const std::wstring& path, const std::wstring& text,
                  const FileStamp* expected, FileStamp* saved) {
    if (text.size() > INT_MAX) return false;
    int need = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(), (int)text.size(),
                                   nullptr, 0, nullptr, nullptr);
    if (!text.empty() && need <= 0) return false;
    std::string utf8((size_t)need, '\0');
    if (need && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(), (int)text.size(),
                                   utf8.data(), need, nullptr, nullptr) != need) return false;

    bool createNew = false;
    if (expected) {
        createNew = !expected->exists;
    } else {
        DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            createNew = true;
        } else if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            return false;
        }
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              createNew ? CREATE_NEW : OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    if (!createNew && expected) {
        const auto current = stampFromHandle(file);
        if (!current || *current != *expected) {
            CloseHandle(file);
            return false;
        }
    }

    const bool ok = writeHandleAll(file, utf8);
    const bool closed = CloseHandle(file) != 0;
    if (!ok || !closed) {
        if (createNew) DeleteFileW(path.c_str());
        return false;
    }

    if (saved) {
        const auto result = fileStamp(path);
        if (!result || !result->exists) return false;
        *saved = *result;
    }
    return true;
}
