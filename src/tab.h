#pragma once
#include "common.h"
#include "doc.h"
#include "layout.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

enum class Mode { Preview, Source };
enum class LineEnding { LF, CRLF, CR };

struct FileStamp {
    uint64_t id = 0, size = 0, modified = 0;
    DWORD volume = 0;
    bool exists = false;
    bool operator==(const FileStamp&) const = default;
};

struct Pos {
    int line = 0, col = 0;
    bool operator==(const Pos& o) const { return line == o.line && col == o.col; }
    bool operator!=(const Pos& o) const { return !(*this == o); }
    bool operator<(const Pos& o) const { return line < o.line || (line == o.line && col < o.col); }
};

struct Editor {
    std::vector<std::wstring> lines{std::wstring()};
    Pos caret;
    Pos anchor;
    int goalCol = -1;
    float goalX = -1.f;
    uint64_t version = 1;
    bool modified = false;

    struct Snapshot {
        std::vector<std::wstring> lines;
        Pos caret, anchor;
        uint64_t tick = 0;
        size_t bytes = 0;
    };
    std::vector<Snapshot> undo, redo;

    bool hasSelection() const { return !(caret == anchor); }
    void selRange(Pos* a, Pos* b) const {
        if (anchor < caret) { *a = anchor; *b = caret; }
        else { *a = caret; *b = anchor; }
    }
    const std::wstring& line(int i) const { return lines[(size_t)i]; }
    int lineCount() const { return (int)lines.size(); }
    std::wstring text() const;
    void setText(const std::wstring& s);
    void touch() { ++version; modified = true; }

    void snapshot(uint64_t now);
    bool undoStep();
    bool redoStep();
    Snapshot capture(uint64_t tick) const;
    void trimUndo();

    void moveTo(Pos p, bool extend);
    void moveBy(int dLine, int dCol, bool extend);
    void moveLineEdge(bool toEnd, bool extend);
    void moveDocEdge(bool toEnd, bool extend);

    void insert(const std::wstring& s);
    void insertNewline(bool autoIndent, bool continueList);
    void backspace();
    void deleteForward();
    void deleteSelection();
    std::wstring selectedText() const;

    void wrapSelection(const std::wstring& before, const std::wstring& after);
    Pos indexToPos(size_t idx) const;
    size_t posToIndex(Pos p) const;
};

struct SourceLayout {
    float lineHeight = 0.f;
    float wrapWidth = -1.f;
    uint64_t version = 0;
    std::vector<int> rows;
    std::vector<float> lineY;
    float totalH = 0.f;
    int cacheFirst = 0;
    std::vector<ComPtr<IDWriteTextLayout>> cache;

    void invalidate() {
        wrapWidth = -1.f;
        version = 0;
        cache.clear();
        cacheFirst = 0;
    }
};

struct Tab {
    Doc doc;
    Layout lay;
    SourceLayout src;
    std::vector<TocEntry> toc;

    Mode mode = Mode::Preview;
    float scrollY = 0.f;
    float srcScrollY = 0.f;
    Editor ed;

    std::wstring path, name;
    std::wstring draftImgDir;
    std::vector<std::pair<std::wstring, FileStamp>> draftImages;
    FileStamp fileStamp;
    bool diskChanged = false;
    bool diskChangeDismissed = false;
    FileStamp ignoredDiskStamp;
    bool dirty = false;
    bool utf8Bom = false;
    LineEnding lineEnding = LineEnding::LF;
    bool previewStale = false;
    bool revealEditor = false;
    int editFirst = -1, editLast = -1;
    int pendingBlock = -1;
    float pendingOffset = 0.f;
    float pendingHeight = 0.f;
    float layoutWidth = -1.f;
    int charCount = 0;
    std::unordered_map<int, float> hScroll;
};
