#pragma once

#include <uxtheme.h>

#include "preview_dialog.h"

namespace usage {
namespace detail {

constexpr int Body = 200;
constexpr wchar_t Notice[] =
    L"保存组合\r\n"
    L"点击「保存当前配置为组合」保存当前源仓库、源分支和目标，可从工具栏重新选择保存的组合。"
    L"提交需重新勾选。\r\n\r\n"
    L"Git 基本使用流程\r\n"
    L"1. 配置管理。通过「管理仓库」添加一个或多个本地 Git 仓库，也就是从 Git 克隆到本地的游戏项目文件夹。"
    L"通过「管理组合」保存常用配置。\r\n"
    L"2. 选择源。选择包含待拣选提交的源仓库和分支。\r\n"
    L"3. 添加目标。添加一个或多个要应用提交的仓库和分支。对于国服和美服等差异较大的分支，"
    L"建议分别克隆到独立仓库，再添加对应目标，避免在同一个仓库内向多个分支拣选。\r\n"
    L"4. 选择提交。从源分支勾选要应用的提交。\r\n"
    L"5. 执行操作。点击「执行预览」核对提交和目标，确认后执行。成功的目标会逐个推送；"
    L"遇到冲突时，按弹窗选择保留本次已拣选的提交或撤回它们。\r\n"
    L"远程要拉取的提交较多时，执行可能需要较长时间，请等待拉取完成。\r\n\r\n"
    L"适用场景\r\n"
    L"• 提交内容在目标分支无冲突，例如新增文件或修改独立模块。\r\n"
    L"• 同步小范围、独立的功能提交或 bugfix。\r\n\r\n"
    L"可能需要手动处理\r\n"
    L"• 执行失败时，部分目标分支可能已成功。先检查结果，排除已成功的目标，再重试，避免产生重复提交。\r\n"
    L"• 同一文件存在不同修改时，可能产生冲突，需要手动解决。\r\n"
    L"• 提交依赖其他 commit 时，按依赖顺序选择。\r\n\r\n"
    L"不建议使用本工具\r\n"
    L"• 大规模重构或跨模块改动。\r\n"
    L"• 拣选冲突复杂的历史提交。\r\n"
    L"• 需要修改 commit 内容时，使用 git rebase -i。";

struct UsageDialog {
    HWND owner;
    const theme::Palette& palette;
    UINT dpi;
    bool demo;
    bool highContrast = false;
    HWND heading = nullptr;
    HWND mode = nullptr;
    HWND body = nullptr;
    HWND close = nullptr;
    HFONT textFont = nullptr;
    HFONT headingFont = nullptr;
    HBRUSH panel = nullptr;
    HBRUSH field = nullptr;

    ~UsageDialog() {
        if (textFont) DeleteObject(textFont);
        if (headingFont) DeleteObject(headingFont);
        if (panel) DeleteObject(panel);
        if (field) DeleteObject(field);
    }

    int px(int dip) const { return MulDiv(dip, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); }

    bool createControls(HWND dialog) {
        const auto create = [dialog](const wchar_t* type, const wchar_t* text, DWORD style, int id = 0) {
            return CreateWindowExW(0, type, text, style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                                   dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                   GetModuleHandleW(nullptr), nullptr);
        };
        panel = CreateSolidBrush(palette.pane);
        field = CreateSolidBrush(palette.field);
        heading = create(L"STATIC", L"操作流程与注意事项", SS_NOPREFIX);
        mode = create(L"STATIC", demo ? L"当前为界面演示。示例组合在本次运行中有效。"
                                       : L"执行前请核对源分支、勾选提交和目标。", SS_NOPREFIX);
        body = create(L"EDIT", Notice,
                      WS_TABSTOP | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, Body);
        close = create(L"BUTTON", L"关闭", WS_TABSTOP | BS_DEFPUSHBUTTON, IDCANCEL);
        return heading && mode && body && close;
    }

    void setFonts() {
        const auto font = [this](int size, LONG weight) {
            return CreateFontW(-MulDiv(size, static_cast<int>(dpi), 72), 0, 0, 0, weight,
                               FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        };
        const HFONT regular = font(10, FW_NORMAL);
        const HFONT title = font(14, FW_SEMIBOLD);
        const auto fallback = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        for (const HWND child : {mode, body, close}) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(regular ? regular : fallback), TRUE);
        }
        SendMessageW(heading, WM_SETFONT, reinterpret_cast<WPARAM>(title ? title : fallback), TRUE);
        SendMessageW(body, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(10), px(10)));
        if (textFont) DeleteObject(textFont);
        if (headingFont) DeleteObject(headingFont);
        textFont = regular;
        headingFont = title;
    }

    void layout(HWND dialog, const RECT* suggested = nullptr) const {
        const HMONITOR monitor = suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST)
                                           : MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) return;
        const RECT work = info.rcWork;
        RECT ownerRect{};
        if (suggested) ownerRect = *suggested;
        else if (!GetWindowRect(owner, &ownerRect)) ownerRect = work;

        const auto style = static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE));
        const auto exStyle = static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE));
        RECT frame{};
        AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, dpi);
        const int frameWidth = frame.right - frame.left;
        const int frameHeight = frame.bottom - frame.top;
        const int width = (std::min)(px(630), static_cast<int>(work.right - work.left) - frameWidth);
        const int height = (std::min)(px(496), static_cast<int>(work.bottom - work.top) - frameHeight);
        const LONG outerWidth = width + frameWidth;
        const LONG outerHeight = height + frameHeight;
        const LONG x = std::clamp((ownerRect.left + ownerRect.right - outerWidth) / 2, work.left, work.right - outerWidth);
        const LONG y = std::clamp((ownerRect.top + ownerRect.bottom - outerHeight) / 2, work.top, work.bottom - outerHeight);
        SetWindowPos(dialog, nullptr, x, y, outerWidth, outerHeight, SWP_NOZORDER | SWP_NOACTIVATE);

        const int pad = px(20);
        const int bodyWidth = width - 2 * pad;
        const int bodyTop = px(78);
        const int buttonTop = height - px(50);
        const int viewportHeight = (std::max)(1, buttonTop - bodyTop - px(12));
        MoveWindow(heading, pad, px(14), bodyWidth, px(29), TRUE);
        MoveWindow(mode, pad, px(46), bodyWidth, px(26), TRUE);
        MoveWindow(body, pad, bodyTop, bodyWidth, viewportHeight, TRUE);
        MoveWindow(close, width - pad - px(88), buttonTop, px(88), px(32), TRUE);
    }

    void drawClose(const NMCUSTOMDRAW& draw) const {
        const HDC dc = draw.hdc;
        const int saved = SaveDC(dc);
        if (!saved) return;
        RECT bounds = draw.rc;
        if (panel) FillRect(dc, &bounds, panel);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        const bool pressed = (draw.uItemState & CDIS_SELECTED) != 0;
        SetDCBrushColor(dc, pressed ? palette.pressed : palette.action);
        SetDCPenColor(dc, palette.action);
        RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, px(8), px(8));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, palette.actionText);
        DrawTextW(dc, L"关闭", -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (draw.uItemState & CDIS_FOCUS) {
            InflateRect(&bounds, -px(4), -px(4));
            DrawFocusRect(dc, &bounds);
        }
        RestoreDC(dc, saved);
    }
};

inline INT_PTR CALLBACK procedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<UsageDialog*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(&state));
        HIGHCONTRASTW settings{};
        settings.cbSize = sizeof(settings);
        state.highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0)
                             && (settings.dwFlags & HCF_HIGHCONTRASTON);
        const COLORREF background = state.palette.pane;
        const bool dark = GetRValue(background) + GetGValue(background) + GetBValue(background) < 384;
        theme::applyCaption(dialog, state.palette, dark, state.highContrast);
        if (!state.createControls(dialog)) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        if (dark && !state.highContrast) {
            SetWindowTheme(state.body, L"DarkMode_Explorer", nullptr);
        }
        state.setFonts();
        state.layout(dialog);
        SendMessageW(dialog, DM_SETDEFID, IDCANCEL, 0);
        SetFocus(state.body);
        SendMessageW(state.body, EM_SETSEL, 0, 0);
        return FALSE;
    }

    auto* state = reinterpret_cast<UsageDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    switch (message) {
    case WM_COMMAND:
        if (LOWORD(wParam) != IDCANCEL && LOWORD(wParam) != IDOK) break;
        [[fallthrough]];
    case WM_CLOSE:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case WM_DPICHANGED:
        state->dpi = LOWORD(wParam);
        state->setFonts();
        state->layout(dialog, reinterpret_cast<const RECT*>(lParam));
        return TRUE;
    case WM_CTLCOLORDLG:
        return reinterpret_cast<INT_PTR>(state->panel);
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wParam);
        const auto child = reinterpret_cast<HWND>(lParam);
        const bool body = child == state->body;
        SetTextColor(dc, child == state->mode ? state->palette.muted : state->palette.ink);
        SetBkColor(dc, body ? state->palette.field : state->palette.pane);
        return reinterpret_cast<INT_PTR>(body ? state->field : state->panel);
    }
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<const NMHDR*>(lParam);
        if (state->highContrast || header.hwndFrom != state->close || header.code != NM_CUSTOMDRAW) break;
        const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
        if (draw.dwDrawStage != CDDS_PREPAINT) break;
        state->drawClose(draw);
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
        return TRUE;
    }
    }
    return FALSE;
}

} // namespace detail

inline void show(HWND owner, const theme::Palette& palette, UINT dpi, bool demo = true) {
    const preview::detail::DialogTemplate layout{
        {WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME, WS_EX_DLGMODALFRAME, 0, 0, 0, 300, 220},
        0, 0, L"使用说明"
    };
    detail::UsageDialog state{owner, palette, dpi ? dpi : USER_DEFAULT_SCREEN_DPI, demo};
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, owner, detail::procedure,
                            reinterpret_cast<LPARAM>(&state));
}

} // namespace usage
