#include "app.h"
#include "chrome.h"
#include <algorithm>
#include <cmath>

namespace {

constexpr float kCapBtnW = 42.f;
constexpr float kHeaderBtn = 32.f;
constexpr float kHeaderGap = 6.f;
constexpr float kTabsLeft = 52.f;
constexpr float kTabMinW = 104.f;
constexpr float kTabMaxW = 176.f;
constexpr float kTabGap = 6.f;
constexpr float kTabActionW = 28.f;

constexpr float kFloatBtn = 28.f;
constexpr float kFloatGap = 2.f;
constexpr float kFloatDivW = 11.f;
constexpr float kFloatPadX = 12.f;
constexpr float kFloatH = 36.f;

constexpr ChromeAction kHeaderRightActions[4] = {
    ChromeAction::ToggleMode,
    ChromeAction::ToggleTheme,
    ChromeAction::ToggleToolbar,
    ChromeAction::Outline,
};

constexpr ChromeAction kFloatActions[11] = {
    ChromeAction::H1, ChromeAction::H2, ChromeAction::H3,
    ChromeAction::Bold, ChromeAction::Italic, ChromeAction::Strike,
    ChromeAction::List, ChromeAction::Quote, ChromeAction::Code,
    ChromeAction::Link, ChromeAction::Image,
};

bool inRect(D2D1_RECT_F r, float x, float y) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

D2D1_RECT_F openBtnRect(const App& app) {
    float top = (app.tabStripH - kHeaderBtn) * 0.5f;
    return rect(12.f, top, 12.f + kHeaderBtn, top + kHeaderBtn);
}

float headerToolsLeft(const App& app) {
    float toolsW = 4.f * kHeaderBtn + 3.f * kHeaderGap;
    return app.vw - kCapBtnW * 3.f - 10.f - toolsW;
}

D2D1_RECT_F headerToolRect(const App& app, int i) {
    float left = headerToolsLeft(app) + i * (kHeaderBtn + kHeaderGap);
    float top = (app.tabStripH - kHeaderBtn) * 0.5f;
    return rect(left, top, left + kHeaderBtn, top + kHeaderBtn);
}

struct TabStrip {
    int first = 0, count = 0;
    float width = 0.f;
    D2D1_RECT_F add = {}, overflow = {};
};

TabStrip tabStrip(const App& app) {
    const int total = (int)app.tabs.size();
    const float rightLimit = std::max(kTabsLeft, headerToolsLeft(app) - 10.f);
    const float avail = std::max(0.f, rightLimit - kTabsLeft);
    const float top = (app.tabStripH - kHeaderBtn) * 0.5f;
    auto actBtn = [&](float left) {
        if (left + kTabActionW > rightLimit + 1.f) return D2D1_RECT_F{};
        return rect(left, top + 2.f, left + kTabActionW, top + kHeaderBtn - 2.f);
    };

    if (total == 0) return {0, 0, 0.f, actBtn(kTabsLeft), {}};

    const float forTabsNoOverflow = std::max(0.f, avail - kTabActionW - 4.f);
    const bool overflow = total > 1 && total * (kTabMinW + kTabGap) > forTabsNoOverflow;
    const float forTabs = std::max(0.f, forTabsNoOverflow - (overflow ? kTabActionW + 2.f : 0.f));

    int count = std::min(total, std::max(1, (int)(forTabs / (kTabMinW + kTabGap))));
    float width = forTabs > 12.f ? std::min(kTabMaxW, std::max(44.f, forTabs / count - kTabGap)) : 0.f;
    if (width <= 0.f) count = 0;

    int first = count ? std::clamp(app.active - count + 1, 0, std::max(0, total - count)) : 0;
    float addLeft = kTabsLeft + count * (width + kTabGap);
    D2D1_RECT_F add = actBtn(addLeft);
    D2D1_RECT_F ov = overflow ? actBtn(addLeft + kTabActionW + 2.f) : D2D1_RECT_F{};
    return {first, count, width, add, ov};
}

D2D1_RECT_F tabRect(const App& app, const TabStrip& strip, int index) {
    float top = (app.tabStripH - kHeaderBtn) * 0.5f;
    float x = kTabsLeft + (index - strip.first) * (strip.width + kTabGap);
    return rect(x, top, x + strip.width, top + kHeaderBtn);
}

D2D1_RECT_F tabCloseRect(D2D1_RECT_F tab, bool active) {
    float w = tab.right - tab.left;
    if (w < (active ? 54.f : 72.f)) return {};
    float cy = (tab.top + tab.bottom) * 0.5f;
    return rect(tab.right - 24.f, cy - 8.f, tab.right - 8.f, cy + 8.f);
}

void floatButtonRects(const App& app, D2D1_RECT_F out[11], float divX[2]) {
    D2D1_RECT_F pill = floatingToolbarRect(app);
    float x = pill.left + kFloatPadX;
    float top = pill.top + (kFloatH - kFloatBtn) * 0.5f;
    for (int i = 0; i < 11; ++i) {
        if (i == 3) { divX[0] = x + kFloatDivW * 0.5f; x += kFloatDivW; }
        if (i == 6) { divX[1] = x + kFloatDivW * 0.5f; x += kFloatDivW; }
        out[i] = rect(x, top, x + kFloatBtn, top + kFloatBtn);
        x += kFloatBtn + (i == 2 || i == 5 || i == 10 ? 0.f : kFloatGap);
    }
}

void drawIcon(App& app, ChromeAction a, D2D1_RECT_F r, ID2D1Brush* fg, ID2D1Brush* maskBg) {
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;

    auto line = [&](float x1, float y1, float x2, float y2, float sw = 1.35f) {
        app.rt->DrawLine({x1, y1}, {x2, y2}, fg, sw);
    };
    auto text = [&](const wchar_t* s, IDWriteTextFormat* f) {
        app.rt->DrawText(s, (UINT32)wcslen(s), f, r, fg, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };

    switch (a) {
    case ChromeAction::Open: {
        // Minimal flat folder icon
        app.rt->DrawRoundedRectangle({rect(cx - 7.5f, cy - 4.f, cx + 7.5f, cy + 5.5f), 2.f, 2.f}, fg, 1.3f);
        line(cx - 7.5f, cy - 4.f, cx - 7.5f, cy - 6.f, 1.3f);
        line(cx - 7.5f, cy - 6.f, cx - 2.f, cy - 6.f, 1.3f);
        line(cx - 2.f, cy - 6.f, cx - 0.5f, cy - 4.f, 1.3f);
        break;
    }
    case ChromeAction::ToggleMode: {
        bool source = app.hasTab() && app.tab().mode == Mode::Source;
        if (source) {
            text(L"</>", app.fmtIconMono.get());
        } else {
            app.rt->DrawEllipse({{cx, cy}, 7.5f, 4.6f}, fg, 1.3f);
            app.rt->FillEllipse({{cx, cy}, 2.1f, 2.1f}, fg);
        }
        break;
    }
    case ChromeAction::ToggleTheme: {
        if (app.themeDark) {
            // Monochrome sun (click to switch to Light)
            app.rt->DrawEllipse({{cx, cy}, 3.2f, 3.2f}, fg, 1.3f);
            for (int k = 0; k < 8; ++k) {
                float ang = (float)k * 3.14159265f / 4.f;
                float dx = std::cos(ang), dy = std::sin(ang);
                line(cx + dx * 5.3f, cy + dy * 5.3f, cx + dx * 7.2f, cy + dy * 7.2f, 1.2f);
            }
        } else {
            // Monochrome crescent moon (click to switch to Dark)
            app.rt->FillEllipse({{cx - 0.5f, cy}, 5.8f, 5.8f}, fg);
            app.rt->FillEllipse({{cx + 3.2f, cy - 2.2f}, 5.2f, 5.2f}, maskBg);
        }
        break;
    }
    case ChromeAction::ToggleToolbar:
        text(L"Aa", app.fmtIcon.get());
        break;
    case ChromeAction::Outline:
        // Apple SF-Symbols style right sidebar icon
        app.rt->DrawRoundedRectangle({rect(cx - 7.5f, cy - 5.5f, cx + 7.5f, cy + 5.5f), 2.5f, 2.5f}, fg, 1.3f);
        line(cx + 2.f, cy - 5.5f, cx + 2.f, cy + 5.5f, 1.2f);
        line(cx + 4.2f, cy - 2.5f, cx + 5.6f, cy - 2.5f, 1.1f);
        line(cx + 4.2f, cy, cx + 5.6f, cy, 1.1f);
        line(cx + 4.2f, cy + 2.5f, cx + 5.6f, cy + 2.5f, 1.1f);
        break;
    case ChromeAction::H1: text(L"H1", app.fmtIcon.get()); break;
    case ChromeAction::H2: text(L"H2", app.fmtIcon.get()); break;
    case ChromeAction::H3: text(L"H3", app.fmtIcon.get()); break;
    case ChromeAction::Bold: text(L"B", app.fmtIconBold.get()); break;
    case ChromeAction::Italic: text(L"I", app.fmtIconItalic.get()); break;
    case ChromeAction::Strike:
        text(L"S", app.fmtIcon.get());
        line(cx - 4.2f, cy + 0.5f, cx + 4.2f, cy + 0.5f, 1.3f);
        break;
    case ChromeAction::List:
        for (int i = 0; i < 3; ++i) {
            float y = cy - 4.5f + i * 4.5f;
            app.rt->FillEllipse({{cx - 6.f, y}, 1.3f, 1.3f}, fg);
            line(cx - 2.5f, y, cx + 6.5f, y, 1.3f);
        }
        break;
    case ChromeAction::Quote:
        line(cx - 5.5f, cy - 5.5f, cx - 5.5f, cy + 5.5f, 2.f);
        line(cx - 1.5f, cy - 3.f, cx + 6.f, cy - 3.f, 1.3f);
        line(cx - 1.5f, cy + 2.5f, cx + 3.5f, cy + 2.5f, 1.3f);
        break;
    case ChromeAction::Code:
        text(L"{ }", app.fmtIconMono.get());
        break;
    case ChromeAction::Link:
        app.rt->DrawRoundedRectangle({rect(cx - 6.8f, cy - 4.2f, cx + 1.2f, cy + 1.2f), 2.7f, 2.7f}, fg, 1.25f);
        app.rt->DrawRoundedRectangle({rect(cx - 1.2f, cy - 1.2f, cx + 6.8f, cy + 4.2f), 2.7f, 2.7f}, fg, 1.25f);
        break;
    case ChromeAction::Image:
        app.rt->DrawRoundedRectangle({rect(cx - 7.f, cy - 5.5f, cx + 7.f, cy + 5.5f), 2.2f, 2.2f}, fg, 1.25f);
        app.rt->FillEllipse({{cx - 3.2f, cy - 2.f}, 1.3f, 1.3f}, fg);
        line(cx - 5.8f, cy + 4.f, cx - 1.f, cy - 0.8f, 1.25f);
        line(cx - 1.f, cy - 0.8f, cx + 1.8f, cy + 1.8f, 1.25f);
        line(cx + 1.8f, cy + 1.8f, cx + 5.6f, cy - 1.5f, 1.25f);
        break;
    default:
        break;
    }
}

void drawHeader(App& app) {
    // Leftmost Open button
    {
        D2D1_RECT_F r = openBtnRect(app);
        bool hot = app.hoverBtn == 0;
        app.rt->FillRoundedRectangle({r, 8.f, 8.f}, hot ? app.brSurface.get() : app.brBg.get());
        app.rt->DrawRoundedRectangle({r, 8.f, 8.f}, app.brBorder.get(), 1.f);
        drawIcon(app, ChromeAction::Open, r, app.brText.get(), hot ? app.brSurface.get() : app.brBg.get());
    }

    // Capsule Tabs
    const TabStrip strip = tabStrip(app);
    auto drawTabPill = [&](int i, D2D1_RECT_F r, bool floating) {
        bool sel = i == app.active;
        bool hotTab = i == app.hoverTab;
        if (sel || floating) {
            app.rt->FillRoundedRectangle({r, 9.f, 9.f}, app.brBg.get());
            app.rt->DrawRoundedRectangle({r, 9.f, 9.f}, floating ? app.brFaint.get() : app.brBorder.get(), 1.f);
        } else if (hotTab) {
            app.rt->FillRoundedRectangle({r, 9.f, 9.f}, app.brSurface.get());
        }

        const bool dirty = app.tabs[(size_t)i].dirty;
        D2D1_RECT_F closeRc = tabCloseRect(r, sel);
        const bool showClose = !floating && closeRc.right > closeRc.left && (sel || hotTab || app.hoverCloseTab == i);

        float titleLeft = r.left + 11.f;
        if (dirty) {
            app.rt->FillEllipse({{r.left + 11.f, (r.top + r.bottom) * 0.5f}, 2.3f, 2.3f},
                                sel ? app.brText.get() : app.brMuted.get());
            titleLeft = r.left + 18.f;
        }
        float titleRight = showClose ? closeRc.left - 3.f : r.right - 9.f;
        if (titleRight > titleLeft + 6.f) {
            std::wstring title = app.tabs[(size_t)i].name.empty() ? L"无标题" : app.tabs[(size_t)i].name;
            app.rt->DrawText(title.c_str(), (UINT32)title.size(),
                             sel ? app.fmtTabActive.get() : app.fmtTab.get(),
                             rect(titleLeft, r.top + 1.f, titleRight, r.bottom - 1.f),
                             sel ? app.brText.get() : app.brMuted.get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        if (showClose) {
            bool hotClose = app.hoverCloseTab == i;
            if (hotClose)
                app.rt->FillRoundedRectangle({closeRc, 4.f, 4.f}, app.brSurfaceStrong.get());
            ID2D1Brush* cb = hotClose ? app.brText.get() : app.brMuted.get();
            float cx = (closeRc.left + closeRc.right) * 0.5f;
            float cy = (closeRc.top + closeRc.bottom) * 0.5f;
            app.rt->DrawLine({cx - 3.2f, cy - 3.2f}, {cx + 3.2f, cy + 3.2f}, cb, 1.2f);
            app.rt->DrawLine({cx + 3.2f, cy - 3.2f}, {cx - 3.2f, cy + 3.2f}, cb, 1.2f);
        }
    };
    for (int i = strip.first; i < strip.first + strip.count; ++i) {
        if (app.draggingTab && i == app.dragTab) continue;
        drawTabPill(i, tabRect(app, strip, i), false);
    }
    if (app.draggingTab && app.dragTab >= strip.first && app.dragTab < strip.first + strip.count) {
        float top = (app.tabStripH - kHeaderBtn) * 0.5f;
        drawTabPill(app.dragTab, rect(app.dragTabX, top, app.dragTabX + strip.width, top + kHeaderBtn), true);
    }

    if (strip.add.right > strip.add.left) {
        app.rt->FillRoundedRectangle({strip.add, 8.f, 8.f}, app.brSurface.get());
        float cx = (strip.add.left + strip.add.right) * 0.5f;
        float cy = (strip.add.top + strip.add.bottom) * 0.5f;
        app.rt->DrawLine({cx - 4.f, cy}, {cx + 4.f, cy}, app.brMuted.get(), 1.35f);
        app.rt->DrawLine({cx, cy - 4.f}, {cx, cy + 4.f}, app.brMuted.get(), 1.35f);
    }
    if (strip.overflow.right > strip.overflow.left) {
        app.rt->FillRoundedRectangle({strip.overflow, 8.f, 8.f}, app.brSurface.get());
        float cx = (strip.overflow.left + strip.overflow.right) * 0.5f;
        float cy = (strip.overflow.top + strip.overflow.bottom) * 0.5f;
        app.rt->DrawLine({cx - 3.8f, cy - 1.6f}, {cx, cy + 2.f}, app.brMuted.get(), 1.3f);
        app.rt->DrawLine({cx, cy + 2.f}, {cx + 3.8f, cy - 1.6f}, app.brMuted.get(), 1.3f);
    }

    // 4 Right-side Icon Switches: Mode, Theme, Toolbar, Outline
    for (int i = 0; i < 4; ++i) {
        D2D1_RECT_F r = headerToolRect(app, i);
        ChromeAction a = kHeaderRightActions[i];
        bool active = false;
        if (a == ChromeAction::ToggleMode) active = app.hasTab() && app.tab().mode == Mode::Source;
        else if (a == ChromeAction::ToggleToolbar) active = app.showToolbar;
        else if (a == ChromeAction::Outline) active = app.showOutline;

        bool hot = app.hoverBtn == i + 1;
        ID2D1Brush* fill = active ? app.brSurfaceStrong.get()
                         : (hot ? app.brSurface.get() : app.brBg.get());
        app.rt->FillRoundedRectangle({r, 8.f, 8.f}, fill);
        app.rt->DrawRoundedRectangle({r, 8.f, 8.f}, active ? app.brFaint.get() : app.brBorder.get(), 1.f);
        drawIcon(app, a, r, (active || hot) ? app.brText.get() : app.brMuted.get(), fill);
    }

    // Minimal Monochrome Window Controls
    D2D1_RECT_F cap[3] = {captionMinRect(app), captionMaxRect(app), captionCloseRect(app)};
    const wchar_t* glyph[3] = {L"\uE921", app.maximized ? L"\uE923" : L"\uE922", L"\uE8BB"};
    for (int i = 0; i < 3; ++i) {
        bool hot = app.ncHover == i + 1;
        if (hot) {
            D2D1_RECT_F hr = rect(cap[i].left + 3.f, 8.f, cap[i].right - 3.f, app.tabStripH - 8.f);
            app.rt->FillRoundedRectangle({hr, 8.f, 8.f},
                                         i == 2 ? app.brSurfaceStrong.get() : app.brSurface.get());
        }
        app.rt->DrawText(glyph[i], 1, app.fmtCaption.get(), cap[i],
                         hot ? app.brText.get() : app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void drawFloatingToolbar(App& app) {
    if (!app.showToolbar) return;
    D2D1_RECT_F pill = floatingToolbarRect(app);
    if (pill.right - pill.left < 60.f) return;

    app.rt->FillRoundedRectangle({pill, 18.f, 18.f}, app.brPanel.get());
    app.rt->DrawRoundedRectangle({pill, 18.f, 18.f}, app.brBorder.get(), 1.f);

    app.rt->PushAxisAlignedClip(pill, D2D1_ANTIALIAS_MODE_ALIASED);
    D2D1_RECT_F btns[11];
    float divX[2];
    floatButtonRects(app, btns, divX);

    for (float dx : divX)
        app.rt->FillRectangle(rect(dx, pill.top + 10.f, dx + 1.f, pill.bottom - 10.f), app.brBorder.get());

    bool enabled = app.hasTab();
    for (int i = 0; i < 11; ++i) {
        bool hot = enabled && app.hoverBtn == 5 + i;
        if (hot) app.rt->FillRoundedRectangle({btns[i], 7.f, 7.f}, app.brSurface.get());
        ID2D1Brush* fg = !enabled ? app.brFaint.get() : (hot ? app.brText.get() : app.brMuted.get());
        drawIcon(app, kFloatActions[i], btns[i], fg, app.brPanel.get());
    }
    app.rt->PopAxisAlignedClip();
}

void drawFindPill(App& app) {
    if (!app.findOpen) return;
    D2D1_RECT_F bar = findBarRect(app);
    app.rt->FillRoundedRectangle({bar, 11.f, 11.f}, app.brPanel.get());
    app.rt->DrawRoundedRectangle({bar, 11.f, 11.f}, app.brFaint.get(), 1.f);

    D2D1_RECT_F in = findInputRect(app);
    const std::wstring comp = app.imeComp;
    if (app.findQuery.empty() && comp.empty()) {
        app.rt->DrawText(L"查找…", 3, app.fmtStatus.get(), in, app.brFaint.get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else if (comp.empty()) {
        app.rt->DrawText(app.findQuery.c_str(), (UINT32)app.findQuery.size(), app.fmtStatus.get(),
                         in, app.brText.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else {
        std::wstring combined = app.findQuery + comp;
        ComPtr<IDWriteTextLayout> tl;
        if (SUCCEEDED(app.dwrite->CreateTextLayout(combined.c_str(), (UINT32)combined.size(),
                                                   app.fmtStatus.get(), std::max(20.f, in.right - in.left),
                                                   in.bottom - in.top, tl.put()))) {
            tl->SetUnderline(TRUE, {(UINT32)app.findQuery.size(), (UINT32)comp.size()});
            app.rt->PushAxisAlignedClip(in, D2D1_ANTIALIAS_MODE_ALIASED);
            app.rt->DrawTextLayout({in.left, in.top}, tl.get(), app.brText.get());
            app.rt->PopAxisAlignedClip();
        }
    }

    if (app.caretOn && GetFocus() == app.hwnd) {
        float cx = in.left;
        std::wstring caretPrefix = app.findQuery;
        if (!comp.empty()) {
            int cur = std::clamp(app.imeCompCursor, 0, (int)comp.size());
            caretPrefix += comp.substr(0, (size_t)cur);
        }
        if (!caretPrefix.empty()) {
            ComPtr<IDWriteTextLayout> tl;
            if (SUCCEEDED(app.dwrite->CreateTextLayout(caretPrefix.c_str(), (UINT32)caretPrefix.size(),
                                                       app.fmtStatus.get(), 10000.f, 40.f, tl.put()))) {
                DWRITE_TEXT_METRICS m = {};
                tl->GetMetrics(&m);
                cx += m.widthIncludingTrailingWhitespace;
            }
        }
        cx = std::min(cx, in.right - 2.f);
        app.rt->FillRectangle(rect(cx, bar.top + 9.f, cx + 1.2f, bar.bottom - 9.f), app.brText.get());
    }

    wchar_t count[32] = L"";
    if (!app.findQuery.empty()) {
        if (app.findCount == 0) wcscpy(count, L"0 / 0");
        else swprintf(count, 32, L"%d / %d", app.findIndex + 1, app.findCount);
    }
    app.rt->DrawText(count, (UINT32)wcslen(count), app.fmtStatusRight.get(),
                     rect(in.right + 4.f, bar.top, bar.right - 78.f, bar.bottom),
                     app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

    float bx = bar.right - 74.f;
    const wchar_t* nav[3] = {L"\u2191", L"\u2193", L"\u00d7"};
    for (int i = 0; i < 3; ++i) {
        D2D1_RECT_F br = rect(bx + i * 23.f, bar.top + 4.f, bx + i * 23.f + 22.f, bar.bottom - 4.f);
        app.rt->DrawText(nav[i], 1, app.fmtIcon.get(), br, app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

D2D1_RECT_F diskChangePillRect(const App& app) {
    if (!app.hasTab() || !app.tab().diskChanged || app.tab().diskChangeDismissed || app.vw < 420.f)
        return {};
    float y = app.vh - app.statusH;
    float right = app.vw - 122.f;
    return rect(right - 144.f, y + 3.f, right, app.vh - 3.f);
}

D2D1_RECT_F diskChangeReloadRect(const App& app) {
    D2D1_RECT_F pr = diskChangePillRect(app);
    if (pr.right <= pr.left) return {};
    return rect(pr.left, pr.top, pr.right - 22.f, pr.bottom);
}

D2D1_RECT_F diskChangeDismissRect(const App& app) {
    D2D1_RECT_F pr = diskChangePillRect(app);
    if (pr.right <= pr.left) return {};
    return rect(pr.right - 22.f, pr.top, pr.right, pr.bottom);
}

void drawStatus(App& app) {
    float y = app.vh - app.statusH;
    D2D1_RECT_F row = rect(0.f, y, app.vw, app.vh);
    app.rt->FillRectangle(row, app.brShell.get());

    const D2D1_RECT_F diskPill = diskChangePillRect(app);

    std::wstring left;
    if (app.hasTab()) {
        const Tab& t = app.tab();
        wchar_t buf[128];
        if (t.mode == Mode::Source) {
            swprintf(buf, 128, L"行 %d, 列 %d      %d 字符      源码模式",
                     t.ed.caret.line + 1, t.ed.caret.col + 1, t.charCount);
        } else {
            swprintf(buf, 128, L"%d 块      %d 字      预览模式",
                     (int)t.doc.blocks.size(), t.charCount);
        }
        left = buf;
        if (t.diskChanged && diskPill.right <= diskPill.left) left += L"      外部已更改";
    }

    float leftMax = std::min(app.vw * 0.42f, 340.f);
    app.rt->DrawText(left.c_str(), (UINT32)left.size(), app.fmtStatus.get(),
                     rect(14.f, y, leftMax, app.vh), app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

    float midRight = (diskPill.right > diskPill.left) ? (diskPill.left - 10.f) : (app.vw - 128.f);
    if (!app.hoverLink.empty() && midRight > leftMax + 40.f) {
        app.rt->DrawText(app.hoverLink.c_str(), (UINT32)app.hoverLink.size(), app.fmtStatusMid.get(),
                         rect(leftMax + 12.f, y, midRight, app.vh),
                         app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else if (app.hasTab() && !app.tab().path.empty() && midRight > leftMax + 40.f) {
        app.rt->DrawText(app.tab().path.c_str(), (UINT32)app.tab().path.size(), app.fmtStatusMid.get(),
                         rect(leftMax + 12.f, y, midRight, app.vh),
                         app.brFaint.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    if (diskPill.right > diskPill.left) {
        D2D1_RECT_F reloadRc = diskChangeReloadRect(app);
        D2D1_RECT_F dismissRc = diskChangeDismissRect(app);
        app.rt->FillRoundedRectangle({diskPill, 6.f, 6.f}, app.brSurface.get());
        if (app.hoverBtn == 16)
            app.rt->FillRoundedRectangle({reloadRc, 6.f, 6.f}, app.brSurfaceStrong.get());
        else if (app.hoverBtn == 17)
            app.rt->FillRoundedRectangle({dismissRc, 6.f, 6.f}, app.brSurfaceStrong.get());
        app.rt->DrawRoundedRectangle({diskPill, 6.f, 6.f}, app.brBorder.get(), 1.f);
        app.rt->DrawLine({dismissRc.left, diskPill.top + 4.f}, {dismissRc.left, diskPill.bottom - 4.f},
                         app.brBorder.get(), 1.f);

        ComPtr<ID2D1SolidColorBrush> dotBr;
        if (SUCCEEDED(app.rt->CreateSolidColorBrush(
                app.themeDark ? rgb(0xF5A623) : rgb(0xD97706), dotBr.put()))) {
            float cy = (diskPill.top + diskPill.bottom) * 0.5f;
            app.rt->FillEllipse({{diskPill.left + 10.f, cy}, 3.f, 3.f}, dotBr.get());
        }

        app.rt->DrawText(L"外部已更改 · 重载", 9, app.fmtStatusMid.get(),
                         rect(diskPill.left + 14.f, diskPill.top, reloadRc.right - 2.f, diskPill.bottom),
                         app.brText.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        app.rt->DrawText(L"\u00d7", 1, app.fmtStatusMid.get(), dismissRc,
                         app.hoverBtn == 17 ? app.brText.get() : app.brMuted.get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    translateDrawStatusPill(app);

    const wchar_t* enc = (app.hasTab() && app.tab().utf8Bom) ? L"UTF-8 BOM" : L"UTF-8";
    app.rt->DrawText(enc, (UINT32)wcslen(enc), app.fmtStatusRight.get(),
                     rect(app.vw - 72.f, y, app.vw - 14.f, app.vh),
                     app.brMuted.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

D2D1_RECT_F capButton(const App& app, int index) {
    float right = app.vw - (float)(2 - index) * kCapBtnW;
    return rect(right - kCapBtnW, 0.f, right, app.tabStripH);
}

}  // namespace

D2D1_RECT_F tabRectAt(const App& app, int index) {
    const TabStrip strip = tabStrip(app);
    if (index < strip.first || index >= strip.first + strip.count) return {};
    return tabRect(app, strip, index);
}

int tabDropTargetAt(const App& app, float dragLeftX, float* clampedLeftOut) {
    const TabStrip strip = tabStrip(app);
    if (strip.count <= 0) return -1;
    const float minLeft = kTabsLeft;
    const float maxLeft = kTabsLeft + (strip.count - 1) * (strip.width + kTabGap);
    const float clamped = std::clamp(dragLeftX, minLeft, maxLeft);
    if (clampedLeftOut) *clampedLeftOut = clamped;
    const float step = strip.width + kTabGap;
    int offset = (int)std::round((clamped - kTabsLeft) / std::max(1.f, step));
    offset = std::clamp(offset, 0, strip.count - 1);
    return strip.first + offset;
}

D2D1_RECT_F tabOverflowRect(const App& app) { return tabStrip(app).overflow; }
D2D1_RECT_F captionMinRect(const App& app) { return capButton(app, 0); }
D2D1_RECT_F captionMaxRect(const App& app) { return capButton(app, 1); }
D2D1_RECT_F captionCloseRect(const App& app) { return capButton(app, 2); }

D2D1_RECT_F floatingToolbarRect(const App& app) {
    D2D1_RECT_F card = app.mainCardRect();
    constexpr float fullW = kFloatPadX * 2.f + 11.f * kFloatBtn + 8.f * kFloatGap + 2.f * kFloatDivW;
    float w = std::min(fullW, std::max(80.f, (card.right - card.left) - 24.f));
    float cx = (card.left + card.right) * 0.5f;
    float left = std::floor(cx - w * 0.5f);
    float top = card.top + 10.f;
    return rect(left, top, left + w, top + kFloatH);
}

D2D1_RECT_F findBarRect(const App& app) {
    D2D1_RECT_F card = app.mainCardRect();
    float w = std::min(312.f, std::max(180.f, (card.right - card.left) - 24.f));
    float right = card.right - 14.f;
    float left = right - w;
    float top = card.top + 10.f;
    if (app.showToolbar && left < floatingToolbarRect(app).right + 10.f)
        top = card.top + 54.f;
    return rect(left, top, right, top + 36.f);
}

D2D1_RECT_F findInputRect(const App& app) {
    D2D1_RECT_F bar = findBarRect(app);
    return rect(bar.left + 12.f, bar.top, bar.right - 122.f, bar.bottom);
}

bool captionIsEmpty(const App& app, float x, float y) {
    if (y >= app.tabStripH) return false;
    if (x >= captionMinRect(app).left) return false;
    return chromeHitTest(app, x, y).action == ChromeAction::None;
}

int chromeHoverButtonAt(const App& app, float x, float y) {
    if (inRect(openBtnRect(app), x, y)) return 0;
    for (int i = 0; i < 4; ++i)
        if (inRect(headerToolRect(app, i), x, y)) return 1 + i;
    if (app.showToolbar) {
        D2D1_RECT_F pill = floatingToolbarRect(app);
        if (inRect(pill, x, y)) {
            D2D1_RECT_F btns[11];
            float divX[2];
            floatButtonRects(app, btns, divX);
            for (int i = 0; i < 11; ++i)
                if (inRect(btns[i], x, y)) return 5 + i;
        }
    }
    if (inRect(diskChangeReloadRect(app), x, y)) return 16;
    if (inRect(diskChangeDismissRect(app), x, y)) return 17;
    return -1;
}

ChromeHit chromeHitTest(const App& app, float x, float y) {
    if (y < app.tabStripH) {
        if (inRect(openBtnRect(app), x, y)) return {ChromeAction::Open, -1, 0};
        for (int i = 0; i < 4; ++i)
            if (inRect(headerToolRect(app, i), x, y))
                return {kHeaderRightActions[i], -1, 1 + i};

        const TabStrip strip = tabStrip(app);
        if (inRect(strip.add, x, y)) return {ChromeAction::NewTab};
        if (inRect(strip.overflow, x, y)) return {ChromeAction::TabMenu};
        for (int i = strip.first; i < strip.first + strip.count; ++i) {
            D2D1_RECT_F tab = tabRect(app, strip, i);
            if (inRect(tabCloseRect(tab, i == app.active), x, y)) return {ChromeAction::CloseTab, i};
            if (inRect(tab, x, y)) return {ChromeAction::SelectTab, i};
        }
        return {};
    }

    if (app.findOpen) {
        D2D1_RECT_F bar = findBarRect(app);
        if (inRect(bar, x, y)) {
            float bx = bar.right - 74.f;
            if (x >= bx && x < bx + 23.f) return {ChromeAction::FindPrev};
            if (x >= bx + 23.f && x < bx + 46.f) return {ChromeAction::FindNext};
            if (x >= bx + 46.f) return {ChromeAction::CloseFind};
            return {};
        }
    }

    if (app.showToolbar) {
        D2D1_RECT_F pill = floatingToolbarRect(app);
        if (inRect(pill, x, y)) {
            D2D1_RECT_F btns[11];
            float divX[2];
            floatButtonRects(app, btns, divX);
            for (int i = 0; i < 11; ++i)
                if (inRect(btns[i], x, y)) return {kFloatActions[i], -1, 5 + i};
        }
    }
    if (inRect(diskChangeReloadRect(app), x, y)) return {ChromeAction::ReloadFile, -1, 16};
    if (inRect(diskChangeDismissRect(app), x, y)) return {ChromeAction::DismissDiskChange, -1, 17};
    return {};
}

void drawChrome(App& app) {
    drawHeader(app);
    drawFloatingToolbar(app);
    drawFindPill(app);
    drawStatus(app);
}
