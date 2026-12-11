#pragma once

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <string>
#include <vector>

#include "chrome.h"
#include "theme.h"

namespace config_dialog {

namespace detail {

struct alignas(DWORD) Template {
    DLGTEMPLATE dialog;
    WORD menu = 0;
    WORD windowClass = 0;
    wchar_t name[20]{};
};
static_assert(offsetof(Template, menu) == sizeof(DLGTEMPLATE));

struct Modal {
    HWND owner;
    theme::Palette palette;
    UINT dpi;
    const std::vector<std::wstring>* items = nullptr;
    bool pathPrompt = false;
    std::wstring text;
    int selected = -1;
    bool highContrast = false;
    HFONT font = nullptr;
    HBRUSH pane = nullptr;
    HBRUSH field = nullptr;

    ~Modal() {
        if (font) DeleteObject(font);
        if (pane) DeleteObject(pane);
        if (field) DeleteObject(field);
    }

    int px(int n) const { return MulDiv(n, static_cast<int>(dpi), 96); }
    HWND child(HWND dialog, const wchar_t* type, const wchar_t* value, DWORD style, int id,
               int x, int y, int width, int height) const {
        HWND control = CreateWindowExW(0, type, value, WS_CHILD | WS_VISIBLE | style,
                                        px(x), px(y), px(width), px(height), dialog,
                                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        return control;
    }

    bool setup(HWND dialog) {
        const bool list = items != nullptr;
        const int width = list ? 490 : 390;
        const int height = list ? 310 : 117;
        pane = CreateSolidBrush(palette.pane);
        field = CreateSolidBrush(palette.field);
        font = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH, L"Segoe UI");
        RECT ownerRect{};
        GetWindowRect(owner, &ownerRect);
        RECT bounds{0, 0, px(width), px(height)};
        AdjustWindowRectExForDpi(&bounds, static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE)),
                                FALSE, static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE)), dpi);
        const int w = bounds.right - bounds.left;
        const int h = bounds.bottom - bounds.top;
        SetWindowPos(dialog, nullptr, (ownerRect.left + ownerRect.right - w) / 2,
                     (ownerRect.top + ownerRect.bottom - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        const bool dark = GetRValue(palette.pane) + GetGValue(palette.pane) + GetBValue(palette.pane) < 390;
        HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
        highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                       (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        theme::applyCaption(dialog, palette, dark, highContrast);

        if (list) {
            const HWND selection = child(dialog, L"LISTBOX", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL |
                                         WS_HSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY, 200,
                                         14, 16, width - 28, 240);
            int longest = 0;
            if (const HDC dc = GetDC(selection)) {
                const HGDIOBJ previous = SelectObject(dc, font);
                for (const auto& name : *items) {
                    SendMessageW(selection, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
                    SIZE size{};
                    GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &size);
                    longest = (std::max)(longest, static_cast<int>(size.cx));
                }
                SelectObject(dc, previous);
                ReleaseDC(selection, dc);
            }
            SendMessageW(selection, LB_SETHORIZONTALEXTENT, longest + px(14), 0);
            child(dialog, L"BUTTON", L"删除组合", WS_TABSTOP, 102, 14, 270, 94, 27);
            EnableWindow(GetDlgItem(dialog, 102), FALSE);
            child(dialog, L"BUTTON", L"关闭", WS_TABSTOP, IDCANCEL, width - 101, 270, 87, 27);
            SetFocus(selection);
        } else {
            child(dialog, L"STATIC", pathPrompt ? L"本地仓库路径" : L"组合名称",
                  SS_LEFT, 0, 14, 12, 350, 21);
            const HWND edit = child(dialog, L"EDIT", text.c_str(), WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
                                    200, 14, 36, width - 28, 28);
            SendMessageW(edit, EM_SETLIMITTEXT, pathPrompt ? 4096 : 160, 0);
            child(dialog, L"BUTTON", pathPrompt ? L"添加" : L"保存", WS_TABSTOP | BS_DEFPUSHBUTTON,
                  IDOK, width - 190, 77, 82, 27);
            child(dialog, L"BUTTON", L"取消", WS_TABSTOP, IDCANCEL, width - 100, 77, 86, 27);
            SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
            SetFocus(edit);
            SendMessageW(edit, EM_SETSEL, 0, -1);
        }
        return false;
    }

    void drawButton(const NMCUSTOMDRAW& draw) const {
        const int saved = SaveDC(draw.hdc);
        if (!saved) {
            return;
        }
        const bool primary = draw.hdr.idFrom == IDOK;
        const bool disabled = (draw.uItemState & CDIS_DISABLED) != 0;
        const bool pressed = (draw.uItemState & CDIS_SELECTED) != 0;
        const bool hot = (draw.uItemState & CDIS_HOT) != 0;
        const COLORREF face = disabled ? palette.disabled
                              : primary ? (pressed ? palette.pressed : palette.action)
                                        : (pressed || hot ? palette.selected : palette.raised);
        const COLORREF border = primary && !disabled ? palette.action : palette.line;
        RECT bounds = draw.rc;
        FillRect(draw.hdc, &bounds, pane);
        chrome::drawSurface(draw.hdc, bounds, px(7), face, border);
        SetBkMode(draw.hdc, TRANSPARENT);
        SetTextColor(draw.hdc, disabled ? palette.muted : primary ? palette.actionText : palette.ink);
        if (font) {
            SelectObject(draw.hdc, font);
        }
        wchar_t title[32]{};
        GetWindowTextW(draw.hdr.hwndFrom, title, static_cast<int>(std::size(title)));
        DrawTextW(draw.hdc, title, -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (draw.uItemState & CDIS_FOCUS) {
            InflateRect(&bounds, -px(4), -px(4));
            DrawFocusRect(draw.hdc, &bounds);
        }
        RestoreDC(draw.hdc, saved);
    }
};

inline INT_PTR CALLBACK procedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<Modal*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<Modal*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        return state->setup(dialog);
    }
    if (!state) return FALSE;
    switch (message) {
    case WM_CTLCOLORDLG:
        return reinterpret_cast<INT_PTR>(state->pane);
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool pane = message == WM_CTLCOLORSTATIC;
        SetTextColor(dc, state->palette.ink);
        SetBkColor(dc, pane ? state->palette.pane : state->palette.field);
        return reinterpret_cast<INT_PTR>(pane ? state->pane : state->field);
    }
    case WM_CLOSE:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<const NMHDR*>(lParam);
        if (!state->highContrast && header.code == NM_CUSTOMDRAW &&
            (header.idFrom == 102 || header.idFrom == IDOK || header.idFrom == IDCANCEL)) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
            if (draw.dwDrawStage == CDDS_PREPAINT) {
                state->drawButton(draw);
                SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
                return TRUE;
            }
        }
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        case 200:
            if (state->items && HIWORD(wParam) == LBN_SELCHANGE) {
                EnableWindow(GetDlgItem(dialog, 102), TRUE);
            }
            return TRUE;
        case 102:
            state->selected = static_cast<int>(SendDlgItemMessageW(dialog, 200, LB_GETCURSEL, 0, 0));
            if (state->selected >= 0) {
                EndDialog(dialog, IDOK);
            }
            return TRUE;
        case IDOK:
            if (!state->items) {
                wchar_t name[4097]{};
                GetDlgItemTextW(dialog, 200, name, static_cast<int>(std::size(name)));
                std::wstring text(name);
                const auto first = text.find_first_not_of(L" \t\r\n");
                if (first != std::wstring::npos) {
                    state->text = text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
                    EndDialog(dialog, IDOK);
                }
            }
            return TRUE;
        }
        break;
    }
    return FALSE;
}

inline INT_PTR show(const wchar_t* title, Modal& state) {
    Template layout{{WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME,
                      WS_EX_DLGMODALFRAME, 0, 0, 0, 260, 180}};
    lstrcpynW(layout.name, title, static_cast<int>(std::size(layout.name)));
    return DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, state.owner,
                                   procedure, reinterpret_cast<LPARAM>(&state));
}

} // namespace detail

inline int chooseGroupToRemove(HWND owner, const theme::Palette& palette, UINT dpi,
                               const std::vector<std::wstring>& names) {
    detail::Modal state{owner, palette, dpi, &names, false, {}};
    return detail::show(L"管理组合", state) == IDOK ? state.selected : -1;
}

inline std::wstring nameGroup(HWND owner, const theme::Palette& palette, UINT dpi,
                              const std::wstring& suggested) {
    detail::Modal state{owner, palette, dpi, nullptr, false, suggested};
    return detail::show(L"保存组合", state) == IDOK ? state.text : std::wstring{};
}

inline std::wstring inputPath(HWND owner, const theme::Palette& palette, UINT dpi) {
    detail::Modal state{owner, palette, dpi, nullptr, true, {}};
    if (detail::show(L"添加仓库", state) != IDOK) {
        return {};
    }
    auto& text = state.text;
    if (text.size() >= 2 && text.front() == L'"' && text.back() == L'"') {
        text = text.substr(1, text.size() - 2);
    }
    return state.text;
}

} // namespace config_dialog
