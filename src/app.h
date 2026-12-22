#pragma once
#include "common.h"
#include "doc.h"
#include "layout.h"
#include "tab.h"
#include "theme.h"
#include "translate.h"
#include "zoom.h"
#include "update.h"
#include <algorithm>

#define WM_APP_INIT (WM_APP + 2)
#define WM_APP_IMAGE (WM_APP + 3)
#define WM_APP_TRANSLATE (WM_APP + 4)

struct App {
    HWND hwnd = nullptr;

    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1HwndRenderTarget> hwndRt;
    ComPtr<ID2D1RenderTarget> rt;

    ComPtr<ID2D1SolidColorBrush> brShell, brBg, brPanel, brSurface, brSurfaceStrong, brBorder,
        brText, brMuted, brFaint, brCodeBg, brCodeText, brQuote,
        brTableHead, brTableLine, brThumb, brSel, brHilite, brHiliteBorder,
        brKw, brStr, brCom, brNum;

    ComPtr<IDWriteTextFormat> fmtBody, fmtCode, fmtTable, fmtTableHead,
        fmtMarkerRight, fmtToc, fmtTocActive, fmtTab, fmtTabActive,
        fmtSource, fmtSourceNum, fmtStatus, fmtStatusMid, fmtStatusRight,
        fmtIcon, fmtIconMono, fmtCaption, fmtHead[6];

    static constexpr int minZoom = 70, maxZoom = 200, zoomStep = 10;
    int zoom = 100;
    int zoomWheel = 0;
    ZoomPopupState zoomPopup;
    UpdateState update;
    float fontScale() const { return zoom / 100.f; }
    float sourceLineHeight() const { return 22.f * fontScale(); }

    Theme th;
    std::vector<Tab> tabs;
    int active = -1;

    Tab& tab() { return tabs[(size_t)active]; }
    const Tab& tab() const { return tabs[(size_t)active]; }
    bool hasTab() const { return active >= 0 && active < (int)tabs.size(); }

    // ---- chrome & card geometry (DIPs) ----
    static constexpr float kCardPad = 10.f;
    static constexpr float kSashGap = 8.f;
    static constexpr float kCardRadius = 12.f;
    static constexpr float kOutlineMinW = 160.f;
    static constexpr float kOutlineMaxW = 480.f;

    float tabStripH = 48.f;
    float statusH = 26.f;
    float outlineW = 240.f;

    bool showOutline = false;
    float outlineScroll = 0.f;

    float cardTop() const { return tabStripH + 2.f; }
    float cardBottom() const { return std::max(cardTop() + 20.f, vh - statusH - 2.f); }
    float contentLeft() const { return kCardPad; }
    float contentRight() const {
        float limit = showOutline ? (vw - kCardPad - outlineW - kSashGap) : (vw - kCardPad);
        return std::max(contentLeft() + 120.f, limit);
    }
    float contentTop() const { return cardTop(); }
    float viewH() const { return std::max(1.f, cardBottom() - cardTop()); }

    D2D1_RECT_F mainCardRect() const { return rect(contentLeft(), cardTop(), contentRight(), cardBottom()); }
    D2D1_RECT_F outlineCardRect() const { return rect(contentRight() + kSashGap, cardTop(), vw - kCardPad, cardBottom()); }
    D2D1_RECT_F outlineSashRect() const { return rect(contentRight() - 2.f, cardTop(), contentRight() + kSashGap + 2.f, cardBottom()); }

    // ---- find bar ----
    bool findOpen = false;
    std::wstring findQuery;
    int findIndex = -1;
    int findCount = 0;
    struct Match { size_t offset; int block; int cell = -1; };
    std::vector<Match> matches;
    struct ReadingPosition { std::wstring path; int line; float offset; };
    std::vector<ReadingPosition> readingPositions;

    // ---- interaction ----
    int hoverBtn = -1;
    int hoverTab = -1;
    int hoverCloseTab = -1;
    bool hoverSash = false;
    std::wstring hoverLink;
    bool dragThumb = false;
    float dragGrab = 0.f;
    bool dragOutline = false;
    float dragOutlineStartX = 0.f;
    float dragOutlineStartW = 0.f;
    int dragHScrollBlock = -1;
    float dragHScrollGrab = 0.f;
    int hoverHScrollBlock = -1;
    int dragTab = -1;
    bool draggingTab = false;
    float dragTabGrabX = 0.f;
    float dragTabStartX = 0.f;
    float dragTabX = 0.f;
    bool selecting = false;
    bool closing = false;
    bool composing = false;
    std::wstring imeComp;
    int imeCompCursor = 0;
    bool caretOn = true;
    wchar_t pendingSurrogate = 0;
    int ncHover = 0;   // 1 minimise, 2 maximise, 3 close
    bool maximized = false;

    float vw = 0.f, vh = 0.f;
    float dpi = 96.f;
    bool themeDark = false;
    int forceTheme = 0;  // 0 = follow system, 1 = dark, 2 = light
    std::wstring pendingFile;
    std::wstring lastFile;
    TranslateState translate;
};

bool initGraphics(App& app);
void releaseTarget(App& app);
void createTarget(App& app);
void initTargetBrushes(App& app);
void applyTheme(App& app);
void paint(App& app);

// ---- document / tabs ----
void newTab(App& app, const std::wstring& path, const std::wstring& text);
bool openPath(App& app, const std::wstring& path);
void closeTab(App& app, int index);
void selectTab(App& app, int index);
void switchMode(App& app, Mode mode);
void toggleMode(App& app);
void setZoom(App& app, int percent);
bool saveTab(App& app);
bool saveTabAs(App& app);
void updateCharCount(Tab& tab);
void rememberReadingPosition(App& app, const Tab& tab);
void syncEditorToPreview(App& app);
void updatePreviewEditor(App& app, bool changed);
void finishPreviewEdit(App& app);
void exitPreviewInlineEdit(App& app);
void startPreviewEdit(App& app, Pos pos, bool extend);
bool previewMouseDown(App& app, float x, float y, bool extend);
bool previewHitEditor(App& app, float x, float y, Pos& pos);
bool previewHitPoint(App& app, float x, float y, Pos& pos);
float itemHScrollOffset(const Tab& tab, const Item& it);
bool previewHitHScrollBar(App& app, float x, float y, int& blockOut, float& thumbXOut,
                          float& thumbWOut, float& trackXOut, float& trackWOut,
                          float& maxScrollOut);
bool previewScrollItemHorizAt(App& app, float x, float y, float dx);
bool previewMoveVertical(App& app, int deltaRows, bool extend);
int previewLinkAt(App& app, float x, float y);
bool previewEditLinkAt(App& app, float x, float y, std::wstring* out = nullptr);
void openPreviewLink(App& app, int id);
void openLinkTarget(App& app, std::wstring target);
bool linkInLineAt(const std::wstring& line, int col, std::wstring* out = nullptr);
bool srcLinkAt(App& app, float x, float y, std::wstring* out = nullptr);
bool previewCaretPoint(App& app, float& x, float& y, float& height);
bool previewSelectionRect(App& app, D2D1_RECT_F& out);
void revealPreviewCaret(App& app, bool scrollVertically = true);
void drawPreviewEditor(App& app);
int blockForLine(const Doc& doc, int line);
void restoreReadingPosition(App& app);
void reloadTabFromDisk(App& app, int index, const std::wstring& text);

// ---- source view (wrapped VS Code-style plain text) ----
void srcDraw(App& app);
void srcSyncLayout(App& app);
void srcHitTestPoint(App& app, float x, float y, Pos* p);
bool srcCaretPoint(App& app, float& x, float& y, float& height);
bool srcSelectionRect(App& app, D2D1_RECT_F& out);
void srcMoveVertical(App& app, int deltaRows, bool extend);
void srcScrollBy(App& app, float dy);
void srcScrollTo(App& app, float y);
void srcScrollToLine(App& app, int line);
int srcTopLine(App& app);
float srcGutterW(const App& app);

// ---- layout / scrolling / outline ----
void scrollTo(App& app, float y);
void ensureLayoutForView(App& app);
void toggleOutline(App& app);
void clampOutlineWidth(App& app);
void scrollToBlock(App& app, int blockIndex, float offset = -6.f, float oldHeight = 0.f);
void resolvePendingScroll(App& app);
void scrollOutline(App& app, float dy);
void reflowAnchor(App& app);
int blockAtScroll(const App& app);
struct ScrollGeom { float trackX, trackW, thumbY, thumbH, trackY, trackH; bool visible; };
ScrollGeom scrollGeom(const App& app);
void scrollToThumb(App& app, float thumbY);
int outlineHit(const App& app, float x, float y);
void outlineEntryRect(const App& app, int index, float* top, float* bottom);

// ---- editor commands ----
void edInsertText(App& app, const std::wstring& s);
void edKey(App& app, WPARAM vk, bool ctrl, bool shift);
void edCopy(App& app, bool cut);
void edPaste(App& app);
void edUndo(App& app);
void edRedo(App& app);
void edMouseDown(App& app, float x, float y, bool extend);
void edMouseDrag(App& app, float x, float y);
void edEnsureCaretVisible(App& app);
void edSelectAll(App& app);

// ---- find ----
void findOpenBar(App& app);
void findClose(App& app);
void findType(App& app, wchar_t ch);
void findBackspace(App& app);
void findNext(App& app, int dir);
void findRefresh(App& app);
void findJump(App& app);

// ---- images ----
void imagePoll(App& app);
void imageReleaseDeviceResources();
void imageRetryFailed();
std::wstring resolveImagePath(const Tab& t, const std::wstring& src);
bool imageInfo(const std::wstring& path, UINT* w, UINT* h, int* state);
void requestImage(App& app, const std::wstring& path);
ID2D1Bitmap* imageBitmap(const std::wstring& path);
void drawImageBlock(App& app, const Item& it, const std::wstring& path);
bool saveClipboardImage(HWND owner, const std::wstring& path);
bool httpFetchBytes(const std::wstring& rawUrl, const wchar_t* acceptHeader, std::vector<BYTE>& out);

// ---- syntax highlighting ----
void highlightCode(const std::wstring& code, const std::wstring& lang, std::vector<Run>& out);

// ---- settings / shell ----
void loadState(App& app);
bool saveState(App& app);
void registerShell(bool install);
