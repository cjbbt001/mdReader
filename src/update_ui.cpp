#include "app.h"
#include "chrome.h"
#include "version.h"
#include <cmath>
#include <shellapi.h>

namespace {
using Page = UpdatePage;
struct Panel {
    D2D1_RECT_F card, action, close, releases;
    explicit Panel(const App& app) {
        float x = std::floor((app.vw-364.f)/2), y = std::floor((app.vh-200.f)/2);
        card = rect(x,y,x+364,y+200);
        action = rect(x+242,y+148,x+344,y+180);
        close = rect(x+162,y+148,x+234,y+180);
        releases = rect(x+20,y+148,x+136,y+180);
    }
};
bool contains(D2D1_RECT_F box, float x, float y) {
    return x >= box.left && y >= box.top && x < box.right && y < box.bottom;
}

bool busy(const UpdateState& u) { return u.job != nullptr; }

int hit(const Panel& p, const UpdateState& u, float x, float y) {
    if (u.page == Page::Cancelling) return 0;
    if (!busy(u) && contains(p.action,x,y)) return 1;
    if (contains(busy(u) ? p.action : p.close,x,y)) return 2;
    if (contains(p.releases,x,y)) return 3;
    return 0;
}

void click(App& app, int part) {
    UpdateState& u = app.update;
    if (part == 2) cancelUpdate(app);
    else if (part == 3) {
        ShellExecuteW(app.hwnd,L"open",L"https://github.com/cjbbt001/mdReader/releases",
                      nullptr,nullptr,SW_SHOWNORMAL);
    } else if (part == 1 && !busy(u)) {
        if (u.page == Page::Ready) {
            u.installing = true;
            SendMessageW(app.hwnd,WM_CLOSE,0,0);
            return;
        }
        startUpdateJob(app,u.page == Page::Available);
        u.hover = 0;
        u.focus = 0;
    }
    InvalidateRect(app.hwnd,nullptr,FALSE);
}
} // namespace

void openUpdatePanel(App& app) {
    if (app.closing || app.update.job || app.composing || GetCapture() == app.hwnd) return;
    dismissZoomPopup(app);
    translateDismissAll(app);
    auto& u = app.update;
    if (u.page == Page::Closed) {
        u.page = Page::About;
        u.hover = 0;
        u.focus = 1;
        InvalidateRect(app.hwnd,nullptr,FALSE);
    }
}

bool updateInput(App& app, UINT msg, WPARAM wp, LPARAM lp) {
    auto& u = app.update;
    const Panel p(app);
    switch (msg) {
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        float x = GET_X_LPARAM(lp)*96.f/app.dpi, y = GET_Y_LPARAM(lp)*96.f/app.dpi;
        int part = hit(p,u,x,y);
        if (msg == WM_MOUSEMOVE) {
            if (u.hover != part) { u.hover = part; InvalidateRect(app.hwnd,nullptr,FALSE); }
        } else if (msg == WM_LBUTTONDOWN) {
            if (part) click(app,part);
            else if (!contains(p.card,x,y)) cancelUpdate(app);
        }
        return true;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) != HTCLIENT) return false;
        SetCursor(LoadCursorW(nullptr, (LPCWSTR)(u.hover ? IDC_HAND : IDC_ARROW)));
        return true;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) cancelUpdate(app);
        if (wp == VK_TAB) {
            int step = (GetKeyState(VK_SHIFT) & 0x8000) ? 2 : 1;
            do { u.focus = (u.focus + step + 2)%3 + 1; } while (busy(u) && u.focus == 1);
            InvalidateRect(app.hwnd,nullptr,FALSE);
        }
        if ((wp == VK_RETURN || wp == VK_SPACE) && !(lp & (1LL << 30))) click(app,u.focus);
        return true;
    case WM_CHAR: case WM_IME_STARTCOMPOSITION: case WM_IME_COMPOSITION:
    case WM_IME_ENDCOMPOSITION: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
    case WM_LBUTTONUP:
        return true;
    }
    return false;
}

void drawUpdatePanel(App& app) {
    const auto& u = app.update;
    if (u.page == Page::Closed) return;
    Panel p(app);
    float x = p.card.left, y = p.card.top;
    auto* rt = app.rt.get();
    auto* fg = app.brText.get();
    auto* muted = app.brMuted.get();
    auto* bg = app.brBg.get();
    auto* border = app.brBorder.get();
    auto text = [&](const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F box, ID2D1Brush* brush) {
        rt->DrawText(s.c_str(), (UINT32)s.size(), fmt, box, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    ComPtr<ID2D1SolidColorBrush> shade;
    if (SUCCEEDED(rt->CreateSolidColorBrush(rgb(0,app.themeDark ? 0.36f : 0.12f),shade.put())))
        rt->FillRectangle(rect(0,0,app.vw,app.vh),shade.get());
    rt->FillRoundedRectangle({p.card,14,14},bg);
    rt->DrawRoundedRectangle({p.card,14,14},border,1);
    text(L"MdReader",app.fmtTabActive.get(),rect(x+20,y+12,x+230,y+44),fg);
    text(L"v" MDREADER_VERSION,app.fmtStatusRight.get(),rect(x+200,y+12,x+344,y+44),muted);
    rt->DrawLine({x+20,y+53},{x+344,y+53},border,1);
    std::wstring title, detail, action;
    switch (u.page) {
    case Page::About:
        title = L"轻量 Markdown 阅读与编辑器";
        detail = L"点击检查更新后，才会连接 GitHub 获取版本信息。";
        action = L"检查更新";
        break;
    case Page::Checking:
        title = L"正在检查更新…";
        detail = L"正在获取并验证发布信息。";
        break;
    case Page::Cancelling:
        title = L"正在取消…";
        detail = L"正在结束当前请求，程序和文档不会被替换。";
        break;
    case Page::Available:
        title = L"发现新版本  " + u.version;
        detail = u.notes;
        action = L"下载更新";
        break;
    case Page::Downloading:
        title = L"正在下载  " + u.version;
        detail = u.progress == 100 ? L"正在验证文件…" : std::to_wstring(u.progress)+L"%";
        break;
    case Page::Ready:
        title = L"已验证版本  " + u.version;
        detail = L"更新前会提示保存文档，重启后重新打开已保存的标签页。";
        action = L"重启并更新";
        break;
    case Page::Current:
        title = L"已是最新版本";
        detail = L"当前使用 MdReader " MDREADER_VERSION L"。";
        action = L"重新检查";
        break;
    case Page::Error:
        title = L"更新未完成";
        detail = u.error;
        action = L"重新检查";
        break;
    default: return;
    }
    text(title,app.fmtTabActive.get(),rect(x+20,y+60,x+344,y+88),fg);
    ComPtr<IDWriteTextFormat> body;
    if (SUCCEEDED(app.dwrite->CreateTextFormat(L"Segoe UI",nullptr,DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,12.f,L"",body.put()))) {
        body->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM,17.f,13.f);
        text(detail,body.get(),rect(x+20,y+89,x+344,y+141),muted);
    }
    auto button = [&](int id, D2D1_RECT_F r, const std::wstring& label) {
        const bool hot = u.hover == id;
        rt->FillRoundedRectangle({r,8,8},id == 1 ? (hot ? muted : fg) :
                                 (hot ? app.brSurfaceStrong.get() : app.brSurface.get()));
        if (u.focus == id && id != 1) rt->DrawRoundedRectangle({r,8,8},muted,1);
        text(label,app.fmtIcon.get(),r,id == 1 ? bg : fg);
    };
    if (u.page == Page::Cancelling) return;
    text(L"GitHub 发布页  ↗",app.fmtStatus.get(),p.releases,(u.hover == 3 || u.focus == 3) ? fg : muted);
    if (busy(u)) button(2,p.action,L"取消");
    else {
        button(2,p.close,u.page == Page::Available || u.page == Page::Ready ? L"稍后" : L"关闭");
        button(1,p.action,action);
    }
}
