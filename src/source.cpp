#include "app.h"
#include <algorithm>
#include <cmath>

namespace {

constexpr float kTextPadX = 14.f;
constexpr float kRightPad = 18.f;
constexpr float kBaseTopPad = 14.f;
constexpr float kBottomPad = 48.f;

float srcTextLeft(const App& app) {
    return app.mainCardRect().left + srcGutterW(app) + kTextPadX;
}

float srcWrapWidth(const App& app) {
    D2D1_RECT_F card = app.mainCardRect();
    return std::max(80.f, card.right - kRightPad - srcTextLeft(app));
}

ComPtr<IDWriteTextLayout> makeSourceLineLayout(App& app, const std::wstring& line, float wrapW) {
    ComPtr<IDWriteTextLayout> tl;
    if (line.empty()) return tl;
    app.dwrite->CreateTextLayout(line.data(), (UINT32)line.size(), app.fmtSource.get(),
                                 wrapW, 100000.f, tl.put());
    return tl;
}

bool hasActiveSourceIme(const App& app, int ln) {
    return !app.findOpen && !app.imeComp.empty() && app.hasTab() &&
           app.tab().mode == Mode::Source && ln == app.tab().ed.caret.line;
}

ComPtr<IDWriteTextLayout> makeSourceCompLayout(App& app, int ln, float wrapW) {
    const Editor& ed = app.tab().ed;
    const std::wstring& line = ed.line(ln);
    const int col = std::clamp(ed.caret.col, 0, (int)line.size());
    std::wstring display = line;
    display.insert((size_t)col, app.imeComp);
    ComPtr<IDWriteTextLayout> tl = makeSourceLineLayout(app, display, wrapW);
    if (tl && !app.imeComp.empty()) {
        DWRITE_TEXT_RANGE r = {(UINT32)col, (UINT32)app.imeComp.size()};
        tl->SetUnderline(TRUE, r);
        if (app.brText) tl->SetDrawingEffect(app.brText.get(), r);
    }
    return tl;
}

int lineAtDocY(const SourceLayout& src, float docY) {
    if (src.lineY.empty()) return 0;
    auto it = std::upper_bound(src.lineY.begin(), src.lineY.end(), docY);
    if (it == src.lineY.begin()) return 0;
    return (int)(it - src.lineY.begin()) - 1;
}

IDWriteTextLayout* layoutForLine(App& app, int ln, ComPtr<IDWriteTextLayout>& temp) {
    Tab& tab = app.tab();
    SourceLayout& src = tab.src;
    if (ln < 0 || ln >= tab.ed.lineCount()) return nullptr;
    if (ln >= src.cacheFirst && ln < src.cacheFirst + (int)src.cache.size()) {
        auto& slot = src.cache[(size_t)(ln - src.cacheFirst)];
        if (!slot && !tab.ed.line(ln).empty())
            slot = makeSourceLineLayout(app, tab.ed.line(ln), src.wrapWidth);
        return slot.get();
    }
    temp = makeSourceLineLayout(app, tab.ed.line(ln), src.wrapWidth);
    return temp.get();
}

void clampSrcScroll(App& app) {
    Tab& tab = app.tab();
    float maxY = std::max(0.f, tab.src.totalH + kBaseTopPad - app.viewH());
    tab.srcScrollY = std::clamp(tab.srcScrollY, 0.f, maxY);
}

}  // namespace

float srcGutterW(const App& app) {
    int digits = 2;
    if (app.hasTab()) {
        int n = std::max(10, app.tab().ed.lineCount());
        digits = 0;
        while (n > 0) { n /= 10; ++digits; }
    }
    return 14.f + digits * 8.f + 14.f;
}

void srcSyncLayout(App& app) {
    if (!app.hasTab()) return;
    Tab& tab = app.tab();
    Editor& ed = tab.ed;
    SourceLayout& src = tab.src;
    const float wrapW = srcWrapWidth(app);
    const int n = ed.lineCount();
    const bool zoomChanged = src.lineHeight != app.sourceLineHeight();
    if (!zoomChanged && std::fabs(src.wrapWidth - wrapW) < 0.5f && src.version == ed.version &&
        (int)src.rows.size() == n) {
        clampSrcScroll(app);
        return;
    }

    // Resolve the old viewport before replacing wrapped line heights, also for inactive tabs.
    int anchor = -1;
    float fraction = 0.f;
    if (zoomChanged && src.lineHeight > 0.f && src.version == ed.version && (int)src.rows.size() == n && n > 0) {
        anchor = lineAtDocY(src, tab.srcScrollY);
        fraction = (tab.srcScrollY - src.lineY[anchor]) / (src.rows[anchor] * src.lineHeight);
    }
    src.lineHeight = app.sourceLineHeight();
    src.wrapWidth = wrapW;
    src.version = ed.version;
    src.rows.resize((size_t)n);
    src.lineY.resize((size_t)n);
    src.cache.clear();
    src.cacheFirst = 0;

    const size_t safeChars = (size_t)std::max(0.f, (wrapW - 8.f) / (14.8f * app.fontScale()));
    float y = 0.f;
    for (int i = 0; i < n; ++i) {
        src.lineY[(size_t)i] = y;
        const std::wstring& l = ed.line(i);
        int rows = 1;
        if (l.size() > safeChars) {
            auto tl = makeSourceLineLayout(app, l, wrapW);
            if (tl) {
                DWRITE_TEXT_METRICS m = {};
                if (SUCCEEDED(tl->GetMetrics(&m)) && m.lineCount > 1) rows = (int)m.lineCount;
            }
        }
        src.rows[(size_t)i] = rows;
        y += rows * app.sourceLineHeight();
    }
    src.totalH = y + kBottomPad;
    if (anchor >= 0)
        tab.srcScrollY = src.lineY[anchor] + fraction * src.rows[anchor] * app.sourceLineHeight();
    clampSrcScroll(app);
}

int srcTopLine(App& app) {
    if (!app.hasTab()) return 0;
    srcSyncLayout(app);
    float docY = std::max(0.f, app.tab().srcScrollY - kBaseTopPad);
    return lineAtDocY(app.tab().src, docY);
}

void srcScrollTo(App& app, float y) {
    if (!app.hasTab()) return;
    srcSyncLayout(app);
    app.tab().srcScrollY = y;
    clampSrcScroll(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void srcScrollBy(App& app, float dy) {
    if (!app.hasTab()) return;
    srcScrollTo(app, app.tab().srcScrollY + dy);
}

void srcScrollToLine(App& app, int line) {
    if (!app.hasTab()) return;
    srcSyncLayout(app);
    Tab& tab = app.tab();
    line = std::clamp(line, 0, tab.ed.lineCount() - 1);
    srcScrollTo(app, std::max(0.f, tab.src.lineY[(size_t)line] - app.sourceLineHeight()));
}

bool srcCaretPoint(App& app, float& x, float& y, float& height) {
    if (!app.hasTab()) return false;
    srcSyncLayout(app);
    Tab& tab = app.tab();
    Editor& ed = tab.ed;
    int ln = std::clamp(ed.caret.line, 0, ed.lineCount() - 1);
    float lx = 0.f, ly = 0.f;
    ComPtr<IDWriteTextLayout> temp;
    const bool imeHere = hasActiveSourceIme(app, ln);
    IDWriteTextLayout* tl = nullptr;
    UINT32 pos = (UINT32)ed.caret.col;
    if (imeHere) {
        temp = makeSourceCompLayout(app, ln, tab.src.wrapWidth);
        tl = temp.get();
        pos += (UINT32)std::clamp(app.imeCompCursor, 0, (int)app.imeComp.size());
    } else {
        tl = layoutForLine(app, ln, temp);
    }
    if (tl) {
        DWRITE_HIT_TEST_METRICS hit = {};
        tl->HitTestTextPosition(pos, FALSE, &lx, &ly, &hit);
        ly = std::floor(ly / app.sourceLineHeight()) * app.sourceLineHeight();
    }
    x = srcTextLeft(app) + lx;
    y = app.contentTop() + kBaseTopPad + tab.src.lineY[(size_t)ln] + ly - tab.srcScrollY;
    height = app.sourceLineHeight();
    return true;
}

bool srcSelectionRect(App& app, D2D1_RECT_F& out) {
    if (!app.hasTab() || !app.tab().ed.hasSelection()) return false;
    srcSyncLayout(app);
    Tab& tab = app.tab();
    Editor& ed = tab.ed;
    Pos a, b;
    ed.selRange(&a, &b);
    a.line = std::clamp(a.line, 0, ed.lineCount() - 1);
    b.line = std::clamp(b.line, 0, ed.lineCount() - 1);

    const float originX = srcTextLeft(app);
    const float baseY = app.contentTop() + kBaseTopPad - tab.srcScrollY;
    bool found = false;
    D2D1_RECT_F bounds = {};
    const int lastLine = std::min(b.line, a.line + 6);
    for (int ln = a.line; ln <= lastLine; ++ln) {
        const std::wstring& line = ed.line(ln);
        int c0 = (ln == a.line) ? std::clamp(a.col, 0, (int)line.size()) : 0;
        int c1 = (ln == b.line) ? std::clamp(b.col, 0, (int)line.size()) : (int)line.size();
        if (c1 <= c0) continue;
        ComPtr<IDWriteTextLayout> temp;
        IDWriteTextLayout* tl = layoutForLine(app, ln, temp);
        if (!tl) continue;
        float lineTop = baseY + tab.src.lineY[(size_t)ln];
        UINT32 count = 0;
        tl->HitTestTextRange((UINT32)c0, (UINT32)(c1 - c0), originX, lineTop, nullptr, 0, &count);
        if (!count) continue;
        std::vector<DWRITE_HIT_TEST_METRICS> hits(count);
        if (FAILED(tl->HitTestTextRange((UINT32)c0, (UINT32)(c1 - c0), originX, lineTop,
                                        hits.data(), count, &count)))
            continue;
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
    }
    if (!found) return false;
    out = bounds;
    return true;
}

void edEnsureCaretVisible(App& app) {
    if (!app.hasTab()) return;
    srcSyncLayout(app);
    float cx = 0.f, cy = 0.f, ch = app.sourceLineHeight();
    if (!srcCaretPoint(app, cx, cy, ch)) return;
    float minTop = app.contentTop() + kBaseTopPad;
    float maxBottom = app.cardBottom() - 8.f;
    if (cy < minTop)
        app.tab().srcScrollY -= (minTop - cy);
    else if (cy + ch > maxBottom)
        app.tab().srcScrollY += (cy + ch - maxBottom);
    clampSrcScroll(app);
}

void srcHitTestPoint(App& app, float x, float y, Pos* p) {
    srcSyncLayout(app);
    Tab& tab = app.tab();
    const float docY = std::max(0.f, y - app.contentTop() - kBaseTopPad + tab.srcScrollY);
    int ln = lineAtDocY(tab.src, docY);
    ln = std::clamp(ln, 0, tab.ed.lineCount() - 1);
    int col = 0;
    ComPtr<IDWriteTextLayout> temp;
    if (IDWriteTextLayout* tl = layoutForLine(app, ln, temp)) {
        float relX = std::max(0.f, x - srcTextLeft(app));
        float relY = std::clamp(docY - tab.src.lineY[(size_t)ln], 0.f,
                                tab.src.rows[(size_t)ln] * app.sourceLineHeight() - 0.5f);
        DWRITE_HIT_TEST_METRICS hit = {};
        BOOL trailing = FALSE, inside = FALSE;
        if (SUCCEEDED(tl->HitTestPoint(relX, relY, &trailing, &inside, &hit)))
            col = (int)(hit.textPosition + (trailing ? hit.length : 0));
    }
    p->line = ln;
    p->col = col;
}

bool linkInLineAt(const std::wstring& line, int colIn, std::wstring* out) {
    const size_t n = line.size();
    const size_t col = (size_t)std::clamp(colIn, 0, (int)n);

    // 1. Markdown inline link [label](target)
    size_t i = 0;
    while (i < n) {
        size_t lb = line.find(L'[', i);
        if (lb == std::wstring::npos) break;
        size_t rb = line.find(L"](", lb + 1);
        if (rb == std::wstring::npos) break;
        size_t rp = line.find(L')', rb + 2);
        if (rp == std::wstring::npos) break;
        if (col >= lb && col <= rp && (lb == 0 || line[lb - 1] != L'!')) {
            std::wstring target = line.substr(rb + 2, rp - (rb + 2));
            size_t sp = target.find_first_of(L" \t");
            if (sp != std::wstring::npos) target.resize(sp);
            if (!target.empty()) {
                if (out) *out = std::move(target);
                return true;
            }
        }
        i = rp + 1;
    }

    // 2. Bare URL (http://, https://, www., mailto:) — stop cleanly at CJK/fullwidth punctuation
    auto isUrlChar = [](wchar_t c) {
        if (c <= 0x20 || c >= 0x80) return false;
        switch (c) {
        case L'<': case L'>': case L'"': case L'\'': case L'`':
        case L'[': case L']': case L'{': case L'}': case L'\\': case L'|':
            return false;
        default:
            return true;
        }
    };
    if (col < n && isUrlChar(line[col])) {
        size_t a = col, b = col;
        while (a > 0 && isUrlChar(line[a - 1])) --a;
        while (b < n && isUrlChar(line[b])) ++b;
        while (a < b && line[a] == L'(') ++a;
        while (b > a && (line[b - 1] == L'.' || line[b - 1] == L',' || line[b - 1] == L';' ||
                         line[b - 1] == L':' || line[b - 1] == L'!' || line[b - 1] == L'?' ||
                         line[b - 1] == L')'))
            --b;
        std::wstring tok = line.substr(a, b - a);
        if (_wcsnicmp(tok.c_str(), L"https://", 8) == 0 || _wcsnicmp(tok.c_str(), L"http://", 7) == 0 ||
            _wcsnicmp(tok.c_str(), L"www.", 4) == 0 || _wcsnicmp(tok.c_str(), L"mailto:", 7) == 0) {
            if (out) *out = std::move(tok);
            return true;
        }
    }
    return false;
}

bool srcLinkAt(App& app, float x, float y, std::wstring* out) {
    if (!app.hasTab() || app.tab().mode != Mode::Source || app.findOpen) return false;
    D2D1_RECT_F card = app.mainCardRect();
    if (x < srcTextLeft(app) || x >= card.right || y < card.top || y >= card.bottom) return false;
    Pos pos;
    srcHitTestPoint(app, x, y, &pos);
    return linkInLineAt(app.tab().ed.line(pos.line), pos.col, out);
}

void srcMoveVertical(App& app, int deltaRows, bool extend) {
    if (!app.hasTab() || deltaRows == 0) return;
    srcSyncLayout(app);
    Tab& tab = app.tab();
    Editor& ed = tab.ed;
    float cx = 0.f, cy = 0.f, ch = app.sourceLineHeight();
    srcCaretPoint(app, cx, cy, ch);
    float savedGoalX = ed.goalX >= 0.f ? ed.goalX : (cx - srcTextLeft(app));

    float curDocY = (cy - app.contentTop() - kBaseTopPad) + tab.srcScrollY;
    float maxDocY = std::max(0.f, tab.src.totalH - kBottomPad - app.sourceLineHeight());
    float targetDocY = std::clamp(curDocY + deltaRows * app.sourceLineHeight(), 0.f, maxDocY) + app.sourceLineHeight() * 0.5f;

    int targetLine = lineAtDocY(tab.src, targetDocY);
    int targetCol = 0;
    ComPtr<IDWriteTextLayout> temp;
    if (IDWriteTextLayout* tl = layoutForLine(app, targetLine, temp)) {
        float relY = std::clamp(targetDocY - tab.src.lineY[(size_t)targetLine], 0.f,
                                tab.src.rows[(size_t)targetLine] * app.sourceLineHeight() - 0.5f);
        DWRITE_HIT_TEST_METRICS hit = {};
        BOOL trailing = FALSE, inside = FALSE;
        if (SUCCEEDED(tl->HitTestPoint(savedGoalX, relY, &trailing, &inside, &hit)))
            targetCol = (int)(hit.textPosition + (trailing ? hit.length : 0));
    }
    ed.moveTo({targetLine, targetCol}, extend);
    ed.goalX = savedGoalX;
}

void srcDraw(App& app) {
    if (!app.hasTab()) return;
    srcSyncLayout(app);
    Tab& tab = app.tab();
    Editor& ed = tab.ed;
    SourceLayout& src = tab.src;

    D2D1_RECT_F card = app.mainCardRect();
    const float gutterRight = card.left + srcGutterW(app);
    const float textLeft = srcTextLeft(app);
    const float topOrigin = card.top + kBaseTopPad - tab.srcScrollY;

    // Subtle gutter strip inside the inset card
    app.rt->FillRectangle(rect(card.left, card.top, gutterRight, card.bottom), app.brPanel.get());
    app.rt->FillRectangle(rect(gutterRight, card.top, gutterRight + 1.f, card.bottom), app.brBorder.get());

    const float viewDocTop = std::max(0.f, tab.srcScrollY - kBaseTopPad - app.sourceLineHeight());
    const float viewDocBot = tab.srcScrollY - kBaseTopPad + app.viewH() + app.sourceLineHeight();
    const int first = lineAtDocY(src, viewDocTop);
    int last = first;
    while (last + 1 < ed.lineCount() && src.lineY[(size_t)(last + 1)] <= viewDocBot) ++last;

    // Refresh sliding cache for visible lines
    int count = last - first + 1;
    if (src.cacheFirst != first || (int)src.cache.size() != count) {
        std::vector<ComPtr<IDWriteTextLayout>> next((size_t)count);
        for (int ln = first; ln <= last; ++ln) {
            if (ln >= src.cacheFirst && ln < src.cacheFirst + (int)src.cache.size())
                next[(size_t)(ln - first)] = std::move(src.cache[(size_t)(ln - src.cacheFirst)]);
        }
        src.cacheFirst = first;
        src.cache = std::move(next);
    }

    Pos selA, selB;
    ed.selRange(&selA, &selB);
    const bool hasSel = ed.hasSelection();

    for (int ln = first; ln <= last; ++ln) {
        const float y = topOrigin + src.lineY[(size_t)ln];
        const float h = src.rows[(size_t)ln] * app.sourceLineHeight();

        if (ln == ed.caret.line) {
            app.rt->FillRectangle(rect(gutterRight + 1.f, y, card.right, y + h), app.brSurface.get());
        }

        // VS Code style: line number drawn strictly on the first visual row only
        wchar_t num[16];
        swprintf(num, 16, L"%d", ln + 1);
        app.rt->DrawText(num, (UINT32)wcslen(num), app.fmtSourceNum.get(),
                         rect(card.left + 4.f, y, gutterRight - 10.f, y + app.sourceLineHeight()),
                         ln == ed.caret.line ? app.brText.get() : app.brFaint.get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);

        ComPtr<IDWriteTextLayout> temp;
        const bool imeHere = hasActiveSourceIme(app, ln);
        IDWriteTextLayout* tl = nullptr;
        if (imeHere) {
            temp = makeSourceCompLayout(app, ln, src.wrapWidth);
            tl = temp.get();
            if (tl) {
                DWRITE_TEXT_METRICS m = {};
                if (SUCCEEDED(tl->GetMetrics(&m)) && m.height > h) {
                    app.rt->FillRectangle(rect(gutterRight + 1.f, y, card.right, y + m.height),
                                          app.brSurface.get());
                }
            }
        } else {
            tl = layoutForLine(app, ln, temp);
        }

        if (hasSel && ln >= selA.line && ln <= selB.line) {
            const int len = (int)ed.line(ln).size();
            const int c0 = ln == selA.line ? selA.col : 0;
            const int c1 = ln == selB.line ? selB.col : len;
            if (tl && c1 > c0) {
                UINT32 hc = 0;
                tl->HitTestTextRange((UINT32)c0, (UINT32)(c1 - c0), textLeft, y, nullptr, 0, &hc);
                if (hc) {
                    std::vector<DWRITE_HIT_TEST_METRICS> hits(hc);
                    if (SUCCEEDED(tl->HitTestTextRange((UINT32)c0, (UINT32)(c1 - c0), textLeft, y,
                                                       hits.data(), hc, &hc))) {
                        for (const auto& hm : hits)
                            app.rt->FillRectangle(rect(hm.left, hm.top, hm.left + hm.width,
                                                       hm.top + hm.height), app.brSel.get());
                    }
                }
            }
            if (ln < selB.line) {
                float endX = textLeft;
                float endY = y;
                if (tl && len > 0) {
                    DWRITE_HIT_TEST_METRICS hm = {};
                    float lx = 0.f, ly = 0.f;
                    tl->HitTestTextPosition((UINT32)len, FALSE, &lx, &ly, &hm);
                    endX = textLeft + lx;
                    endY = y + std::floor(ly / app.sourceLineHeight()) * app.sourceLineHeight();
                }
                app.rt->FillRectangle(rect(endX, endY, endX + 7.f, endY + app.sourceLineHeight()), app.brSel.get());
            }
        }

        if (tl) {
            app.rt->DrawTextLayout({textLeft, y}, tl, app.brText.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
    }

    // Crisp monochrome caret
    if (app.caretOn && !app.findOpen && GetFocus() == app.hwnd) {
        float cx = 0.f, cy = 0.f, ch = app.sourceLineHeight();
        if (srcCaretPoint(app, cx, cy, ch) && cy + ch >= card.top && cy <= card.bottom) {
            app.rt->FillRectangle(rect(cx, cy + 3.5f, cx + 1.35f, cy + ch - 3.f), app.brText.get());
        }
    }
}
