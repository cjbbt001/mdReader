#pragma once
#include "app.h"

enum class ChromeAction {
    None = 0,
    Open,
    NewTab,
    TabMenu,
    CloseTab,
    SelectTab,
    ToggleMode,
    ToggleTheme,
    FontSize,
    Outline,
    FindNext,
    FindPrev,
    CloseFind,
    ReloadFile,
    DismissDiskChange,
};

struct ChromeHit {
    ChromeAction action = ChromeAction::None;
    int index = -1;  // tab index for SelectTab / CloseTab
    int button = -1; // hoverable icon button index
};

void drawChrome(App& app);
ChromeHit chromeHitTest(const App& app, float x, float y);
int chromeHoverButtonAt(const App& app, float x, float y);
D2D1_RECT_F tabRectAt(const App& app, int index);
int tabDropTargetAt(const App& app, float dragLeftX, float* clampedLeftOut = nullptr);
D2D1_RECT_F tabOverflowRect(const App& app);
D2D1_RECT_F findBarRect(const App& app);
D2D1_RECT_F findInputRect(const App& app);
D2D1_RECT_F fontButtonRect(const App& app);
void toggleZoomPopup(App& app);
bool dismissZoomPopup(App& app);
void drawZoomPopup(App& app);
bool zoomPopupMouseDown(App& app, float x, float y);
bool zoomPopupMouseMove(App& app, float x, float y);
bool zoomPopupSetCursor(const App& app, float x, float y);
D2D1_RECT_F captionMinRect(const App& app);
D2D1_RECT_F captionMaxRect(const App& app);
D2D1_RECT_F captionCloseRect(const App& app);
bool captionIsEmpty(const App& app, float x, float y);
