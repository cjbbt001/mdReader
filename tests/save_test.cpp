// g++ -std=c++20 -Isrc tests/save_test.cpp src/files.cpp src/editor.cpp -lole32 -static -o build/save_test.exe
#include "../src/files.h"
#include <cstdlib>

#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "save_test:%d: %s (Win32 %lu)\n", __LINE__, #test, GetLastError()); \
    std::exit(1); } } while (false)

static std::wstring read(const std::wstring& path) {
    std::wstring text;
    FileStamp stamp;
    bool bom;
    CHECK(readDocument(path, text, bom, stamp));
    return bom ? L"\uFEFF" + text : text;
}

static void removeFile(const std::wstring& path) {
    CHECK(DeleteFileW(path.c_str()));
}

static void testOverwrite(const std::wstring& root) {
    const auto path = root + L"existing.md";
    const auto original = std::wstring(70000, L'x') + L"\n原文";
    CHECK(writeAllText(path, original));
    const auto before = fileStamp(path);
    CHECK(before && before->exists);
    Tab tab;
    tab.utf8Bom = true;
    tab.lineEnding = LineEnding::CRLF;
    tab.ed.setText(L"新内容\n🙂");
    std::wstring error;
    CHECK(saveDocument(tab, path, *before, error));
    CHECK(read(path) == L"\uFEFF新内容\r\n🙂");
    CHECK(tab.fileStamp.id == before->id && tab.fileStamp == fileStamp(path));
    CHECK(!saveDocument(tab, path, *before, error)); // stale stamp
    CHECK(!saveDocument(tab, path, {}, error));      // create-new collision
    CHECK(read(path) == L"\uFEFF新内容\r\n🙂");

    // Lock a byte past EOF. Backup/restore can still read and write the original range.
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(LockFile(lock, 128, 0, 1, 0));
    tab.ed.setText(original);
    CHECK(!saveDocument(tab, path, tab.fileStamp, error));
    CHECK(error.find(L"已恢复") != std::wstring::npos);
    CHECK(CloseHandle(lock));
    CHECK(read(path) == L"\uFEFF新内容\r\n🙂");
    CHECK(tab.ed.text() == original);
    CHECK(saveDocument(tab, path, *fileStamp(path), error));
    CHECK(read(path) == L"\uFEFF" + std::wstring(70000, L'x') + L"\r\n原文");
    tab.utf8Bom = false;
    tab.ed.setText(L"");
    CHECK(saveDocument(tab, path, tab.fileStamp, error));
    CHECK(read(path).empty());
    removeFile(path);
}

static void testDraft(const std::wstring& root) {
    const auto path = root + L"文 档.md";
    const auto dir = root + L"文 档.assets\\";
    CHECK(writeAllText(path, L"old"));
    CHECK(CreateDirectoryW(dir.c_str(), nullptr));
    CHECK(writeAllText(dir + L"a (1).png", L"unrelated"));
    Tab tab;
    CHECK(ensureDraftImgDir(tab));
    const auto temp = tab.draftImgDir;
    for (std::wstring name : {L"a (1).png", L"b.png", L"c.png"}) {
        CHECK(writeNewImage(temp + name, {'p','n','g'}));
        tab.draftImages.emplace_back(name, *fileStamp(temp + name));
    }
    CHECK(writeAllText(temp + L"unowned.txt", L"keep"));
    const auto old = L"![](.draft/a%20%281%29.png)";
    const auto now = L"![](文%20档.assets/a%20%281%29-1.png)";
    const auto ignored = L" | .draft/a%20%281%29.png ![](.draft/../unowned.txt)";
    tab.ed.setText(L"![](.draft/b.png)");
    tab.ed.undo.push_back(tab.ed.capture(1000));
    tab.ed.lines[0] = L"![](.draft/c.png)";
    tab.ed.redo.push_back(tab.ed.capture(1100));
    tab.ed.lines[0] = std::wstring(old) + ignored;
    tab.ed.caret.col = (int)wcslen(old);
    tab.ed.anchor = tab.ed.caret;
    const auto before = *fileStamp(path);
    const auto version = tab.ed.version;
    std::wstring error;

    // The second source fails after the first copy. No partial destination survives.
    CHECK(MoveFileW((temp + L"b.png").c_str(), (temp + L"offline.png").c_str()));
    CHECK(!saveDocument(tab, path, before, error));
    CHECK(!fileStamp(dir + L"a (1)-1.png")->exists);
    CHECK(MoveFileW((temp + L"offline.png").c_str(), (temp + L"b.png").c_str()));

    // Simulate a target another program changed between selecting it and committing.
    CHECK(!saveDocument(tab, path, {}, error));
    CHECK(tab.ed.version == version && tab.ed.text() == std::wstring(old) + ignored);
    CHECK(tab.ed.redo.back().lines[0] == L"![](.draft/c.png)");
    CHECK(tab.draftImgDir == temp && read(temp + L"b.png") == L"png");
    CHECK(!fileStamp(dir + L"a (1)-1.png")->exists && !fileStamp(dir + L"b.png")->exists);
    CHECK(read(path) == L"old" && read(dir + L"a (1).png") == L"unrelated");

    CHECK(saveDocument(tab, path, before, error));
    CHECK(tab.ed.text() == std::wstring(now) + ignored && read(path) == tab.ed.text());
    CHECK(tab.ed.caret.col == (int)wcslen(now) && tab.ed.caret == tab.ed.anchor);
    CHECK(tab.ed.redoStep() && tab.ed.text() == L"![](文%20档.assets/c.png)");
    CHECK(tab.ed.undoStep() && tab.ed.undoStep() && tab.ed.text() == L"![](文%20档.assets/b.png)");
    CHECK(tab.draftImgDir.empty() && tab.draftImages.empty());
    CHECK(read(temp + L"unowned.txt") == L"keep");
    CHECK(read(dir + L"a (1).png") == L"unrelated");
    for (std::wstring name : {L"a (1)-1.png", L"b.png", L"c.png"}) {
        CHECK(read(dir + name) == L"png");
        removeFile(dir + name);
    }
    removeFile(dir + L"a (1).png");
    removeFile(temp + L"unowned.txt");
    removeFile(path);
    CHECK(RemoveDirectoryW(dir.c_str()));
    CHECK(RemoveDirectoryW(temp.c_str()));
}

static void testReplacedImage(const std::wstring& root) {
    Tab tab;
    CHECK(ensureDraftImgDir(tab));
    const auto dir = tab.draftImgDir;
    const auto image = dir + L"image.png";
    CHECK(writeNewImage(image, {'a'}));
    CHECK(!writeNewImage(image, {'b'}) && read(image) == L"a");
    tab.draftImages.emplace_back(L"image.png", *fileStamp(image));
    tab.ed.setText(L"![](.draft/image.png)");
    CHECK(MoveFileW(image.c_str(), (dir + L"original.png").c_str()));
    CHECK(writeNewImage(image, {'b'}));
    std::wstring error;
    CHECK(!saveDocument(tab, root + L"draft.md", {}, error));
    CHECK(!fileStamp(root + L"draft.md")->exists);
    CHECK(GetFileAttributesW((root + L"draft.assets").c_str()) == INVALID_FILE_ATTRIBUTES);
    cleanupDraftImgDir(tab);
    CHECK(read(image) == L"b" && read(dir + L"original.png") == L"a");
    removeFile(image);
    removeFile(dir + L"original.png");
    CHECK(RemoveDirectoryW(dir.c_str()));
}

int main() {
    Tab scratch;
    CHECK(ensureDraftImgDir(scratch));
    testOverwrite(scratch.draftImgDir);
    testDraft(scratch.draftImgDir);
    testReplacedImage(scratch.draftImgDir);
    CHECK(RemoveDirectoryW(scratch.draftImgDir.c_str())); // catches leftover backup files
    std::puts("save_test passed");
}
