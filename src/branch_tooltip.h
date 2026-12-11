#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <new>
#include <string>
#include <utility>

namespace branch_tooltip {
namespace detail {

constexpr UINT_PTR SubclassId = 1;
constexpr UINT_PTR ToolId = 1;

inline LRESULT CALLBACK popupProcedure(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
inline LRESULT CALLBACK tooltipProcedure(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

struct HoverTip {
    HWND combo = nullptr;
    HWND popup = nullptr;
    HWND tooltip = nullptr;
    POINT lastPoint{};
    bool waiting = false;
    bool visible = false;
    std::wstring text;

    TOOLINFOW toolInfo() {
        TOOLINFOW info{};
        info.cbSize = sizeof(info);
        info.uFlags = TTF_TRACK | TTF_ABSOLUTE | TTF_TRANSPARENT;
        info.hwnd = combo;
        info.uId = ToolId;
        info.lpszText = text.data();
        return info;
    }

    void hide() {
        if (tooltip && visible) {
            visible = false;
            auto info = toolInfo();
            SendMessageW(tooltip, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&info));
        }
    }

    void reset() {
        if (popup && (waiting || visible)) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_CANCEL | TME_HOVER | TME_LEAVE, popup, 0};
            TrackMouseEvent(&tracking);
        }
        waiting = false;
        hide();
    }

    void releasePopup() {
        reset();
        if (popup) {
            RemoveWindowSubclass(popup, popupProcedure, SubclassId);
            popup = nullptr;
        }
        if (tooltip) {
            DestroyWindow(tooltip);
            tooltip = nullptr;
        }
    }

    void bindPopup() {
        COMBOBOXINFO info{};
        info.cbSize = sizeof(info);
        if (!GetComboBoxInfo(combo, &info) || !info.hwndList || info.hwndList == popup) {
            return;
        }
        releasePopup();
        if (SetWindowSubclass(info.hwndList, popupProcedure, SubclassId,
                              reinterpret_cast<DWORD_PTR>(this))) {
            popup = info.hwndList;
        }
    }

    bool canShow() const {
        return popup && IsWindowVisible(popup) && IsWindowEnabled(combo) &&
               SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0;
    }

    bool makeTooltip() {
        if (tooltip) {
            return true;
        }
        tooltip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, TOOLTIPS_CLASSW,
                                  nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP | TTS_NOANIMATE |
                                      TTS_NOFADE,
                                  CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                  popup, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!tooltip) {
            return false;
        }
        auto info = toolInfo();
        if (!SetWindowSubclass(tooltip, tooltipProcedure, SubclassId, reinterpret_cast<DWORD_PTR>(this)) ||
            !SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info))) {
            DestroyWindow(tooltip);
            tooltip = nullptr;
            return false;
        }
        return true;
    }

    void move(POINT point) {
        if (!canShow()) {
            reset();
            return;
        }
        if ((waiting || visible) && point.x == lastPoint.x && point.y == lastPoint.y) {
            return;
        }
        lastPoint = point;
        hide();
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_HOVER | TME_LEAVE, popup, HOVER_DEFAULT};
        waiting = TrackMouseEvent(&tracking) != FALSE;
    }

    void hover() {
        if (!waiting || !canShow()) {
            return;
        }
        waiting = false;
        POINT screen{};
        if (!GetCursorPos(&screen)) {
            return;
        }
        POINT point = screen;
        RECT client{};
        if (!ScreenToClient(popup, &point) || point.x != lastPoint.x || point.y != lastPoint.y ||
            !GetClientRect(popup, &client) || !PtInRect(&client, point)) {
            return;
        }
        const LRESULT hit = SendMessageW(popup, LB_ITEMFROMPOINT, 0, MAKELPARAM(point.x, point.y));
        const int index = LOWORD(hit);
        RECT item{};
        if (HIWORD(hit) || SendMessageW(popup, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&item)) == LB_ERR ||
            !PtInRect(&item, point)) {
            return;
        }
        const LRESULT count = SendMessageW(combo, CB_GETLBTEXTLEN, index, 0);
        if (count <= 0) {
            return;
        }
        std::wstring name(static_cast<std::size_t>(count) + 1, L'\0');
        const LRESULT copied = SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(name.data()));
        if (copied <= 0) {
            return;
        }
        name.resize(static_cast<std::size_t>(copied));

        const UINT dpi = GetDpiForWindow(popup);
        const auto px = [dpi](int logical) { return MulDiv(logical, dpi ? dpi : 96, 96); };
        const LONG width = (std::min)(item.right, client.right) - (std::max)(item.left, client.left)
                           - px(5) - px(4);
        if (width <= 0) {
            return;
        }
        const HDC dc = GetDC(popup);
        if (!dc) {
            return;
        }
        const auto font = reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0));
        const HGDIOBJ previous = font ? SelectObject(dc, font) : nullptr;
        RECT textRect{};
        const int painted = DrawTextW(dc, name.c_str(), static_cast<int>(name.size()), &textRect,
                                      DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        if (previous) {
            SelectObject(dc, previous);
        }
        ReleaseDC(popup, dc);
        if (!painted || textRect.right <= width) {
            return;
        }

        text = std::move(name);
        if (!makeTooltip()) {
            return;
        }
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (!GetMonitorInfoW(MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), &monitor)) {
            return;
        }
        const RECT& work = monitor.rcWork;
        const LONG maxWidth = (std::max)(1L, work.right - work.left - px(12));
        SendMessageW(tooltip, TTM_SETMAXTIPWIDTH, 0, maxWidth);
        auto info = toolInfo();
        SendMessageW(tooltip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&info));
        const LRESULT size = SendMessageW(tooltip, TTM_GETBUBBLESIZE, 0, reinterpret_cast<LPARAM>(&info));
        const LONG tipWidth = LOWORD(size);
        const LONG tipHeight = HIWORD(size);
        const LONG x = (std::clamp)(screen.x + px(12), work.left, (std::max)(work.left, work.right - tipWidth));
        LONG y = screen.y + px(20);
        if (y + tipHeight > work.bottom) {
            y = screen.y - tipHeight - px(6);
        }
        y = (std::clamp)(y, work.top, (std::max)(work.top, work.bottom - tipHeight));
        SendMessageW(tooltip, TTM_TRACKPOSITION, 0, MAKELPARAM(x, y));
        visible = true;
        SendMessageW(tooltip, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&info));
    }
};

inline LRESULT CALLBACK tooltipProcedure(HWND tooltip, UINT message, WPARAM wParam, LPARAM lParam,
                                         UINT_PTR id, DWORD_PTR data) {
    switch (message) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCDESTROY: {
        auto& state = *reinterpret_cast<HoverTip*>(data);
        state.tooltip = nullptr;
        state.visible = false;
        RemoveWindowSubclass(tooltip, tooltipProcedure, id);
        break;
    }
    }
    return DefSubclassProc(tooltip, message, wParam, lParam);
}

inline LRESULT CALLBACK popupProcedure(HWND popup, UINT message, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR, DWORD_PTR data) {
    auto& state = *reinterpret_cast<HoverTip*>(data);
    switch (message) {
    case WM_MOUSEMOVE:
        if (wParam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) {
            state.reset();
        } else {
            state.move({static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))});
        }
        break;
    case WM_MOUSEHOVER:
        state.hover();
        break;
    case WM_MOUSELEAVE:
    case WM_NCMOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_VSCROLL:
    case WM_HSCROLL:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KILLFOCUS:
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
    case WM_SHOWWINDOW:
    case WM_WINDOWPOSCHANGING:
    case WM_DPICHANGED:
    case LB_SETTOPINDEX:
    case LB_RESETCONTENT:
        state.reset();
        break;
    case WM_NCDESTROY:
        state.releasePopup();
        break;
    }
    return DefSubclassProc(popup, message, wParam, lParam);
}

inline LRESULT CALLBACK comboProcedure(HWND combo, UINT message, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR id, DWORD_PTR data) {
    auto* state = reinterpret_cast<HoverTip*>(data);
    switch (message) {
    case WM_NCDESTROY:
        state->releasePopup();
        RemoveWindowSubclass(combo, comboProcedure, id);
        delete state;
        break;
    case CB_SHOWDROPDOWN:
        state->reset();
        state->bindPopup();
        break;
    case WM_SHOWWINDOW:
    case WM_THEMECHANGED:
        state->reset();
        state->bindPopup();
        break;
    case CB_RESETCONTENT:
    case CB_DELETESTRING:
    case CB_SETCURSEL:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_CANCELMODE:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    case WM_WINDOWPOSCHANGING:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        state->reset();
        break;
    }
    return DefSubclassProc(combo, message, wParam, lParam);
}

} // namespace detail

inline void install(HWND combo) {
    DWORD_PTR installed = 0;
    if (!combo || GetWindowSubclass(combo, detail::comboProcedure, detail::SubclassId, &installed)) {
        return;
    }
    auto* state = new (std::nothrow) detail::HoverTip;
    if (!state) {
        return;
    }
    state->combo = combo;
    if (!SetWindowSubclass(combo, detail::comboProcedure, detail::SubclassId,
                           reinterpret_cast<DWORD_PTR>(state))) {
        delete state;
        return;
    }
    state->bindPopup();
}

} // namespace branch_tooltip
