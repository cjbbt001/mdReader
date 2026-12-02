#include "app.h"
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

std::wstring unescapeUrl(std::wstring value) {
    UrlUnescapeW(value.data(), nullptr, nullptr, URL_UNESCAPE_INPLACE | URL_UNESCAPE_AS_UTF8);
    value.resize(wcslen(value.c_str()));
    return value;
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

}  // namespace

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

void finishPreviewEdit(App& app) {
    Tab& tab = app.tab();
    if (tab.editFirst < 0) return;
    clearPreviewLayout(app);
    tab.editFirst = tab.editLast = -1;
    tab.revealEditor = false;
    tab.ed.moveTo(tab.ed.caret, false);
    if (tab.previewStale) refreshDoc(app);
    ensureLayoutForView(app);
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
    const bool prefix = offset < edit.prefixLength && edit.prefix;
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

    // Subtle monochrome focus container matching Apple minimal design
    const float boxLeft = std::max(app.contentLeft() + 10.f, (edit.prefix ? edit.prefixX : edit.x) - 10.f);
    const float boxRight = std::min(app.contentRight() - 12.f, edit.x + edit.w + 10.f);
    D2D1_ROUNDED_RECT focusBox = {rect(boxLeft, edit.y - 4.f, boxRight, edit.y + edit.h + 4.f), 8.f, 8.f};
    app.rt->FillRoundedRectangle(focusBox, app.brQuoteBg.get());
    app.rt->DrawRoundedRectangle(focusBox, app.brBorder.get(), 1.f);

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
        app.rt->FillRectangle(rect(x, y + 1.f, x + 1.5f, y + height - 1.f), app.brText.get());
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

bool previewMouseDown(App& app, float x, float y, bool extend) {
    Tab& tab = app.tab();
    Pos pos;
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
            finishPreviewEdit(app);
            return false;
        }
    } else {
        if (x < item->x - 24.f || x > item->x + item->w + 12.f) {
            finishPreviewEdit(app);
            return false;
        }
        const Block& block = tab.doc.blocks[(size_t)item->blockIndex];
        pos.line = block.firstLine;
        DWRITE_HIT_TEST_METRICS hit = {};
        BOOL trailing = FALSE, inside = FALSE;
        if (item->tl && item->kind != BKind::Code &&
            SUCCEEDED(item->tl->HitTestPoint(x - item->x, localY - item->y, &trailing, &inside, &hit))) {
            size_t offset = hit.textPosition + (trailing ? hit.length : 0);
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
                    if (offset == 0) {
                        focusPreviewEdit(app, pos, extend, false);
                        return true;
                    }
                    --offset;
                    if (found) ++pos.col;
                }
            }
        }
    }
    focusPreviewEdit(app, pos, extend, false);
    return true;
}

int previewLinkAt(App& app, float x, float y) {
    if (!app.hasTab() || app.tab().mode != Mode::Preview || app.findOpen ||
        x < app.contentLeft() || x >= app.contentRight() ||
        y < app.contentTop() || y >= app.cardBottom()) return -1;
    const auto& tab = app.tab();
    const float localY = y - app.contentTop() + tab.scrollY;
    const Item* item = itemAt(app, localY);
    if (!item || (tab.lay.edit.replacesBlock && tab.lay.edit.block == item->blockIndex)) return -1;
    const Block& block = tab.doc.blocks[(size_t)item->blockIndex];
    if (item->kind == BKind::Table) {
        for (int r = 0; r < item->rows; ++r) {
            if (localY < item->rowY[r] || localY >= item->rowY[r] + item->rowH[r]) continue;
            for (int c = 0; c < (int)block.cells[(size_t)r].size(); ++c) {
                if (x >= item->colX[c] && x < item->colX[c] + item->colW[c])
                    return linkAt(block.cells[r][c], item->cells[(size_t)r * item->cols + c].get(),
                                  x - item->colX[c] - 10.f, localY - item->rowY[r] - 10.f);
            }
        }
        return -1;
    }
    return linkAt(block.runs, item->tl.get(), x - item->x, localY - item->y);
}

void openPreviewLink(App& app, int id) {
    std::wstring target = app.tab().doc.links[(size_t)id];
    finishPreviewEdit(app);
    if (_wcsnicmp(target.c_str(), L"https://", 8) == 0 ||
        _wcsnicmp(target.c_str(), L"http://", 7) == 0) {
        ShellExecuteW(app.hwnd, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    size_t hash = target.find(L'#');
    std::wstring fragment = hash == std::wstring::npos ? L"" : unescapeUrl(target.substr(hash + 1));
    std::wstring path = unescapeUrl(target.substr(0, hash));
    if (!path.empty()) {
        if (path.find(L':') != std::wstring::npos || path.front() == L'/' || path.front() == L'\\')
            return;
        const wchar_t* ext = PathFindExtensionW(path.c_str());
        if (_wcsicmp(ext, L".md") && _wcsicmp(ext, L".markdown") &&
            _wcsicmp(ext, L".mdown") && _wcsicmp(ext, L".mkd")) return;
        const std::wstring base = app.tab().path;
        if (base.empty() || !openPath(app, base.substr(0, base.find_last_of(L"\\/") + 1) + path)) return;
        if (app.tab().mode == Mode::Source) switchMode(app, Mode::Preview);
    }
    if (fragment.empty()) return;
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
