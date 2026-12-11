#pragma once

#include "target_display.h"
#include "theme.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace preview {
namespace detail {

constexpr UINT TargetList = 100;
constexpr int TargetRowHeight = 27;
constexpr std::size_t MaxVisibleTargets = 8;
constexpr wchar_t BranchLabel[] = L"分支";
constexpr wchar_t RepositoryLabel[] = L"仓库";

struct alignas(DWORD) DialogTemplate {
    DLGTEMPLATE dialog;
    WORD menu;
    WORD windowClass;
    wchar_t title[5];
};

static_assert(offsetof(DialogTemplate, menu) == sizeof(DLGTEMPLATE));

struct PreviewDialog {
    HWND owner;
    theme::Palette palette;
    UINT dpi;
    std::size_t commits;
    const std::vector<display::Target>& targets;
    bool demo;
    bool highContrast = false;
    HWND summary = nullptr;
    HWND list = nullptr;
    HWND note = nullptr;
    HWND confirm = nullptr;
    HWND cancel = nullptr;
    HFONT textFont = nullptr;
    HFONT summaryFont = nullptr;
    HBRUSH pane = nullptr;
    HBRUSH field = nullptr;
    int branchLabelWidth = 0;
    int branchWidth = 0;
    int repositoryLabelWidth = 0;
    int targetExtent = 0;

    ~PreviewDialog() {
        if (textFont) DeleteObject(textFont);
        if (summaryFont) DeleteObject(summaryFont);
        if (pane) DeleteObject(pane);
        if (field) DeleteObject(field);
    }

    int px(int dip) const { return MulDiv(dip, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); }

    HWND create(HWND dialog, const wchar_t* type, const wchar_t* text, DWORD style, int id = 0) const {
        return CreateWindowExW(0, type, text, style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                               dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                               GetModuleHandleW(nullptr), nullptr);
    }

    bool controls(HWND dialog) {
        pane = CreateSolidBrush(palette.pane);
        field = CreateSolidBrush(palette.field);
        const std::wstring selected = L"已选 " + std::to_wstring(commits) + L" 条提交，"
                                    + std::to_wstring(targets.size()) + L" 个目标";
        summary = create(dialog, L"STATIC", selected.c_str(), SS_NOPREFIX);
        list = create(dialog, L"LISTBOX", L"", WS_TABSTOP | WS_BORDER | WS_VSCROLL | WS_HSCROLL |
                                               LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS |
                                               LBS_OWNERDRAWFIXED, TargetList);
        note = create(dialog, L"STATIC", demo ? L"演示模式 · 使用模拟数据"
                                               : L"成功的目标会逐个推送，失败的目标会显示处理结果。", SS_NOPREFIX);
        cancel = create(dialog, L"BUTTON", L"取消", WS_TABSTOP | BS_DEFPUSHBUTTON, IDCANCEL);
        confirm = create(dialog, L"BUTTON", demo ? L"模拟执行" : L"执行并推送", WS_TABSTOP | BS_PUSHBUTTON, IDOK);
        if (!summary || !list || !note || !confirm || !cancel) {
            return false;
        }
        for (const auto& target : targets) {
            const auto accessible = display::target(target.path, target.branch);
            if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(accessible.c_str())) < 0) {
                return false;
            }
        }
        return true;
    }

    void setFonts() {
        const auto make = [this](int size, LONG weight) {
            return CreateFontW(-MulDiv(size, static_cast<int>(dpi), 72), 0, 0, 0, weight,
                               FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        };
        const HFONT nextText = make(10, FW_NORMAL);
        const HFONT nextSummary = make(12, FW_SEMIBOLD);
        const auto stock = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        const HWND body[]{list, note, confirm, cancel};
        for (const HWND child : body) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(nextText ? nextText : stock), TRUE);
        }
        SendMessageW(summary, WM_SETFONT, reinterpret_cast<WPARAM>(nextSummary ? nextSummary : stock), TRUE);
        if (textFont) DeleteObject(textFont);
        if (summaryFont) DeleteObject(summaryFont);
        textFont = nextText;
        summaryFont = nextSummary;

        SendMessageW(list, LB_SETITEMHEIGHT, 0, px(TargetRowHeight));
        branchLabelWidth = px(34);
        branchWidth = 0;
        repositoryLabelWidth = px(34);
        int repositoryWidth = 0;
        if (const HDC dc = GetDC(list)) {
            const HGDIOBJ original = SelectObject(dc, textFont ? textFont : stock);
            const auto measure = [dc](std::wstring_view text) {
                SIZE size{};
                GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &size);
                return static_cast<int>(size.cx);
            };
            branchLabelWidth = measure(BranchLabel) + px(8);
            repositoryLabelWidth = measure(RepositoryLabel) + px(8);
            for (const auto& target : targets) {
                branchWidth = (std::max)(branchWidth, measure(target.branch));
                repositoryWidth = (std::max)(repositoryWidth, measure(display::path(target.path)));
            }
            SelectObject(dc, original);
            ReleaseDC(list, dc);
        }
        targetExtent = px(10) * 2 + branchLabelWidth + branchWidth + px(20) + repositoryLabelWidth + repositoryWidth;
        SendMessageW(list, LB_SETHORIZONTALEXTENT, targets.empty() ? 0 : targetExtent, 0);
    }

    void layout(HWND dialog, const RECT* suggested = nullptr) const {
        RECT anchor{};
        RECT available{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        const HMONITOR monitor = suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST)
                                           : MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info)) available = info.rcWork;
        if (suggested) anchor = *suggested;
        else if (!GetWindowRect(owner, &anchor)) anchor = available;

        RECT border{};
        const auto style = static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE));
        const auto exStyle = static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE));
        AdjustWindowRectExForDpi(&border, style, FALSE, exStyle, dpi);
        const int borderWidth = border.right - border.left;
        const int borderHeight = border.bottom - border.top;
        const int workWidth = available.right - available.left;
        const int workHeight = available.bottom - available.top;
        const int pad = px(18);
        const int listBorderX = 2 * GetSystemMetricsForDpi(SM_CXBORDER, dpi);
        const int listBorderY = 2 * GetSystemMetricsForDpi(SM_CYBORDER, dpi);
        const int vScrollbar = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
        const int hScrollbar = GetSystemMetricsForDpi(SM_CYHSCROLL, dpi);
        const int preferredWidth = targetExtent + 2 * pad + listBorderX +
                                   (targets.size() > MaxVisibleTargets ? vScrollbar : 0);
        const int width = (std::min)(std::clamp(preferredWidth, px(416), px(654)), workWidth - borderWidth);
        const int bodyWidth = width - 2 * pad;
        const int listTop = px(40);
        const int belowList = px(73);
        const int maximumListHeight = (std::max)(1, workHeight - borderHeight - listTop - belowList);
        const auto rowsHeight = [&](std::size_t rows) {
            const int textWidth = bodyWidth - listBorderX - (targets.size() > rows ? vScrollbar : 0);
            const int scrollHeight = targetExtent > textWidth ? hScrollbar : 0;
            return static_cast<int>(rows) * px(TargetRowHeight) + listBorderY + scrollHeight;
        };
        std::size_t visibleRows = std::clamp(targets.size(), std::size_t{1}, MaxVisibleTargets);
        while (visibleRows > 1 && rowsHeight(visibleRows) > maximumListHeight) --visibleRows;
        const int listHeight = (std::min)(rowsHeight(visibleRows), maximumListHeight);
        const int height = listTop + listHeight + belowList;
        const int outerWidth = width + borderWidth;
        const int outerHeight = height + borderHeight;
        const int x = (std::max)(static_cast<int>(available.left), (std::min)(
            static_cast<int>((anchor.left + anchor.right - outerWidth) / 2), static_cast<int>(available.right) - outerWidth));
        const int y = (std::max)(static_cast<int>(available.top), (std::min)(
            static_cast<int>((anchor.top + anchor.bottom - outerHeight) / 2), static_cast<int>(available.bottom) - outerHeight));
        SetWindowPos(dialog, nullptr, x, y, outerWidth, outerHeight, SWP_NOZORDER | SWP_NOACTIVATE);

        const auto move = [](HWND child, int left, int top, int wide, int tall) {
            MoveWindow(child, left, top, wide, tall, TRUE);
        };
        move(summary, pad, px(12), bodyWidth, px(23));
        move(list, pad, listTop, bodyWidth, listHeight);
        move(note, pad, listTop + listHeight + px(7), bodyWidth, px(21));

        const int buttonTop = height - px(43);
        const int confirmWidth = px(116);
        const int cancelWidth = px(90);
        move(confirm, width - pad - confirmWidth, buttonTop, confirmWidth, px(33));
        move(cancel, width - pad - confirmWidth - px(9) - cancelWidth, buttonTop, cancelWidth, px(33));
    }

    void drawTarget(const DRAWITEMSTRUCT& draw) const {
        const HDC dc = draw.hDC;
        const int saved = SaveDC(dc);
        if (!saved) return;

        const bool selected = (draw.itemState & ODS_SELECTED) != 0;
        RECT row = draw.rcItem;
        SetDCBrushColor(dc, selected ? palette.selected : palette.field);
        FillRect(dc, &row, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (draw.itemID < targets.size()) {
            const auto& entry = targets[draw.itemID];
            const auto nativePath = display::path(entry.path);
            const COLORREF ink = selected && highContrast ? palette.actionText : palette.ink;
            const COLORREF label = selected && highContrast ? palette.actionText : palette.muted;
            const LONG farRight = row.left + targetExtent;
            SetBkMode(dc, TRANSPARENT);
            SelectObject(dc, textFont ? textFont : GetStockObject(DEFAULT_GUI_FONT));
            const auto text = [&](LONG left, LONG right, std::wstring_view value, COLORREF color) {
                RECT position{left, row.top, right, row.bottom};
                SetTextColor(dc, color);
                DrawTextW(dc, value.data(), static_cast<int>(value.size()), &position,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            };
            const LONG branchBegin = row.left + px(10);
            const LONG branchValue = branchBegin + branchLabelWidth;
            const LONG branchEnd = branchValue + branchWidth;
            const LONG repositoryBegin = branchEnd + px(20);
            const LONG repositoryValue = repositoryBegin + repositoryLabelWidth;
            text(branchBegin, branchValue, BranchLabel, label);
            text(branchValue, branchEnd, entry.branch, ink);
            text(repositoryBegin, repositoryValue, RepositoryLabel, label);
            text(repositoryValue, farRight - px(10), nativePath, ink);

            const LONG split = branchEnd + px(10);
            const RECT divider{split, row.top + px(7), split + 1, row.bottom - px(7)};
            SetDCBrushColor(dc, selected && highContrast ? palette.actionText : palette.line);
            FillRect(dc, &divider, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        if (draw.itemState & ODS_FOCUS) {
            InflateRect(&row, -px(2), -px(1));
            DrawFocusRect(dc, &row);
        }
        RestoreDC(dc, saved);
    }

    void drawButton(const NMCUSTOMDRAW& draw) const {
        const bool primary = draw.hdr.hwndFrom == confirm;
        const bool pressed = (draw.uItemState & CDIS_SELECTED) != 0;
        const bool hot = (draw.uItemState & CDIS_HOT) != 0;
        const HDC dc = draw.hdc;
        const int saved = SaveDC(dc);
        RECT box = draw.rc;
        if (pane) FillRect(dc, &box, pane);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, primary ? (pressed ? palette.pressed : palette.action)
                                    : (pressed || hot ? palette.selected : palette.raised));
        SetDCPenColor(dc, primary ? palette.action : (hot ? palette.accent : palette.line));
        RoundRect(dc, box.left, box.top, box.right, box.bottom, px(8), px(8));
        SetTextColor(dc, primary ? palette.actionText : palette.ink);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, primary ? (demo ? L"模拟执行" : L"执行并推送") : L"取消", -1, &box,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (draw.uItemState & CDIS_FOCUS) {
            InflateRect(&box, -px(4), -px(4));
            DrawFocusRect(dc, &box);
        }
        if (saved) RestoreDC(dc, saved);
    }
};

inline INT_PTR CALLBACK procedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<PreviewDialog*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(&state));
        HIGHCONTRASTW settings{};
        settings.cbSize = sizeof(settings);
        state.highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0)
                             && (settings.dwFlags & HCF_HIGHCONTRASTON);
        const COLORREF background = state.palette.pane;
        const bool dark = GetRValue(background) + GetGValue(background) + GetBValue(background) < 384;
        theme::applyCaption(dialog, state.palette, dark, state.highContrast);
        if (!state.controls(dialog)) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        state.setFonts();
        state.layout(dialog);
        SendMessageW(dialog, DM_SETDEFID, IDCANCEL, 0);
        SetFocus(state.cancel);
        return FALSE;
    }

    auto* state = reinterpret_cast<PreviewDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    switch (message) {
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, LOWORD(wParam));
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case WM_DPICHANGED:
        state->dpi = LOWORD(wParam);
        state->setFonts();
        state->layout(dialog, reinterpret_cast<const RECT*>(lParam));
        return TRUE;
    case WM_CTLCOLORDLG:
        return reinterpret_cast<INT_PTR>(state->pane);
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool list = message == WM_CTLCOLORLISTBOX;
        const HWND child = reinterpret_cast<HWND>(lParam);
        const bool secondary = child == state->note;
        SetTextColor(dc, secondary ? state->palette.muted : state->palette.ink);
        SetBkColor(dc, list ? state->palette.field : state->palette.pane);
        return reinterpret_cast<INT_PTR>(list ? state->field : state->pane);
    }
    case WM_MEASUREITEM: {
        auto& measure = *reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (measure.CtlType == ODT_LISTBOX && measure.CtlID == TargetList) {
            measure.itemHeight = state->px(TargetRowHeight);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        const auto& draw = *reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (draw.CtlType == ODT_LISTBOX && draw.CtlID == TargetList) {
            state->drawTarget(draw);
            return TRUE;
        }
        break;
    }
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<const NMHDR*>(lParam);
        if (!state->highContrast && header.code == NM_CUSTOMDRAW &&
            (header.hwndFrom == state->confirm || header.hwndFrom == state->cancel)) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
            if (draw.dwDrawStage == CDDS_PREPAINT) {
                state->drawButton(draw);
                SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
                return TRUE;
            }
        }
        break;
    }
    }
    return FALSE;
}

} // namespace detail

inline bool confirm(HWND owner, const theme::Palette& palette, UINT dpi, std::size_t commits,
                    const std::vector<display::Target>& targets, bool demo = true) {
    const detail::DialogTemplate layout{
        {WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME, WS_EX_DLGMODALFRAME, 0, 0, 0, 300, 180},
        0, 0, L"执行预览"
    };
    detail::PreviewDialog state{owner, palette, dpi ? dpi : USER_DEFAULT_SCREEN_DPI, commits, targets, demo};
    return DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, owner, detail::procedure,
                                   reinterpret_cast<LPARAM>(&state)) == IDOK;
}

} // namespace preview
