#include "app.h"
#include "chrome.h"
#include "diagram.h"
#include "math.h"
#include <algorithm>
#include <cmath>

namespace {

constexpr float kTocHeaderH = 42.f;
constexpr float kTocItemH = 28.f;
constexpr float kTocBottomPad = 10.f;

ComPtr<IDWriteTextFormat> makeFormat(App& app, const wchar_t* family, float size,
                                     DWRITE_FONT_WEIGHT weight, float lineMul,
                                     DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL) {
    ComPtr<IDWriteTextFormat> f;
    if (FAILED(app.dwrite->CreateTextFormat(family, nullptr, weight, style,
                                            DWRITE_FONT_STRETCH_NORMAL, size, L"", f.put())))
        return f;
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size * lineMul, size * lineMul * 0.78f);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    return f;
}

void setSingleLineEllipsis(App& app, IDWriteTextFormat* f,
                           DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (!f) return;
    f->SetTextAlignment(align);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteInlineObject> ellipsis;
    DWRITE_TRIMMING tr = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    if (SUCCEEDED(app.dwrite->CreateEllipsisTrimmingSign(f, ellipsis.put())))
        f->SetTrimming(&tr, ellipsis.get());
}

void setIconFormat(IDWriteTextFormat* f) {
    if (!f) return;
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

void drawFindMatch(App& app, int block, int cell, IDWriteTextLayout* layout, D2D1_POINT_2F p) {
    if (!layout || !app.findOpen || app.findIndex < 0 || app.findIndex >= app.findCount) return;
    const App::Match& match = app.matches[(size_t)app.findIndex];
    if (match.block != block || match.cell != cell) return;
    UINT32 count = 0;
    const UINT32 offset = (UINT32)match.offset, length = (UINT32)app.findQuery.size();
    layout->HitTestTextRange(offset, length, p.x, p.y, nullptr, 0, &count);
    if (!count) return;
    std::vector<DWRITE_HIT_TEST_METRICS> hits(count);
    if (FAILED(layout->HitTestTextRange(offset, length, p.x, p.y, hits.data(), count, &count))) return;
    for (const auto& hit : hits) {
        D2D1_ROUNDED_RECT rr = {rect(hit.left - 1.f, hit.top, hit.left + hit.width + 1.f, hit.top + hit.height),
                                3.f, 3.f};
        app.rt->FillRoundedRectangle(rr, app.brHilite.get());
        app.rt->DrawRoundedRectangle(rr, app.brHiliteBorder.get(), 1.f);
    }
}

bool sourceRangeToRunRange(const Tab& tab, const Block& block, Pos selA, Pos selB,
                           UINT32& outStart, UINT32& outLen) {
    if (block.lastLine < selA.line || block.firstLine > selB.line) return false;
    UINT32 totalVis = 0;
    for (const auto& r : block.runs) totalVis += (UINT32)r.text.size();
    if (totalVis == 0) return false;

    const int lastLine = std::clamp(block.lastLine, 0, tab.ed.lineCount() - 1);
    const Pos blockStart{std::max(0, block.firstLine), 0};
    const Pos blockEnd{lastLine, (int)tab.ed.line(lastLine).size()};
    if (!(blockStart < selA) && !(selB < blockEnd)) {
        outStart = 0;
        outLen = totalVis;
        return true;
    }

    Pos pos{std::max(0, block.firstLine), 0};
    UINT32 visIdx = 0;
    UINT32 firstVis = UINT32_MAX, lastVis = 0;
    for (const auto& run : block.runs) {
        for (wchar_t ch : run.text) {
            bool found = false;
            Pos charPos = pos;
            for (int line = pos.line; line <= lastLine; ++line) {
                size_t at = tab.ed.line(line).find(ch, line == pos.line ? pos.col : 0);
                if (at == std::wstring::npos) continue;
                charPos = {line, (int)at};
                found = true;
                break;
            }
            if (!(charPos < selA) && charPos < selB) {
                if (firstVis == UINT32_MAX) firstVis = visIdx;
                lastVis = visIdx + 1;
            }
            if (found) pos = {charPos.line, charPos.col + 1};
            ++visIdx;
        }
    }
    if (firstVis == UINT32_MAX || lastVis <= firstVis) return false;
    outStart = firstVis;
    outLen = lastVis - firstVis;
    return true;
}

bool sourceRangeToCodeRange(const Tab& tab, const Block& block, Pos selA, Pos selB,
                            UINT32& outStart, UINT32& outLen) {
    if (block.lastLine < selA.line || block.firstLine > selB.line) return false;
    std::wstring code = block.code;
    if (!code.empty() && code.back() == L'\n') code.pop_back();
    if (code.empty()) return false;

    const int firstCodeLine = std::clamp(block.firstLine + (block.fenced ? 1 : 0), 0, tab.ed.lineCount() - 1);
    UINT32 off = 0, firstOff = UINT32_MAX, lastOff = 0;
    int curLine = firstCodeLine, curCol = 0;
    for (size_t i = 0; i < code.size(); ++i) {
        Pos p{curLine, curCol};
        if (!(p < selA) && p < selB) {
            if (firstOff == UINT32_MAX) firstOff = (UINT32)i;
            lastOff = (UINT32)i + 1;
        }
        if (code[i] == L'\n') { ++curLine; curCol = 0; }
        else ++curCol;
    }
    (void)off;
    if (firstOff == UINT32_MAX || lastOff <= firstOff) return false;
    outStart = firstOff;
    outLen = lastOff - firstOff;
    return true;
}

void drawTextLayoutSelection(App& app, IDWriteTextLayout* layout, D2D1_POINT_2F pt,
                             UINT32 offset, UINT32 length) {
    if (!layout || !length) return;
    UINT32 count = 0;
    layout->HitTestTextRange(offset, length, pt.x, pt.y, nullptr, 0, &count);
    if (!count) return;
    std::vector<DWRITE_HIT_TEST_METRICS> hits(count);
    if (FAILED(layout->HitTestTextRange(offset, length, pt.x, pt.y, hits.data(), count, &count))) return;
    for (const auto& h : hits) {
        app.rt->FillRectangle(rect(h.left, h.top, h.left + h.width, h.top + h.height), app.brSel.get());
    }
}

void drawItemSelection(App& app, const Item& it) {
    if (!app.hasTab()) return;
    const Tab& tab = app.tab();
    if (tab.editFirst >= 0 || !tab.ed.hasSelection()) return;
    if (it.blockIndex < 0 || it.blockIndex >= (int)tab.doc.blocks.size()) return;
    const Block& block = tab.doc.blocks[(size_t)it.blockIndex];
    Pos selA, selB;
    tab.ed.selRange(&selA, &selB);
    if (block.lastLine < selA.line || block.firstLine > selB.line) return;

    if (it.kind == BKind::Code) {
        UINT32 st = 0, len = 0;
        if (sourceRangeToCodeRange(tab, block, selA, selB, st, len))
            drawTextLayoutSelection(app, it.tl.get(), {it.x + 14.f, it.y + it.codePadY}, st, len);
        return;
    }
    if (it.kind == BKind::Image || it.kind == BKind::Rule || it.kind == BKind::Math ||
        it.kind == BKind::Diagram) {
        app.rt->FillRoundedRectangle({rect(it.x, it.y, it.x + it.w, it.y + std::max(4.f, it.h)), 4.f, 4.f},
                                     app.brSel.get());
        return;
    }
    if (it.tl) {
        UINT32 st = 0, len = 0;
        if (sourceRangeToRunRange(tab, block, selA, selB, st, len))
            drawTextLayoutSelection(app, it.tl.get(), {it.x, it.y}, st, len);
    }
}

void drawText(App& app, const Item& it) {
    if (!it.tl) return;
    D2D1_POINT_2F pt = {it.x, it.y};
    drawItemSelection(app, it);
    drawFindMatch(app, it.blockIndex, -1, it.tl.get(), pt);
    app.rt->DrawTextLayout(pt, it.tl.get(), app.brText.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

void drawMarker(App& app, const Item& it) {
    if (it.marker.empty() || !it.tl) return;
    if (it.marker == L"[]") {
        float s = 12.f;
        float x = it.x - 21.f;
        float y = it.y + it.baseline - 9.5f;
        D2D1_ROUNDED_RECT box = {rect(x, y, x + s, y + s), 3.f, 3.f};
        bool checked = app.hasTab() && it.blockIndex >= 0 &&
                       (size_t)it.blockIndex < app.tab().doc.blocks.size() &&
                       app.tab().doc.blocks[(size_t)it.blockIndex].checked;
        if (checked) {
            app.rt->FillRoundedRectangle(box, app.brSurface.get());
            app.rt->DrawRoundedRectangle(box, app.brText.get(), 1.1f);
            app.rt->DrawLine({x + 2.8f, y + 6.f}, {x + 5.f, y + 8.5f}, app.brText.get(), 1.5f);
            app.rt->DrawLine({x + 5.f, y + 8.5f}, {x + 9.2f, y + 3.2f}, app.brText.get(), 1.5f);
        } else {
            app.rt->DrawRoundedRectangle(box, app.brFaint.get(), 1.2f);
        }
        return;
    }

    const float markerWidth = std::max(19.f, 9.f * app.fontScale() * (float)it.marker.size());
    D2D1_RECT_F rc = rect(it.x - 7.f - markerWidth, it.y + it.baseline - 20.f * app.fontScale(),
                          it.x - 7.f, it.y + it.baseline + 6.f * app.fontScale());
    app.rt->DrawText(it.marker.c_str(), (UINT32)it.marker.size(), app.fmtMarkerRight.get(),
                     rc, app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

struct RoundedClip {
    ID2D1RenderTarget* rt = nullptr;
    ComPtr<ID2D1Layer> layer;
    bool active = false;

    RoundedClip(App& app, const D2D1_ROUNDED_RECT& rr) : rt(app.rt.get()) {
        ComPtr<ID2D1RoundedRectangleGeometry> geom;
        if (SUCCEEDED(app.d2d->CreateRoundedRectangleGeometry(rr, geom.put())) &&
            SUCCEEDED(rt->CreateLayer(nullptr, layer.put()))) {
            D2D1_LAYER_PARAMETERS params = D2D1::LayerParameters(
                rr.rect, geom.get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::IdentityMatrix(), 1.f, nullptr,
                D2D1_LAYER_OPTIONS_INITIALIZE_FOR_CLEARTYPE);
            rt->PushLayer(&params, layer.get());
            active = true;
        }
    }
    ~RoundedClip() {
        if (active) rt->PopLayer();
    }
};

void drawItemHScrollBar(App& app, const Item& it) {
    if (it.scrollBarH <= 0.f || it.tableW <= it.w + 1.f || !app.hasTab()) return;
    const float trackX = it.x + 8.f;
    const float trackW = std::max(24.f, it.w - 16.f);
    const float trackY = it.y + it.h - 8.f;
    const float trackH = 5.f;
    app.rt->FillRoundedRectangle({rect(trackX, trackY, trackX + trackW, trackY + trackH), 2.5f, 2.5f},
                                 app.brSurface.get());
    const float maxScroll = std::max(1.f, it.tableW - it.w);
    const float thumbW = std::min(trackW, std::max(36.f, trackW * (it.w / it.tableW)));
    const float sx = itemHScrollOffset(app.tab(), it);
    const float thumbX = trackX + (trackW - thumbW) * (sx / maxScroll);
    const bool hot = app.dragHScrollBlock == it.blockIndex || app.hoverHScrollBlock == it.blockIndex;
    app.rt->FillRoundedRectangle({rect(thumbX, trackY, thumbX + thumbW, trackY + trackH), 2.5f, 2.5f},
                                 hot ? app.brMuted.get() : app.brThumb.get());
}

void drawTable(App& app, const Item& it) {
    if (!it.rows || !it.cols) return;
    const float sx = app.hasTab() ? itemHScrollOffset(app.tab(), it) : 0.f;
    float left = it.x;
    float right = it.x + it.w;
    float bottom = it.rowY[it.rows - 1] + it.rowH[it.rows - 1];
    D2D1_ROUNDED_RECT outer = {rect(left, it.y, right, bottom), 10.f, 10.f};

    {
        RoundedClip clip(app, outer);
        app.rt->FillRectangle(outer.rect, app.brBg.get());
        if (it.headerRows > 0) {
            float hb = it.rowY[it.headerRows - 1] + it.rowH[it.headerRows - 1];
            app.rt->FillRectangle(rect(left, it.y, right, hb), app.brTableHead.get());
        }
        for (int r = 0; r < it.rows - 1; ++r) {
            float ty = it.rowY[r] + it.rowH[r];
            app.rt->FillRectangle(rect(left, ty, right, ty + 1.f), app.brTableLine.get());
        }
        for (int r = 0; r < it.rows; ++r) {
            const Block* blk = (app.hasTab() && it.blockIndex >= 0 &&
                                it.blockIndex < (int)app.tab().doc.blocks.size())
                             ? &app.tab().doc.blocks[(size_t)it.blockIndex] : nullptr;
            bool rowSelected = false;
            if (blk && app.tab().editFirst < 0 && app.tab().ed.hasSelection()) {
                Pos selA, selB;
                app.tab().ed.selRange(&selA, &selB);
                int srcLine = r == 0 ? blk->firstLine : std::min(blk->lastLine, blk->firstLine + r + 1);
                rowSelected = (srcLine >= selA.line && srcLine <= selB.line);
            }
            if (rowSelected) {
                app.rt->FillRectangle(rect(left, it.rowY[r], right, it.rowY[r] + it.rowH[r]),
                                      app.brSel.get());
            }
            for (int c = 0; c < it.cols; ++c) {
                float cx = it.colX[c] - sx;
                if (cx + it.colW[c] < left || cx > right) continue;
                auto& tl = it.cells[(size_t)r * (size_t)it.cols + (size_t)c];
                if (!tl) continue;
                D2D1_POINT_2F pt = {cx + 10.f, it.rowY[r] + 10.f};
                drawFindMatch(app, it.blockIndex, r * it.cols + c, tl.get(), pt);
                app.rt->DrawTextLayout(pt, tl.get(), app.brText.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
            }
        }
    }
    app.rt->DrawRoundedRectangle(outer, app.brTableLine.get(), 1.f);
    drawItemHScrollBar(app, it);
}

void drawCode(App& app, const Item& it, bool showText = true) {
    D2D1_ROUNDED_RECT rr = {rect(it.x, it.y, it.x + it.w, it.y + it.h), 10.f, 10.f};
    app.rt->FillRoundedRectangle(rr, app.brCodeBg.get());
    app.rt->DrawRoundedRectangle(rr, app.brBorder.get(), 1.f);
    if (showText && it.tl) {
        drawItemSelection(app, it);
        D2D1_POINT_2F pt = {it.x + 14.f, it.y + it.codePadY};
        drawFindMatch(app, it.blockIndex, -1, it.tl.get(), pt);
        app.rt->DrawTextLayout(pt, it.tl.get(), app.brCodeText.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
    }
}

void drawMathBlock(App& app, const Item& it) {
    if (!it.math) return;
    const float bodyH = std::max(1.f, it.h - it.scrollBarH);
    D2D1_ROUNDED_RECT rr = {rect(it.x, it.y, it.x + it.w, it.y + bodyH), 10.f, 10.f};
    app.rt->FillRoundedRectangle(rr, app.brPanel.get());
    drawItemSelection(app, it);
    {
        RoundedClip clip(app, rr);
        const float mw = it.math->w * it.renderScale;
        const float mh = (it.math->ascent + it.math->descent) * it.renderScale;
        const float sx = app.hasTab() ? itemHScrollOffset(app.tab(), it) : 0.f;
        float drawX = (it.tableW > it.w + 1.f)
                    ? (it.x + 16.f - sx)
                    : (it.x + std::max(16.f, (it.w - mw) * 0.5f));
        float drawY = it.y + std::max(10.f, (bodyH - mh) * 0.5f);
        drawMathBox(app, *it.math, drawX, drawY, it.renderScale);
    }
    app.rt->DrawRoundedRectangle(rr, app.brBorder.get(), 1.f);
    drawItemHScrollBar(app, it);
}

void drawDiagramBlock(App& app, const Item& it) {
    if (!it.diagram || !it.diagram->valid) {
        drawCode(app, it, true);
        return;
    }
    const float bodyH = std::max(1.f, it.h - it.scrollBarH);
    D2D1_ROUNDED_RECT rr = {rect(it.x, it.y, it.x + it.w, it.y + bodyH), 10.f, 10.f};
    app.rt->FillRoundedRectangle(rr, app.brCodeBg.get());
    drawItemSelection(app, it);
    {
        RoundedClip clip(app, rr);
        const float dw = it.diagram->w * it.renderScale;
        const float dh = it.diagram->h * it.renderScale;
        const float sx = app.hasTab() ? itemHScrollOffset(app.tab(), it) : 0.f;
        float drawX = (it.tableW > it.w + 1.f)
                    ? (it.x + 12.f - sx)
                    : (it.x + std::max(12.f, (it.w - dw) * 0.5f));
        float drawY = it.y + std::max(12.f, (bodyH - dh) * 0.5f);
        drawDiagram(app, *it.diagram, drawX, drawY, it.renderScale);
    }
    app.rt->DrawRoundedRectangle(rr, app.brBorder.get(), 1.f);
    drawItemHScrollBar(app, it);
}

void drawItem(App& app, const Item& it) {
    switch (it.kind) {
    case BKind::Rule:
        drawItemSelection(app, it);
        app.rt->FillRectangle(rect(it.x, it.y, it.x + it.w, it.y + 1.f), app.brBorder.get());
        return;
    case BKind::Table:
        drawTable(app, it);
        return;
    case BKind::Code:
        drawCode(app, it);
        return;
    case BKind::Math:
        drawMathBlock(app, it);
        return;
    case BKind::Diagram:
        drawDiagramBlock(app, it);
        return;
    case BKind::Image:
        drawImageBlock(app, it, it.imgPath);
        drawItemSelection(app, it);
        return;
    default:
        if (it.quoteDepth > 0) {
            D2D1_ROUNDED_RECT bar = {rect(it.x - 13.f, it.y + 2.f, it.x - 10.f, it.y + it.h - 2.f), 1.5f, 1.5f};
            app.rt->FillRoundedRectangle(bar, app.brQuote.get());
        }
        drawText(app, it);
        drawMarker(app, it);
        return;
    }
}

int currentOutlineIndex(const App& app) {
    const Tab& tab = app.tab();
    if (tab.toc.empty()) return -1;
    int cur = -1;
    if (tab.mode == Mode::Source) {
        int top = srcTopLine(const_cast<App&>(app));
        for (int i = 0; i < (int)tab.toc.size(); ++i) {
            int bi = tab.toc[(size_t)i].blockIndex;
            if (bi >= 0 && bi < (int)tab.doc.blocks.size() &&
                tab.doc.blocks[(size_t)bi].firstLine <= top + 2)
                cur = i;
            else break;
        }
        return cur;
    }
    const float threshold = tab.scrollY + 64.f;
    for (int i = 0; i < (int)tab.toc.size(); ++i) {
        size_t b = (size_t)tab.toc[i].blockIndex;
        if (b >= tab.lay.blockY.size()) break;
        if (tab.lay.blockY[b] <= threshold) cur = i;
        else break;
    }
    return cur;
}

void clampOutlineScroll(App& app) {
    float listH = std::max(0.f, app.viewH() - kTocHeaderH - kTocBottomPad);
    float total = (float)app.tab().toc.size() * kTocItemH;
    app.outlineScroll = std::clamp(app.outlineScroll, 0.f, std::max(0.f, total - listH));
}

void followOutline(App& app) {
    int cur = currentOutlineIndex(app);
    if (cur < 0) return;
    float listH = std::max(0.f, app.viewH() - kTocHeaderH - kTocBottomPad);
    float top = (float)cur * kTocItemH - app.outlineScroll;
    if (top < 0.f) app.outlineScroll = (float)cur * kTocItemH;
    else if (top + kTocItemH > listH) app.outlineScroll = (float)cur * kTocItemH + kTocItemH - listH;
    clampOutlineScroll(app);
}

void drawOutline(App& app) {
    D2D1_RECT_F card = app.outlineCardRect();
    if (card.right - card.left < 40.f) return;

    D2D1_ROUNDED_RECT rr = {card, App::kCardRadius, App::kCardRadius};

    // Subtle iPadOS-style resize handle on sash hover/drag
    if (app.hoverSash || app.dragOutline) {
        float sx = app.contentRight() + App::kSashGap * 0.5f;
        float sy = (card.top + card.bottom) * 0.5f;
        app.rt->FillRoundedRectangle({rect(sx - 1.5f, sy - 20.f, sx + 1.5f, sy + 20.f), 1.5f, 1.5f},
                                     app.brFaint.get());
    }

    {
        RoundedClip clip(app, rr);
        app.rt->FillRectangle(card, app.brPanel.get());

        app.rt->DrawText(L"大纲", 2, app.fmtTabActive.get(),
                         rect(card.left + 16.f, card.top + 8.f, card.right - 14.f, card.top + kTocHeaderH - 4.f),
                         app.brText.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

        if (app.tab().toc.empty()) {
            app.rt->DrawText(L"没有标题", 4, app.fmtToc.get(),
                             rect(card.left + 16.f, card.top + kTocHeaderH, card.right - 14.f,
                                  card.top + kTocHeaderH + kTocItemH),
                             app.brFaint.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        } else {
            app.rt->PushAxisAlignedClip(rect(card.left, card.top + kTocHeaderH, card.right, card.bottom - 6.f),
                                        D2D1_ANTIALIAS_MODE_ALIASED);
            followOutline(app);
            int cur = currentOutlineIndex(app);
            for (int i = 0; i < (int)app.tab().toc.size(); ++i) {
                float top = 0.f, bottom = 0.f;
                outlineEntryRect(app, i, &top, &bottom);
                if (bottom < card.top + kTocHeaderH) continue;
                if (top > card.bottom) break;
                int level = app.tab().toc[(size_t)i].level;
                float indent = 16.f + (float)(level - 1) * 12.f;
                if (i == cur) {
                    app.rt->FillRoundedRectangle(
                        {rect(card.left + 8.f, top + 1.f, card.right - 8.f, bottom - 1.f), 7.f, 7.f},
                        app.brSurface.get());
                }
                float textLeft = std::min(card.left + indent, card.right - 24.f);
                app.rt->DrawText(app.tab().toc[(size_t)i].text.c_str(),
                                 (UINT32)app.tab().toc[(size_t)i].text.size(),
                                 i == cur ? app.fmtTocActive.get() : app.fmtToc.get(),
                                 rect(textLeft, top, card.right - 12.f, bottom),
                                 i == cur ? app.brText.get() : (level <= 2 ? app.brMuted.get() : app.brFaint.get()),
                                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            app.rt->PopAxisAlignedClip();
        }
    }
    app.rt->DrawRoundedRectangle(rr, app.brBorder.get(), 1.f);
}

}  // namespace

static void initDocumentFonts(App& app) {
    const float scale = app.fontScale();
    app.fmtBody = makeFormat(app, L"Segoe UI", 15.5f * scale, DWRITE_FONT_WEIGHT_NORMAL, 1.65f);
    app.fmtHead[0] = makeFormat(app, L"Segoe UI", 29.f * scale, DWRITE_FONT_WEIGHT_BOLD, 1.30f);
    app.fmtHead[1] = makeFormat(app, L"Segoe UI", 22.f * scale, DWRITE_FONT_WEIGHT_BOLD, 1.35f);
    app.fmtHead[2] = makeFormat(app, L"Segoe UI", 18.f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.40f);
    app.fmtHead[3] = makeFormat(app, L"Segoe UI", 16.f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.45f);
    app.fmtHead[4] = makeFormat(app, L"Segoe UI", 15.5f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.45f);
    app.fmtHead[5] = makeFormat(app, L"Segoe UI", 15.f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.45f);
    app.fmtCode = makeFormat(app, L"Consolas", 13.5f * scale, DWRITE_FONT_WEIGHT_NORMAL, 1.55f);
    app.fmtTable = makeFormat(app, L"Segoe UI", 14.5f * scale, DWRITE_FONT_WEIGHT_NORMAL, 1.45f);
    app.fmtTableHead = makeFormat(app, L"Segoe UI", 14.5f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.45f);

    app.fmtMarkerRight = makeFormat(app, L"Segoe UI", 15.5f * scale, DWRITE_FONT_WEIGHT_NORMAL, 1.65f);
    if (app.fmtMarkerRight) {
        app.fmtMarkerRight->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        app.fmtMarkerRight->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    // Uniform plain-text VS Code-style monospace source format with soft word wrap
    app.fmtSource = makeFormat(app, L"Consolas", 14.f * scale, DWRITE_FONT_WEIGHT_NORMAL, 1.57f);
    if (app.fmtSource) {
        app.fmtSource->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        app.fmtSource->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, app.sourceLineHeight(), 16.5f * scale);
    }
}

bool initGraphics(App& app) {
    ID2D1Factory* df = nullptr;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &df))) return false;
    app.d2d = ComPtr<ID2D1Factory>(df);

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   (IUnknown**)app.dwrite.putUnk())))
        return false;

    initDocumentFonts(app);

    app.fmtToc = makeFormat(app, L"Segoe UI", 13.f, DWRITE_FONT_WEIGHT_NORMAL, 1.4f);
    app.fmtTocActive = makeFormat(app, L"Segoe UI", 13.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.4f);
    setSingleLineEllipsis(app, app.fmtToc.get());
    setSingleLineEllipsis(app, app.fmtTocActive.get());

    app.fmtTab = makeFormat(app, L"Segoe UI", 13.f, DWRITE_FONT_WEIGHT_NORMAL, 1.35f);
    app.fmtTabActive = makeFormat(app, L"Segoe UI", 13.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.35f);
    setSingleLineEllipsis(app, app.fmtTab.get());
    setSingleLineEllipsis(app, app.fmtTabActive.get());

    app.fmtStatus = makeFormat(app, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, 1.3f);
    app.fmtStatusMid = makeFormat(app, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, 1.3f);
    app.fmtStatusRight = makeFormat(app, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, 1.3f);
    setSingleLineEllipsis(app, app.fmtStatus.get(), DWRITE_TEXT_ALIGNMENT_LEADING);
    setSingleLineEllipsis(app, app.fmtStatusMid.get(), DWRITE_TEXT_ALIGNMENT_CENTER);
    setSingleLineEllipsis(app, app.fmtStatusRight.get(), DWRITE_TEXT_ALIGNMENT_TRAILING);

    app.fmtSourceNum = makeFormat(app, L"Consolas", 12.f, DWRITE_FONT_WEIGHT_NORMAL, 1.5f);
    if (app.fmtSourceNum) {
        app.fmtSourceNum->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        app.fmtSourceNum->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        app.fmtSourceNum->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    app.fmtIcon = makeFormat(app, L"Segoe UI", 12.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.2f);
    app.fmtIconMono = makeFormat(app, L"Consolas", 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1.2f);
    setIconFormat(app.fmtIcon.get());
    setIconFormat(app.fmtIconMono.get());

    for (const wchar_t* family : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
        ComPtr<IDWriteTextFormat> f;
        if (SUCCEEDED(app.dwrite->CreateTextFormat(family, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                                   DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                   10.f, L"", f.put()))) {
            setIconFormat(f.get());
            app.fmtCaption = std::move(f);
            break;
        }
    }

    app.th = makeTheme(app.themeDark);
    return app.fmtBody && app.fmtCode && app.fmtSource && app.fmtHead[0];
}

void releaseTarget(App& app) {
    imageReleaseDeviceResources();
    app.rt.reset();
    app.hwndRt.reset();
    ComPtr<ID2D1SolidColorBrush>* brushes[] = {
        &app.brShell, &app.brBg, &app.brPanel, &app.brSurface, &app.brSurfaceStrong, &app.brBorder,
        &app.brText, &app.brMuted, &app.brFaint, &app.brCodeBg, &app.brCodeText, &app.brQuote,
        &app.brTableHead, &app.brTableLine, &app.brThumb, &app.brSel,
        &app.brHilite, &app.brHiliteBorder, &app.brKw, &app.brStr, &app.brCom, &app.brNum,
    };
    for (auto* b : brushes) b->reset();
}

void initTargetBrushes(App& app) {
    if (!app.rt) return;
    app.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    ComPtr<ID2D1SolidColorBrush>* brushes[] = {
        &app.brShell, &app.brBg, &app.brPanel, &app.brSurface, &app.brSurfaceStrong, &app.brBorder,
        &app.brText, &app.brMuted, &app.brFaint, &app.brCodeBg, &app.brCodeText, &app.brQuote,
        &app.brTableHead, &app.brTableLine, &app.brThumb, &app.brSel,
        &app.brHilite, &app.brHiliteBorder, &app.brKw, &app.brStr, &app.brCom, &app.brNum,
    };
    for (auto* b : brushes) app.rt->CreateSolidColorBrush(rgb(0), b->put());
    applyTheme(app);
}

void createTarget(App& app) {
    if (!app.d2d || !app.hwnd) return;
    RECT rc = {};
    GetClientRect(app.hwnd, &rc);
    UINT pw = (UINT)std::max<LONG>(1, rc.right - rc.left);
    UINT ph = (UINT)std::max<LONG>(1, rc.bottom - rc.top);

    D2D1_RENDER_TARGET_PROPERTIES rtp = {};
    rtp.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    rtp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE};
    rtp.dpiX = app.dpi;
    rtp.dpiY = app.dpi;

    D2D1_HWND_RENDER_TARGET_PROPERTIES htp = {app.hwnd, {pw, ph}, D2D1_PRESENT_OPTIONS_NONE};
    if (FAILED(app.d2d->CreateHwndRenderTarget(&rtp, &htp, app.hwndRt.put()))) return;
    app.hwndRt->AddRef();
    app.rt = ComPtr<ID2D1RenderTarget>(app.hwndRt.get());
    initTargetBrushes(app);
}

void applyTheme(App& app) {
    app.th = makeTheme(app.themeDark);
    if (!app.rt) return;
    app.brShell->SetColor(app.th.shell);
    app.brBg->SetColor(app.th.bg);
    app.brPanel->SetColor(app.th.panel);
    app.brSurface->SetColor(app.th.surface);
    app.brSurfaceStrong->SetColor(app.th.surfaceStrong);
    app.brBorder->SetColor(app.th.border);
    app.brText->SetColor(app.th.text);
    app.brMuted->SetColor(app.th.muted);
    app.brFaint->SetColor(app.th.faint);
    app.brCodeBg->SetColor(app.th.codeBg);
    app.brCodeText->SetColor(app.th.codeText);
    app.brQuote->SetColor(app.th.quoteBar);
    app.brTableHead->SetColor(app.th.tableHead);
    app.brTableLine->SetColor(app.th.tableLine);
    app.brThumb->SetColor(app.th.thumb);
    app.brSel->SetColor(app.th.selection);
    app.brHilite->SetColor(app.th.highlight);
    app.brHiliteBorder->SetColor(app.th.highlightBorder);
    app.brKw->SetColor(app.th.kw);
    app.brStr->SetColor(app.th.str);
    app.brCom->SetColor(app.th.com);
    app.brNum->SetColor(app.th.num);
}

ScrollGeom scrollGeom(const App& app) {
    ScrollGeom g = {};
    if (!app.hasTab()) return g;
    const Tab& tab = app.tab();
    const float trackH = std::max(1.f, app.viewH() - 20.f);
    float contentH = app.viewH();
    float curScroll = 0.f;
    if (tab.mode == Mode::Source) {
        contentH = std::max(tab.src.totalH + 14.f, app.viewH());
        curScroll = tab.srcScrollY;
    } else {
        contentH = std::max({tab.lay.contentH, tab.lay.heightFloor, app.viewH()});
        curScroll = tab.scrollY;
    }
    g.visible = contentH > app.viewH() + 1.f;
    g.trackW = 6.f;
    g.trackX = app.contentRight() - g.trackW - 5.f;
    g.trackY = app.contentTop() + 10.f;
    g.trackH = trackH;
    g.thumbH = std::max(30.f, trackH * (app.viewH() / contentH));
    float maxScroll = std::max(1.f, contentH - app.viewH());
    float t = std::clamp(curScroll / maxScroll, 0.f, 1.f);
    g.thumbY = g.trackY + (trackH - g.thumbH) * t;
    return g;
}

void scrollToThumb(App& app, float thumbY) {
    if (!app.hasTab()) return;
    ScrollGeom g = scrollGeom(app);
    float span = g.trackH - g.thumbH;
    if (span <= 0.f) return;
    float t = std::clamp((thumbY - g.trackY) / span, 0.f, 1.f);
    const Tab& tab = app.tab();
    if (tab.mode == Mode::Source) {
        float contentH = std::max(tab.src.totalH + 14.f, app.viewH());
        srcScrollTo(app, t * (contentH - app.viewH()));
    } else {
        float contentH = std::max({tab.lay.contentH, tab.lay.heightFloor, app.viewH()});
        scrollTo(app, t * (contentH - app.viewH()));
    }
}

void scrollTo(App& app, float y) {
    if (!app.hasTab()) return;
    y = std::max(0.f, y);
    if (app.tab().lay.done)
        y = std::min(y, std::max(0.f, app.tab().lay.contentH - app.viewH()));
    app.tab().pendingBlock = -1;
    app.tab().revealEditor = false;
    app.tab().scrollY = y;
    ensureLayoutForView(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void ensureLayoutForView(App& app) {
    if (!app.hasTab() || app.tab().mode != Mode::Preview) return;
    const float key = app.contentRight() - app.contentLeft();
    if (app.tab().layoutWidth != key) {
        reflowAnchor(app);
        return;
    }
    if (!app.tab().lay.done)
        layoutStep(app, app.tab().scrollY + app.viewH() * 1.5f, 8);
    if (app.tab().lay.edit.block < 0) layoutPreviewEditor(app);
    resolvePendingScroll(app);
    if (!app.tab().lay.done) SetTimer(app.hwnd, 1, 10, nullptr);
}

void clampOutlineWidth(App& app) {
    float maxW = std::min(App::kOutlineMaxW, std::max(App::kOutlineMinW, app.vw * 0.45f));
    app.outlineW = std::clamp(app.outlineW, App::kOutlineMinW, maxW);
}

void outlineEntryRect(const App& app, int index, float* top, float* bottom) {
    float y = app.cardTop() + kTocHeaderH + (float)index * kTocItemH - app.outlineScroll;
    *top = y;
    *bottom = y + kTocItemH;
}

int outlineHit(const App& app, float x, float y) {
    if (!app.showOutline || !app.hasTab()) return -1;
    D2D1_RECT_F card = app.outlineCardRect();
    if (x < card.left || x > card.right || y < card.top + kTocHeaderH || y > card.bottom) return -1;
    float rel = y - (card.top + kTocHeaderH) + app.outlineScroll;
    if (rel < 0.f) return -1;
    int i = (int)(rel / kTocItemH);
    return (i >= 0 && i < (int)app.tab().toc.size()) ? i : -1;
}

void scrollOutline(App& app, float dy) {
    if (!app.showOutline || !app.hasTab()) return;
    app.outlineScroll += dy;
    clampOutlineScroll(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void resolvePendingScroll(App& app) {
    Tab& tab = app.tab();
    if (tab.pendingBlock >= 0 && tab.pendingBlock < (int)tab.lay.next) {
        // A wrapped paragraph may span several screens after zooming.
        if (tab.pendingHeight > 0.f) {
            tab.pendingOffset *= tab.lay.items[tab.pendingBlock].h / tab.pendingHeight;
            tab.pendingHeight = 0.f;
        }
        const float y = tab.lay.blockY[(size_t)tab.pendingBlock] + tab.pendingOffset;
        if (tab.lay.done || tab.lay.contentH >= y + app.viewH()) {
            tab.pendingBlock = -1;
            tab.scrollY = std::max(0.f, std::min(y, tab.lay.contentH - app.viewH()));
        }
    }
    if (tab.lay.done)
        tab.scrollY = std::clamp(tab.scrollY, 0.f, std::max(0.f, tab.lay.contentH - app.viewH()));
}

void scrollToBlock(App& app, int blockIndex, float offset, float oldHeight) {
    if (!app.hasTab() || blockIndex < 0 || (size_t)blockIndex >= app.tab().doc.blocks.size()) return;
    if (app.tab().mode == Mode::Source) {
        srcScrollToLine(app, app.tab().doc.blocks[(size_t)blockIndex].firstLine);
        return;
    }
    app.tab().pendingBlock = blockIndex;
    app.tab().pendingOffset = offset;
    app.tab().pendingHeight = oldHeight;
    ensureLayoutForView(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void toggleOutline(App& app) {
    if (!app.hasTab()) return;
    app.showOutline = !app.showOutline;
    clampOutlineWidth(app);
    if (!app.showOutline) app.outlineScroll = 0.f;
    if (app.tab().mode == Mode::Preview) reflowAnchor(app);
    else srcSyncLayout(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void setZoom(App& app, int percent) {
    percent = std::clamp(percent, App::minZoom, App::maxZoom);
    if (percent == app.zoom) return;
    app.zoom = percent;
    if (!app.dwrite) return;

    translateDismissAll(app);
    initDocumentFonts(app);
    for (auto& tab : app.tabs) tab.layoutWidth = -1.f;
    if (app.hasTab() && app.tab().mode == Mode::Source) srcSyncLayout(app);
    else ensureLayoutForView(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void paint(App& app) {
    if (!app.d2d) return;
    if (!app.rt) {
        createTarget(app);
        if (!app.rt) return;
    }

    app.rt->BeginDraw();
    D2D1_MATRIX_3X2_F identity = {1.f, 0.f, 0.f, 1.f, 0.f, 0.f};
    app.rt->SetTransform(identity);
    app.rt->Clear(app.th.shell);

    D2D1_RECT_F card = app.mainCardRect();
    D2D1_ROUNDED_RECT cardRR = {card, App::kCardRadius, App::kCardRadius};

    {
        RoundedClip cardClip(app, cardRR);
        app.rt->FillRectangle(card, app.brBg.get());

        if (app.hasTab()) {
            Tab& t = app.tab();
            if (t.mode == Mode::Source) {
                srcDraw(app);
            } else {
                D2D1_MATRIX_3X2_F tr = {1.f, 0.f, 0.f, 1.f, 0.f, app.contentTop() - t.scrollY};
                app.rt->SetTransform(tr);

                if (t.lay.items.empty() && t.lay.edit.block < 0) {
                    app.rt->SetTransform(identity);
                    const wchar_t* hint = L"点击此处开始编辑";
                    ComPtr<IDWriteTextLayout> tl;
                    if (SUCCEEDED(app.dwrite->CreateTextLayout(hint, (UINT32)wcslen(hint), app.fmtBody.get(),
                                                               card.right - card.left, 100.f, tl.put()))) {
                        DWRITE_TEXT_METRICS m = {};
                        tl->GetMetrics(&m);
                        D2D1_POINT_2F pt = {card.left + std::floor(((card.right - card.left) - m.width) * 0.5f),
                                            card.top + std::floor((app.viewH() - m.height) * 0.5f)};
                        app.rt->DrawTextLayout(pt, tl.get(), app.brFaint.get());
                    }
                } else {
                    auto it = std::lower_bound(t.lay.items.begin(), t.lay.items.end(), t.scrollY - 200.f,
                                               [](const Item& item, float y) { return item.y + item.h < y; });
                    for (; it != t.lay.items.end() && it->y <= t.scrollY + app.viewH() + 200.f; ++it) {
                        if (!t.lay.edit.replacesBlock || it->blockIndex != t.lay.edit.block) {
                            drawItem(app, *it);
                        } else if (it->kind == BKind::Code || it->kind == BKind::Math ||
                                   it->kind == BKind::Diagram) {
                            drawCode(app, *it, false);
                        } else if (it->kind == BKind::Image) {
                            drawImageBlock(app, *it, it->imgPath);
                        } else if (it->quoteDepth > 0 && !t.lay.edit.prefix) {
                            D2D1_ROUNDED_RECT bar = {rect(it->x - 13.f, it->y + 2.f, it->x - 10.f, it->y + it->h - 2.f),
                                                     1.5f, 1.5f};
                            app.rt->FillRoundedRectangle(bar, app.brQuote.get());
                        }
                    }
                    drawPreviewEditor(app);
                    app.rt->SetTransform(identity);
                }
            }

            ScrollGeom g = scrollGeom(app);
            if (g.visible) {
                D2D1_ROUNDED_RECT rr = {rect(g.trackX, g.thumbY, g.trackX + g.trackW, g.thumbY + g.thumbH),
                                        3.f, 3.f};
                app.rt->FillRoundedRectangle(rr, app.brThumb.get());
            }
        }
    }

    app.rt->DrawRoundedRectangle(cardRR, app.brBorder.get(), 1.f);
    if (app.hasTab() && app.showOutline) drawOutline(app);
    drawChrome(app);
    translateDraw(app);
    drawZoomPopup(app);
    drawUpdatePanel(app);

    HRESULT hr = app.rt->EndDraw();
#ifdef MDREADER_BENCH
    static bool measured = false;
    if (!measured && SUCCEEDED(hr) && app.hasTab() && !app.tab().lay.items.empty()) {
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        measured = SetPropW(app.hwnd, L"MdReader.BenchFirstPaintQpc", (HANDLE)(UINT_PTR)qpc.QuadPart) != FALSE;
    }
#endif
    if (SUCCEEDED(hr) && app.hasTab()) updateFirstPaint(app);
    if (hr == D2DERR_RECREATE_TARGET) {
        releaseTarget(app);
        createTarget(app);
        if (app.hasTab()) {
            app.tab().src.invalidate();
            layoutReset(app);
            ensureLayoutForView(app);
        }
    }
}
