#include "app.h"
#include "chrome.h"
#include <algorithm>
#include <cmath>
#include <shellapi.h>
#include <shlwapi.h>
#include <unordered_set>

namespace {

size_t editOffset(const Tab& tab, Pos pos) {
    if (pos.line < tab.editFirst) return 0;
    size_t offset = 0;
    for (int line = tab.editFirst; line <= tab.editLast; ++line) {
        if (line == pos.line) return offset + pos.col;
        offset += tab.ed.line(line).size();
        if (line < tab.editLast) ++offset;
    }
    return offset;
}

Pos editPosition(const Tab& tab, size_t offset) {
    for (int line = tab.editFirst; line <= tab.editLast; ++line) {
        size_t length = tab.ed.line(line).size();
        if (offset <= length || line == tab.editLast)
            return {line, (int)std::min(length, offset)};
        offset -= length + 1;
    }
    return tab.ed.caret;
}

const Item* itemAt(const App& app, float y) {
    const auto& items = app.tab().lay.items;
    auto it = std::lower_bound(items.begin(), items.end(), y,
                               [](const Item& item, float target) { return item.y + item.h <= target; });
    return it != items.end() && it->y <= y ? &*it : nullptr;
}

const Item* topItem(const Tab& tab) {
    auto it = std::upper_bound(tab.lay.items.begin(), tab.lay.items.end(), tab.scrollY,
                               [](float y, const Item& item) { return y < item.y; });
    return it == tab.lay.items.begin() ? nullptr : &*std::prev(it);
}

int topLine(const Tab& tab) {
    if (tab.pendingBlock >= 0 && tab.pendingBlock < (int)tab.doc.blocks.size())
        return tab.doc.blocks[(size_t)tab.pendingBlock].firstLine;
    const Item* top = topItem(tab);
    return top ? tab.doc.blocks[(size_t)top->blockIndex].firstLine : 0;
}

void anchorLine(App& app, int line, float offset) {
    Tab& tab = app.tab();
    if (!tab.doc.blocks.empty()) {
        scrollToBlock(app, std::min(blockForLine(tab.doc, line), (int)tab.doc.blocks.size() - 1), offset);
    } else {
        tab.scrollY = 0.f;
        ensureLayoutForView(app);
    }
}

void setEditRange(Tab& tab) {
    const int line = tab.ed.caret.line;
    tab.editFirst = tab.editLast = line;
    int index = blockForLine(tab.doc, line);
    if (index < (int)tab.doc.blocks.size()) {
        const Block& block = tab.doc.blocks[(size_t)index];
        if (block.firstLine <= line) {
            tab.editFirst = block.firstLine;
            tab.editLast = std::min(block.lastLine, tab.ed.lineCount() - 1);
        }
    }
}

void revealEditor(App& app, bool scrollVertically) {
    Tab& tab = app.tab();
    tab.revealEditor = scrollVertically;
    ensureLayoutForView(app);
    revealPreviewCaret(app, scrollVertically);
    app.caretOn = true;
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void refreshDoc(App& app) {
    Doc doc;
    parseText(app.tab().ed.text(), doc);
    updateDocumentLayout(app, std::move(doc));
    buildToc(app.tab().doc, app.tab().toc);
    app.tab().previewStale = false;
}

void focusPreviewEdit(App& app, Pos pos, bool extend, bool scrollVertically) {
    Tab& tab = app.tab();
    if (tab.editFirst >= 0 && (pos.line < tab.editFirst || pos.line > tab.editLast)) {
        Pos anchor = tab.ed.anchor;
        app.hoverLink.clear();
    finishPreviewEdit(app);
        if (extend) tab.ed.anchor = anchor;
    }
    tab.ed.moveTo(pos, extend);
    if (tab.editFirst < 0) {
        setEditRange(tab);
        layoutPreviewEditor(app);
    }
    revealEditor(app, scrollVertically);
}

int linkAt(const std::vector<Run>& runs, IDWriteTextLayout* layout, float x, float y) {
    DWRITE_HIT_TEST_METRICS hit = {};
    BOOL trailing = FALSE, inside = FALSE;
    if (!layout || FAILED(layout->HitTestPoint(x, y, &trailing, &inside, &hit)) || !inside) return -1;
    size_t offset = hit.textPosition;
    for (const auto& run : runs) {
        if (offset < run.text.size()) return run.link;
        offset -= run.text.size();
    }
    return -1;
}

std::wstring unescapeUrl(const std::wstring& value) {
    if (value.empty()) return {};
    DWORD len = (DWORD)value.size() + 1;
    std::wstring out(len, L'\0');
    if (SUCCEEDED(UrlUnescapeW(const_cast<wchar_t*>(value.c_str()), out.data(), &len, URL_UNESCAPE_AS_UTF8))) {
        out.resize(len);
        return out;
    }
    return value;
}

bool isMarkdownExt(const wchar_t* ext) {
    return _wcsicmp(ext, L".md") == 0 || _wcsicmp(ext, L".markdown") == 0 ||
           _wcsicmp(ext, L".mdown") == 0 || _wcsicmp(ext, L".mkd") == 0;
}

std::wstring headingSlug(const std::wstring& text) {
    std::wstring slug;
    for (wchar_t c : text) {
        if (iswspace(c)) slug += L'-';
        else if (iswalnum(c) || c == L'-' || c == L'_' || (c >= 0x80 && !iswpunct(c)))
            slug += (wchar_t)towlower(c);
    }
    return slug;
}

bool isFencedCloseLine(const std::wstring& line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == L' ' || line[i] == L'\t')) ++i;
    if (i + 3 > line.size()) return false;
    wchar_t ch = line[i];
    if (ch != L'`' && ch != L'~') return false;
    size_t cnt = 0;
    while (i < line.size() && line[i] == ch) { ++cnt; ++i; }
    if (cnt < 3) return false;
    while (i < line.size() && (line[i] == L' ' || line[i] == L'\t')) ++i;
    return i == line.size();
}

Pos hitRunsToSourcePos(const Tab& tab, const Block& block, size_t offset) {
    Pos pos{block.firstLine, 0};
    for (const auto& run : block.runs) {
        for (wchar_t ch : run.text) {
            bool found = false;
            for (int line = pos.line; line <= block.lastLine; ++line) {
                size_t at = tab.ed.line(line).find(ch, line == pos.line ? pos.col : 0);
                if (at == std::wstring::npos) continue;
                pos = {line, (int)at};
                found = true;
                break;
            }
            if (offset == 0) return pos;
            --offset;
            if (found) ++pos.col;
        }
    }
    int last = std::clamp(block.lastLine, 0, tab.ed.lineCount() - 1);
    return {last, (int)tab.ed.line(last).size()};
}

Pos hitCodeToSourcePos(const Tab& tab, const Block& block, const Item& item, float x, float localY) {
    int firstCodeLine = block.firstLine + (block.fenced ? 1 : 0);
    firstCodeLine = std::clamp(firstCodeLine, 0, tab.ed.lineCount() - 1);
    int lastCodeLine = std::clamp(block.lastLine, firstCodeLine, tab.ed.lineCount() - 1);
    if (block.fenced && lastCodeLine > firstCodeLine && isFencedCloseLine(tab.ed.line(lastCodeLine)))
        --lastCodeLine;
    if (!item.tl) return {firstCodeLine, 0};

    std::wstring code = block.code;
    if (!code.empty() && code.back() == L'\n') code.pop_back();
    DWRITE_HIT_TEST_METRICS hit = {};
    BOOL trailing = FALSE, inside = FALSE;
    if (FAILED(item.tl->HitTestPoint(std::max(0.f, x - (item.x + 14.f)),
                                     std::clamp(localY - (item.y + item.codePadY), 0.f,
                                                std::max(0.f, item.h - item.codePadY * 2.f - 0.5f)),
                                     &trailing, &inside, &hit))) {
        return {firstCodeLine, 0};
    }
    size_t offset = std::min(code.size(), (size_t)(hit.textPosition + (trailing ? hit.length : 0)));
    int lineDelta = 0, col = 0;
    for (size_t i = 0; i < offset; ++i) {
        if (code[i] == L'\n') { ++lineDelta; col = 0; }
        else ++col;
    }
    int ln = std::clamp(firstCodeLine + lineDelta, firstCodeLine, lastCodeLine);
    col = std::clamp(col, 0, (int)tab.ed.line(ln).size());
    return {ln, col};
}

}  // namespace

float itemHScrollOffset(const Tab& tab, const Item& it) {
    if (it.tableW <= it.w + 1.f) return 0.f;
    auto found = tab.hScroll.find(it.blockIndex);
    if (found == tab.hScroll.end()) return 0.f;
    return std::clamp(found->second, 0.f, std::max(0.f, it.tableW - it.w));
}

bool previewHitHScrollBar(App& app, float x, float y, int& blockOut, float& thumbXOut,
                          float& thumbWOut, float& trackXOut, float& trackWOut,
                          float& maxScrollOut) {
    if (!app.hasTab() || app.tab().mode != Mode::Preview) return false;
    const Tab& tab = app.tab();
    const float localY = y - app.contentTop() + tab.scrollY;
    const Item* item = itemAt(app, localY);
    if (!item || item->scrollBarH <= 0.f || item->tableW <= item->w + 1.f) return false;
    const float barTop = item->y + item->h - item->scrollBarH;
    if (localY < barTop - 2.f || localY > item->y + item->h + 2.f) return false;
    if (x < item->x || x > item->x + item->w) return false;

    const float trackX = item->x + 8.f;
    const float trackW = std::max(24.f, item->w - 16.f);
    const float maxScroll = std::max(1.f, item->tableW - item->w);
    const float thumbW = std::min(trackW, std::max(36.f, trackW * (item->w / item->tableW)));
    const float sx = itemHScrollOffset(tab, *item);
    const float thumbX = trackX + (trackW - thumbW) * (sx / maxScroll);

    blockOut = item->blockIndex;
    thumbXOut = thumbX;
    thumbWOut = thumbW;
    trackXOut = trackX;
    trackWOut = trackW;
    maxScrollOut = maxScroll;
    return true;
}

bool previewScrollItemHorizAt(App& app, float x, float y, float dx) {
    if (!app.hasTab() || app.tab().mode != Mode::Preview) return false;
    Tab& tab = app.tab();
    const float localY = y - app.contentTop() + tab.scrollY;
    const Item* item = itemAt(app, localY);
    if (!item || item->tableW <= item->w + 1.f) return false;
    if (x < item->x || x > item->x + item->w) return false;
    float cur = itemHScrollOffset(tab, *item);
    float maxScroll = std::max(0.f, item->tableW - item->w);
    float next = std::clamp(cur + dx, 0.f, maxScroll);
    if (next == cur) return true;
    tab.hScroll[item->blockIndex] = next;
    InvalidateRect(app.hwnd, nullptr, FALSE);
    return true;
}

int blockForLine(const Doc& doc, int line) {
    auto it = std::lower_bound(doc.blocks.begin(), doc.blocks.end(), line,
                               [](const Block& block, int target) { return block.lastLine < target; });
    return (int)(it - doc.blocks.begin());
}

void syncEditorToPreview(App& app) {
    Tab& tab = app.tab();
    const int line = srcTopLine(app);
    if (tab.previewStale) {
        parseText(tab.ed.text(), tab.doc);
        buildToc(tab.doc, tab.toc);
        tab.previewStale = false;
        tab.pendingBlock = -1;
        layoutReset(app);
    }
    anchorLine(app, line, -10.f);
}

void exitPreviewInlineEdit(App& app) {
    Tab& tab = app.tab();
    if (tab.editFirst < 0) return;
    app.composing = false;
    app.imeComp.clear();
    app.imeCompCursor = 0;
    clearPreviewLayout(app);
    tab.editFirst = tab.editLast = -1;
    tab.revealEditor = false;
    if (tab.previewStale) refreshDoc(app);
    ensureLayoutForView(app);
}

void finishPreviewEdit(App& app) {
    Tab& tab = app.tab();
    if (tab.editFirst < 0) return;
    exitPreviewInlineEdit(app);
    tab.ed.moveTo(tab.ed.caret, false);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void startPreviewEdit(App& app, Pos pos, bool extend) {
    focusPreviewEdit(app, pos, extend, true);
}

void updatePreviewEditor(App& app, bool changed) {
    Tab& tab = app.tab();
    if (changed) {
        tab.dirty = true;
        tab.previewStale = true;
        updateCharCount(tab);
        app.matches.clear();
        app.findIndex = -1;
        app.findCount = 0;
    }
    if (tab.mode == Mode::Source) {
        edEnsureCaretVisible(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }

    const int line = tab.ed.caret.line;
    if (changed) {
        refreshDoc(app);
        setEditRange(tab);
        layoutPreviewEditor(app);
    } else if (line < tab.editFirst || line > tab.editLast) {
        startPreviewEdit(app, tab.ed.caret, false);
        return;
    }
    revealEditor(app, true);
}

bool previewCaretPoint(App& app, float& x, float& y, float& height) {
    const Tab& tab = app.tab();
    const PreviewEdit& edit = tab.lay.edit;
    if (edit.block < 0) return false;
    UINT32 offset = (UINT32)editOffset(tab, tab.ed.caret);
    const bool prefix = offset < edit.prefixLength && edit.prefix && edit.compLen == 0;
    if (!prefix && edit.compLen > 0 && !app.imeComp.empty()) {
        offset = std::max(offset, edit.prefixLength) +
                 (UINT32)std::clamp(app.imeCompCursor, 0, (int)app.imeComp.size());
    }
    const auto& layout = prefix ? edit.prefix : edit.text;
    DWRITE_HIT_TEST_METRICS hit = {};
    x = y = 0.f;
    if (layout)
        layout->HitTestTextPosition(prefix ? offset : offset - edit.prefixLength, FALSE, &x, &y, &hit);
    x += prefix ? edit.prefixX : edit.x;
    if (edit.lineHeight > 0.f) y = std::round(y / edit.lineHeight) * edit.lineHeight;
    y += edit.y + app.contentTop() - tab.scrollY;
    height = edit.lineHeight;
    return true;
}

bool previewSelectionRect(App& app, D2D1_RECT_F& out) {
    if (!app.hasTab()) return false;
    const Tab& tab = app.tab();
    if (!tab.ed.hasSelection()) return false;

    Pos start, end;
    tab.ed.selRange(&start, &end);

    const PreviewEdit& edit = tab.lay.edit;
    if (edit.block >= 0) {
        const UINT32 first = (UINT32)editOffset(tab, start);
        const UINT32 last = (UINT32)editOffset(tab, end);
        if (last <= first) return false;

        bool found = false;
        D2D1_RECT_F bounds = {};
        const float yShift = app.contentTop() - tab.scrollY;
        auto collect = [&](IDWriteTextLayout* layout, float x, UINT32 offset, UINT32 limit) {
            if (!layout) return;
            const UINT32 from = std::max(first, offset);
            const UINT32 to = std::min(last, limit);
            if (to <= from) return;
            UINT32 count = 0;
            layout->HitTestTextRange(from - offset, to - from, x, edit.y + yShift, nullptr, 0, &count);
            if (!count) return;
            std::vector<DWRITE_HIT_TEST_METRICS> hits(count);
            if (FAILED(layout->HitTestTextRange(from - offset, to - from, x, edit.y + yShift,
                                                hits.data(), count, &count)))
                return;
            for (const auto& h : hits) {
                D2D1_RECT_F r = rect(h.left, h.top, h.left + h.width, h.top + h.height);
                if (!found) { bounds = r; found = true; }
                else {
                    bounds.left = std::min(bounds.left, r.left);
                    bounds.top = std::min(bounds.top, r.top);
                    bounds.right = std::max(bounds.right, r.right);
                    bounds.bottom = std::max(bounds.bottom, r.bottom);
                }
            }
        };
        collect(edit.prefix.get(), edit.prefixX, 0, edit.prefixLength);
        collect(edit.text.get(), edit.x, edit.prefixLength, UINT32_MAX);
        if (!found) return false;
        out = bounds;
        return true;
    }

    const float yShift = app.contentTop() - tab.scrollY;
    bool found = false;
    D2D1_RECT_F bounds = {};
    for (const auto& it : tab.lay.items) {
        if (it.y + it.h < tab.scrollY || it.y > tab.scrollY + app.viewH()) continue;
        if (it.blockIndex < 0 || it.blockIndex >= (int)tab.doc.blocks.size()) continue;
        const Block& b = tab.doc.blocks[(size_t)it.blockIndex];
        if (b.lastLine < start.line || b.firstLine > end.line) continue;
        D2D1_RECT_F r = rect(it.x, it.y + yShift, it.x + it.w, it.y + it.h + yShift);
        if (!found) { bounds = r; found = true; }
        else {
            bounds.left = std::min(bounds.left, r.left);
            bounds.top = std::min(bounds.top, r.top);
            bounds.right = std::max(bounds.right, r.right);
            bounds.bottom = std::max(bounds.bottom, r.bottom);
        }
    }
    if (!found) return false;
    out = bounds;
    return true;
}

bool previewMoveVertical(App& app, int deltaRows, bool extend) {
    Tab& tab = app.tab();
    const PreviewEdit& edit = tab.lay.edit;
    if (edit.block < 0 || !edit.text || edit.lineHeight <= 0.f || deltaRows == 0) return false;

    float cx = 0.f, cy = 0.f, ch = edit.lineHeight;
    if (!previewCaretPoint(app, cx, cy, ch)) return false;
    float localY = (cy - app.contentTop() + tab.scrollY) - edit.y;
    float targetY = localY + deltaRows * edit.lineHeight;
    if (targetY < 0.f || targetY >= edit.h - 0.5f) return false;

    float savedGoalX = tab.ed.goalX >= 0.f ? tab.ed.goalX : (cx - edit.x);
    DWRITE_HIT_TEST_METRICS hit = {};
    BOOL trailing = FALSE, inside = FALSE;
    if (FAILED(edit.text->HitTestPoint(std::max(0.f, savedGoalX), targetY + edit.lineHeight * 0.5f,
                                       &trailing, &inside, &hit)))
        return false;
    Pos nextPos = editPosition(tab, edit.prefixLength + hit.textPosition + (trailing ? hit.length : 0));
    if (nextPos == tab.ed.caret) return false;
    tab.ed.moveTo(nextPos, extend);
    tab.ed.goalX = savedGoalX;
    return true;
}

void revealPreviewCaret(App& app, bool scrollVertically) {
    Tab& tab = app.tab();
    if (scrollVertically && !tab.revealEditor) return;
    float x, y, height;
    if (!previewCaretPoint(app, x, y, height)) return;
    if (!scrollVertically) return;
    const float topSafe = app.contentTop() + app.toolbarInset() + 8.f;
    const float bottomSafe = app.cardBottom() - 8.f;
    float desiredY = tab.scrollY;
    if (y < topSafe) desiredY += y - topSafe;
    else if (y + height > bottomSafe) desiredY += y + height - bottomSafe;
    const float maxY = std::max(0.f, tab.lay.contentH - app.viewH());
    tab.scrollY = std::clamp(desiredY, 0.f, maxY);
    tab.revealEditor = !tab.lay.done && desiredY > maxY;
}

void drawPreviewEditor(App& app) {
    const Tab& tab = app.tab();
    const PreviewEdit& edit = tab.lay.edit;
    if (edit.block < 0 || edit.y + edit.h < tab.scrollY ||
        edit.y > tab.scrollY + app.viewH()) return;

    Pos start, end;
    tab.ed.selRange(&start, &end);
    const UINT32 first = (UINT32)editOffset(tab, start);
    const UINT32 last = (UINT32)editOffset(tab, end);

    auto draw = [&](IDWriteTextLayout* layout, float x, UINT32 offset, UINT32 limit) {
        if (!layout) return;
        const UINT32 from = std::max(first, offset);
        const UINT32 to = std::min(last, limit);
        if (to > from) {
            UINT32 count = 0;
            layout->HitTestTextRange(from - offset, to - from, x, edit.y, nullptr, 0, &count);
            if (count) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(count);
                if (SUCCEEDED(layout->HitTestTextRange(from - offset, to - from, x, edit.y,
                                                       hits.data(), count, &count))) {
                    for (const auto& h : hits)
                        app.rt->FillRectangle(rect(h.left, h.top, h.left + h.width, h.top + h.height),
                                              app.brSel.get());
                }
            }
        }
        app.rt->DrawTextLayout({x, edit.y}, layout, app.brText.get());
    };
    draw(edit.prefix.get(), edit.prefixX, 0, edit.prefixLength);
    draw(edit.text.get(), edit.x, edit.prefixLength, UINT32_MAX);

    float x, y, height;
    if (app.caretOn && !app.findOpen && GetFocus() == app.hwnd &&
        previewCaretPoint(app, x, y, height)) {
        y += tab.scrollY - app.contentTop();
        app.rt->FillRectangle(rect(x, y + height * 0.21f, x + 1.35f, y + height * 0.87f), app.brText.get());
    }
}

bool previewHitEditor(App& app, float x, float y, Pos& pos) {
    const Tab& tab = app.tab();
    const PreviewEdit& edit = tab.lay.edit;
    const float localY = y - app.contentTop() + tab.scrollY;
    if (edit.block < 0 || localY < edit.y - 4.f || localY > edit.y + edit.h + 4.f) return false;
    const bool prefix = edit.prefix && x < edit.x && localY < edit.y + edit.lineHeight;
    const auto& layout = prefix ? edit.prefix : edit.text;
    DWRITE_HIT_TEST_METRICS hit = {};
    BOOL trailing = FALSE, inside = FALSE;
    if (layout)
        layout->HitTestPoint(x - (prefix ? edit.prefixX : edit.x),
                             std::clamp(localY - edit.y, 0.f, std::max(0.f, edit.h - 0.5f)),
                             &trailing, &inside, &hit);
    pos = editPosition(tab, (prefix ? 0 : edit.prefixLength) +
                            hit.textPosition + (trailing ? hit.length : 0));
    return true;
}

bool previewHitPoint(App& app, float x, float y, Pos& pos) {
    if (!app.hasTab()) return false;
    const Tab& tab = app.tab();
    if (tab.lay.edit.block >= 0 && previewHitEditor(app, x, y, pos)) return true;
    const auto& items = tab.lay.items;
    if (items.empty()) { pos = {0, 0}; return true; }

    const float localY = y - app.contentTop() + tab.scrollY;
    auto it = std::lower_bound(items.begin(), items.end(), localY,
                               [](const Item& item, float target) { return item.y + item.h <= target; });
    const Item* item = nullptr;
    bool aboveFirst = false, belowLast = false, inGap = false;
    if (it == items.end()) {
        item = &items.back();
        belowLast = localY > item->y + item->h;
    } else if (it->y <= localY) {
        item = &*it;
    } else if (it == items.begin()) {
        item = &items.front();
        aboveFirst = true;
    } else {
        const Item* prev = &*std::prev(it);
        const Item* next = &*it;
        if (localY - (prev->y + prev->h) <= next->y - localY) {
            item = prev;
            belowLast = true;
        } else {
            item = next;
            aboveFirst = true;
        }
        inGap = true;
    }
    if (!item || item->blockIndex < 0 || item->blockIndex >= (int)tab.doc.blocks.size()) {
        pos = {0, 0};
        return true;
    }
    const Block& block = tab.doc.blocks[(size_t)item->blockIndex];
    if (aboveFirst && !inGap) { pos = {0, 0}; return true; }
    if (aboveFirst) { pos = {std::clamp(block.firstLine, 0, tab.ed.lineCount() - 1), 0}; return true; }
    if (belowLast) {
        int last = std::clamp(block.lastLine, 0, tab.ed.lineCount() - 1);
        pos = {last, (int)tab.ed.line(last).size()};
        return true;
    }

    if (item->kind == BKind::Code) {
        pos = hitCodeToSourcePos(tab, block, *item, x, localY);
        return true;
    }
    if (item->kind == BKind::Table && item->rows > 0 && item->cols > 0) {
        const float sx = itemHScrollOffset(tab, *item);
        const float tx = x + sx;
        int r = 0;
        for (int i = 0; i < item->rows; ++i) {
            r = i;
            if (localY < item->rowY[i] + item->rowH[i]) break;
        }
        int srcLine = r == 0 ? block.firstLine : std::min(block.lastLine, block.firstLine + r + 1);
        srcLine = std::clamp(srcLine, 0, tab.ed.lineCount() - 1);
        int col = (x > item->x + item->w * 0.5f) ? (int)tab.ed.line(srcLine).size() : 0;
        if (x >= item->x && x <= item->x + item->w) {
            for (int c = 0; c < item->cols; ++c) {
                if (tx >= item->colX[c] && tx < item->colX[c] + item->colW[c]) {
                    col = (c > 0 && r < (int)block.cells.size() && c < (int)block.cells[r].size())
                        ? 0 : col;
                    if (r < (int)block.cells.size() && c < (int)block.cells[r].size()) {
                        std::wstring cellText;
                        for (const auto& run : block.cells[r][c]) cellText += run.text;
                        if (!cellText.empty()) {
                            size_t at = tab.ed.line(srcLine).find(cellText);
                            if (at != std::wstring::npos) {
                                col = (int)at;
                                if (auto* tl = item->cells[(size_t)r * item->cols + c].get()) {
                                    DWRITE_HIT_TEST_METRICS hit = {};
                                    BOOL tr = FALSE, in = FALSE;
                                    if (SUCCEEDED(tl->HitTestPoint(tx - item->colX[c] - 10.f,
                                                                   localY - item->rowY[r] - 10.f,
                                                                   &tr, &in, &hit))) {
                                        col = std::min((int)tab.ed.line(srcLine).size(),
                                                       (int)at + (int)(hit.textPosition + (tr ? hit.length : 0)));
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
            }
        }
        pos = {srcLine, col};
        return true;
    }
    if (item->tl) {
        DWRITE_HIT_TEST_METRICS hit = {};
        BOOL trailing = FALSE, inside = FALSE;
        if (SUCCEEDED(item->tl->HitTestPoint(x - item->x, localY - item->y, &trailing, &inside, &hit))) {
            pos = hitRunsToSourcePos(tab, block, hit.textPosition + (trailing ? hit.length : 0));
            return true;
        }
    }
    int first = std::clamp(block.firstLine, 0, tab.ed.lineCount() - 1);
    int last = std::clamp(block.lastLine, 0, tab.ed.lineCount() - 1);
    if (x < item->x + item->w * 0.5f) pos = {first, 0};
    else pos = {last, (int)tab.ed.line(last).size()};
    return true;
}

bool previewMouseDown(App& app, float x, float y, bool extend) {
    Tab& tab = app.tab();
    Pos pos;
    if (extend && (tab.ed.hasSelection() || tab.editFirst >= 0)) {
        if (previewHitPoint(app, x, y, pos)) {
            int anchorBlock = blockForLine(tab.doc, tab.ed.anchor.line);
            int targetBlock = blockForLine(tab.doc, pos.line);
            if (tab.editFirst >= 0 && anchorBlock == targetBlock &&
                pos.line >= tab.editFirst && pos.line <= tab.editLast) {
                tab.ed.moveTo(pos, true);
                app.caretOn = true;
                InvalidateRect(app.hwnd, nullptr, FALSE);
                return true;
            }
            exitPreviewInlineEdit(app);
            tab.ed.moveTo(pos, true);
            InvalidateRect(app.hwnd, nullptr, FALSE);
            return true;
        }
    }
    if (previewHitEditor(app, x, y, pos)) {
        tab.ed.moveTo(pos, extend);
        app.caretOn = true;
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return true;
    }

    const float localY = y - app.contentTop() + tab.scrollY;
    const Item* item = itemAt(app, localY);
    if (!item) {
        if (tab.lay.done && (tab.lay.items.empty() ||
            localY > tab.lay.items.back().y + tab.lay.items.back().h) &&
            x >= app.contentLeft() + 16.f && x < app.contentRight() - 16.f) {
            pos.line = tab.ed.lineCount() - 1;
            pos.col = (int)tab.ed.line(pos.line).size();
        } else {
            app.hoverLink.clear();
            finishPreviewEdit(app);
            return false;
        }
    } else {
        if (x < item->x - 24.f || x > item->x + item->w + 12.f) {
            app.hoverLink.clear();
            finishPreviewEdit(app);
            return false;
        }
        const Block& block = tab.doc.blocks[(size_t)item->blockIndex];
        pos.line = block.firstLine;
        DWRITE_HIT_TEST_METRICS hit = {};
        BOOL trailing = FALSE, inside = FALSE;
        if (item->tl && item->kind != BKind::Code &&
            SUCCEEDED(item->tl->HitTestPoint(x - item->x, localY - item->y, &trailing, &inside, &hit))) {
            pos = hitRunsToSourcePos(tab, block, hit.textPosition + (trailing ? hit.length : 0));
            focusPreviewEdit(app, pos, extend, false);
            return true;
        }
        if (item->kind == BKind::Code) {
            pos = hitCodeToSourcePos(tab, block, *item, x, localY);
            focusPreviewEdit(app, pos, extend, false);
            return true;
        }
    }
    focusPreviewEdit(app, pos, extend, false);
    return true;
}

int previewLinkAt(App& app, float x, float y) {
    if (!app.hasTab() || app.tab().mode != Mode::Preview ||
        x < app.contentLeft() || x >= app.contentRight() ||
        y < app.contentTop() || y >= app.cardBottom()) return -1;
    if (app.findOpen) {
        const auto bar = findBarRect(app);
        if (x >= bar.left && x <= bar.right && y >= bar.top && y <= bar.bottom) return -1;
    }
    if (app.showToolbar) {
        const auto pill = floatingToolbarRect(app);
        if (x >= pill.left && x <= pill.right && y >= pill.top && y <= pill.bottom) return -1;
    }
    const auto& tab = app.tab();
    const float localY = y - app.contentTop() + tab.scrollY;
    const Item* item = itemAt(app, localY);
    if (!item || (tab.lay.edit.replacesBlock && tab.lay.edit.block == item->blockIndex)) return -1;
    const Block& block = tab.doc.blocks[(size_t)item->blockIndex];
    if (item->kind == BKind::Table) {
        if (x < item->x || x >= item->x + item->w) return -1;
        const float tx = x + itemHScrollOffset(tab, *item);
        for (int r = 0; r < item->rows; ++r) {
            if (localY < item->rowY[r] || localY >= item->rowY[r] + item->rowH[r]) continue;
            for (int c = 0; c < (int)block.cells[(size_t)r].size(); ++c) {
                if (tx >= item->colX[c] && tx < item->colX[c] + item->colW[c])
                    return linkAt(block.cells[r][c], item->cells[(size_t)r * item->cols + c].get(),
                                  tx - item->colX[c] - 10.f, localY - item->rowY[r] - 10.f);
            }
        }
        return -1;
    }
    return linkAt(block.runs, item->tl.get(), x - item->x, localY - item->y);
}

bool previewEditLinkAt(App& app, float x, float y, std::wstring* out) {
    if (!app.hasTab() || app.tab().mode != Mode::Preview || app.tab().lay.edit.block < 0) return false;
    Pos pos;
    if (!previewHitEditor(app, x, y, pos)) return false;
    return linkInLineAt(app.tab().ed.line(pos.line), pos.col, out);
}

void openLinkTarget(App& app, std::wstring target) {
    auto trim = [](std::wstring& s) {
        size_t a = s.find_first_not_of(L" \t\r\n");
        if (a == std::wstring::npos) { s.clear(); return; }
        size_t b = s.find_last_not_of(L" \t\r\n");
        s = s.substr(a, b - a + 1);
    };
    trim(target);
    if (target.size() >= 2 && target.front() == L'<' && target.back() == L'>')
        target = target.substr(1, target.size() - 2);
    if (target.empty()) return;

    app.hoverLink.clear();
    finishPreviewEdit(app);
    if (_wcsnicmp(target.c_str(), L"https://", 8) == 0 ||
        _wcsnicmp(target.c_str(), L"http://", 7) == 0 ||
        _wcsnicmp(target.c_str(), L"mailto:", 7) == 0) {
        ShellExecuteW(app.hwnd, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (_wcsnicmp(target.c_str(), L"www.", 4) == 0) {
        std::wstring url = L"https://" + target;
        ShellExecuteW(app.hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }

    size_t hash = target.find(L'#');
    std::wstring fragment = hash == std::wstring::npos ? L"" : unescapeUrl(target.substr(hash + 1));
    std::wstring rawPath = target.substr(0, hash);

    if (_wcsnicmp(rawPath.c_str(), L"file://", 7) == 0) {
        wchar_t buf[1024] = L"";
        DWORD len = 1024;
        if (SUCCEEDED(PathCreateFromUrlW(rawPath.c_str(), buf, &len, 0))) rawPath = buf;
        else return;
    } else {
        rawPath = unescapeUrl(rawPath);
    }

    if (!rawPath.empty()) {
        for (wchar_t& ch : rawPath) if (ch == L'/') ch = L'\\';
        std::wstring resolved = rawPath;
        bool isAbs = (rawPath.size() >= 2 && rawPath[1] == L':') ||
                     (rawPath.size() >= 2 && rawPath[0] == L'\\' && rawPath[1] == L'\\');
        if (!isAbs) {
            const std::wstring base = app.hasTab() ? app.tab().path : L"";
            if (base.empty()) return;
            size_t slash = base.find_last_of(L"\\/");
            std::wstring candidate = (slash == std::wstring::npos ? L"" : base.substr(0, slash + 1)) + rawPath;
            wchar_t full[1024] = L"";
            if (GetFullPathNameW(candidate.c_str(), 1024, full, nullptr)) resolved = full;
            else resolved = candidate;
        }
        const wchar_t* ext = PathFindExtensionW(resolved.c_str());
        if (isMarkdownExt(ext)) {
            if (!openPath(app, resolved)) return;
            if (app.tab().mode == Mode::Source) switchMode(app, Mode::Preview);
        } else {
            if (GetFileAttributesW(resolved.c_str()) != INVALID_FILE_ATTRIBUTES)
                ShellExecuteW(app.hwnd, L"open", resolved.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
    }

    if (fragment.empty() || !app.hasTab()) return;
    std::unordered_set<std::wstring> used;
    for (const auto& heading : app.tab().toc) {
        const std::wstring base = headingSlug(heading.text);
        std::wstring slug = base;
        for (int suffix = 1; !used.insert(slug).second; ++suffix)
            slug = base + L"-" + std::to_wstring(suffix);
        if (_wcsicmp(fragment.c_str(), slug.c_str()) == 0 ||
            _wcsicmp(fragment.c_str(), heading.text.c_str()) == 0) {
            scrollToBlock(app, heading.blockIndex);
            return;
        }
    }
}

void openPreviewLink(App& app, int id) {
    if (!app.hasTab() || id < 0 || (size_t)id >= app.tab().doc.links.size()) return;
    openLinkTarget(app, app.tab().doc.links[(size_t)id]);
}

void rememberReadingPosition(App& app, const Tab& tab) {
    if (tab.path.empty()) return;
    int line = 0;
    if (tab.mode == Mode::Source) {
        if (!tab.src.lineY.empty()) {
            float docY = std::max(0.f, tab.srcScrollY - (14.f + app.toolbarInset()));
            auto it = std::upper_bound(tab.src.lineY.begin(), tab.src.lineY.end(), docY);
            line = it == tab.src.lineY.begin() ? 0 : (int)(it - tab.src.lineY.begin()) - 1;
        } else {
            line = tab.ed.caret.line;
        }
    } else {
        line = topLine(tab);
    }
    float offset = 0.f;
    if (tab.mode == Mode::Preview) {
        if (tab.pendingBlock >= 0) offset = tab.pendingOffset;
        else if (const Item* top = topItem(tab)) offset = tab.scrollY - top->y;
    }
    auto& positions = app.readingPositions;
    auto found = std::find_if(positions.begin(), positions.end(),
                              [&](const auto& pos) { return _wcsicmp(pos.path.c_str(), tab.path.c_str()) == 0; });
    if (found != positions.end()) positions.erase(found);
    positions.push_back({tab.path, line, offset});
    if (positions.size() > 100) positions.erase(positions.begin());
}

void restoreReadingPosition(App& app) {
    const Tab& tab = app.tab();
    if (tab.path.empty()) return;
    for (const auto& pos : app.readingPositions) {
        if (_wcsicmp(pos.path.c_str(), tab.path.c_str()) != 0) continue;
        anchorLine(app, std::min(pos.line, tab.ed.lineCount() - 1), pos.offset);
        break;
    }
}

void reloadTabFromDisk(App& app, int index, const std::wstring& text) {
    Tab& tab = app.tabs[(size_t)index];
    const bool active = app.active == index;
    const bool editing = tab.editFirst >= 0;
    const Pos caret = tab.ed.caret;
    const float savedSrcScroll = tab.srcScrollY;
    const Item* top = topItem(tab);
    const int line = topLine(tab);
    const float offset = tab.pendingBlock >= 0 ? tab.pendingOffset : (top ? tab.scrollY - top->y : 0.f);

    tab.ed.setText(text);
    tab.ed.moveTo(caret, false);
    tab.src.invalidate();
    tab.srcScrollY = savedSrcScroll;
    updateCharCount(tab);
    parseText(text, tab.doc);
    buildToc(tab.doc, tab.toc);
    tab.previewStale = false;
    tab.editFirst = tab.editLast = -1;
    tab.revealEditor = false;
    tab.scrollY = 0.f;
    const bool hasScrollAnchor = tab.pendingBlock >= 0 || top;
    tab.pendingBlock = hasScrollAnchor
        ? std::min(blockForLine(tab.doc, line), (int)tab.doc.blocks.size() - 1) : -1;
    tab.pendingOffset = offset;
    if (active) {
        imageRetryFailed();
        layoutReset(app);
        if (editing) setEditRange(tab);
        ensureLayoutForView(app);
        if (app.findOpen) findRefresh(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
    } else {
        tab.lay = {};
        tab.layoutWidth = -1.f;
    }
}
