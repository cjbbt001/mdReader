#pragma once
#include "tab.h"
#include <optional>

std::optional<FileStamp> fileStamp(const std::wstring& path);
std::optional<std::wstring> canonicalFilePath(const std::wstring& path);
std::optional<std::wstring> findRenamedPath(const std::wstring& oldPath, const FileStamp& oldStamp);
bool readDocument(const std::wstring& path, std::wstring& text, bool& bom, FileStamp& stamp);
void setEncoding(Tab& tab, const std::wstring& text, bool bom);
std::wstring documentText(const Tab& tab);
bool writeAllText(const std::wstring& path, const std::wstring& text,
                  const FileStamp* expected = nullptr, FileStamp* saved = nullptr,
                  std::wstring* error = nullptr);

std::wstring encodeMdLinkPath(const std::wstring& name);
bool assetsDirForPath(const std::wstring& path, std::wstring* dir, std::wstring* rel,
                      bool* created = nullptr);
bool ensureDraftImgDir(Tab& tab);
void cleanupDraftImgDir(Tab& tab);
std::wstring uniqueAttachName(const std::wstring& dir, const std::wstring& wanted);
bool writeNewImage(const std::wstring& path, const std::vector<BYTE>& bytes);
bool saveDocument(Tab& tab, const std::wstring& path, const FileStamp& expected, std::wstring& error);
