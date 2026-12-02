#pragma once
#include "common.h"

struct Theme {
    bool dark = false;
    D2D1_COLOR_F shell, bg, panel, surface, surfaceStrong, border;
    D2D1_COLOR_F text, muted, faint;
    D2D1_COLOR_F codeBg, codeText, quoteBar, quoteBg, tableHead, tableLine, thumb;
    D2D1_COLOR_F selection, highlight, highlightBorder;
    D2D1_COLOR_F kw, str, com, num;
};

inline COLORREF themeBgColorRef(bool dark) {
    return dark ? RGB(0x14, 0x14, 0x15) : RGB(0xF5, 0xF5, 0xF7);
}

inline Theme makeTheme(bool dark) {
    Theme t;
    t.dark = dark;
    if (dark) {
        t.shell = rgb(0x141415);
        t.bg = rgb(0x1C1C1E);
        t.panel = rgb(0x19191B);
        t.surface = rgb(0x2C2C2E);
        t.surfaceStrong = rgb(0x3A3A3C);
        t.border = rgb(0x2E2E30);
        t.text = rgb(0xF5F5F7);
        t.muted = rgb(0x8E8E93);
        t.faint = rgb(0x5E5E63);
        t.codeBg = rgb(0x161618);
        t.codeText = rgb(0xE5E5EA);
        t.quoteBar = rgb(0xAEAEB2);
        t.quoteBg = rgb(0x222224);
        t.tableHead = rgb(0x242426);
        t.tableLine = rgb(0x323236);
        t.thumb = rgb(0x48484A);
        t.selection = rgb(0xFFFFFF, 0.16f);
        t.highlight = rgb(0xFFFFFF, 0.18f);
        t.highlightBorder = rgb(0xE5E5EA, 0.65f);
        t.kw = rgb(0xFFFFFF);
        t.str = rgb(0xD1D1D6);
        t.com = rgb(0x6E6E73);
        t.num = rgb(0xC7C7CC);
    } else {
        t.shell = rgb(0xF5F5F7);
        t.bg = rgb(0xFFFFFF);
        t.panel = rgb(0xFAFAFB);
        t.surface = rgb(0xEFEFF2);
        t.surfaceStrong = rgb(0xE2E2E7);
        t.border = rgb(0xE5E5E7);
        t.text = rgb(0x1D1D1F);
        t.muted = rgb(0x6E6E73);
        t.faint = rgb(0x9C9CA3);
        t.codeBg = rgb(0xF5F5F7);
        t.codeText = rgb(0x1D1D1F);
        t.quoteBar = rgb(0x2C2C2E);
        t.quoteBg = rgb(0xF7F7F8);
        t.tableHead = rgb(0xF5F5F7);
        t.tableLine = rgb(0xE5E5E7);
        t.thumb = rgb(0xD1D1D6);
        t.selection = rgb(0x1D1D1F, 0.13f);
        t.highlight = rgb(0x1D1D1F, 0.12f);
        t.highlightBorder = rgb(0x1D1D1F, 0.55f);
        t.kw = rgb(0x111111);
        t.str = rgb(0x3A3A3C);
        t.com = rgb(0x8E8E93);
        t.num = rgb(0x48484A);
    }
    return t;
}
