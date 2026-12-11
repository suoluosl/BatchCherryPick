#pragma once

#include <shobjidl.h>

#include "chrome.h"
#include "config_dialog.h"
#include "git_requests.h"
#include "settings.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace repo_dialog {
namespace detail {

enum ControlId { Browse = 101, Remove, InputPath, List = 200 };

struct FolderChoice {
    std::vector<std::wstring> paths;
    bool failed = false;
};

inline void addFolder(FolderChoice& choice, IShellItem* item) {
    PWSTR path = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        choice.paths.emplace_back(path);
    } else {
        choice.failed = true;
    }
    CoTaskMemFree(path);
}

inline FolderChoice chooseFolders(HWND owner) {
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(initialized)) return {{}, true};
    FolderChoice choice;
    IFileOpenDialog* dialog = nullptr;
    HRESULT status = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(status)) {
        FILEOPENDIALOGOPTIONS options{};
        dialog->GetOptions(&options);
        options |= FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
        const bool multi = SUCCEEDED(dialog->SetOptions(options | FOS_ALLOWMULTISELECT));
        status = multi ? S_OK : dialog->SetOptions(options);
        if (SUCCEEDED(status)) {
            dialog->SetTitle(L"选择本地 Git 仓库");
            status = dialog->Show(owner);
        }
        if (SUCCEEDED(status)) {
            IShellItemArray* items = nullptr;
            if (multi && SUCCEEDED(dialog->GetResults(&items))) {
                DWORD count = 0;
                if (SUCCEEDED(items->GetCount(&count))) {
                    for (DWORD i = 0; i < count; ++i) {
                        IShellItem* item = nullptr;
                        if (SUCCEEDED(items->GetItemAt(i, &item))) {
                            addFolder(choice, item);
                            item->Release();
                        } else {
                            choice.failed = true;
                        }
                    }
                } else {
                    choice.failed = true;
                }
                items->Release();
            } else {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dialog->GetResult(&item))) {
                    addFolder(choice, item);
                    item->Release();
                } else {
                    choice.failed = true;
                }
            }
        }
        dialog->Release();
    }
    CoUninitialize();
    choice.failed |= FAILED(status) && status != HRESULT_FROM_WIN32(ERROR_CANCELLED);
    return choice;
}

inline std::wstring windowText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring value(static_cast<std::size_t>(length) + 1, L'\0');
    value.resize(GetWindowTextW(control, value.data(), length + 1));
    return value;
}

inline std::wstring pathKey(std::wstring path) {
    if (path.starts_with(L"\\\\?\\UNC\\")) path.replace(0, 8, L"\\\\");
    else if (path.starts_with(L"\\\\?\\")) path.erase(0, 4);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed) {
        std::wstring full(needed, L'\0');
        const DWORD length = GetFullPathNameW(path.c_str(), needed, full.data(), nullptr);
        if (length && length < needed) {
            full.resize(length);
            path = std::move(full);
        }
    }
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return path;
}

struct Modal {
    HWND owner;
    const theme::Palette& palette;
    UINT dpi;
    const std::vector<settings::Repo>& initialRepos;
    std::vector<settings::Repo> repos;
    reads::Queue queue;
    std::size_t pending = 0;
    bool closeRequested = false;
    bool highContrast = false;
    std::wstring errors;
    HWND list = nullptr;
    HWND browse = nullptr, remove = nullptr, input = nullptr, close = nullptr;
    HWND returnFocus = nullptr;
    HFONT font = nullptr;
    HBRUSH pane = nullptr, field = nullptr;

    Modal(HWND ownerWindow, const theme::Palette& colors, UINT scale, const std::vector<settings::Repo>& initial)
        : owner(ownerWindow), palette(colors), dpi(scale), initialRepos(initial), repos(initial) {}

    ~Modal() {
        queue.close();
        if (font) DeleteObject(font);
        if (pane) DeleteObject(pane);
        if (field) DeleteObject(field);
    }

    int px(int dip) const { return MulDiv(dip, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); }

    bool create(HWND dialog) {
        const auto child = [dialog](const wchar_t* type, const wchar_t* value, DWORD style, int id = 0) {
            return CreateWindowExW(0, type, value, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, dialog,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        };
        pane = CreateSolidBrush(palette.pane);
        field = CreateSolidBrush(palette.field);
        list = child(L"LISTBOX", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL |
                     LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | LBS_EXTENDEDSEL, List);
        browse = child(L"BUTTON", L"选择目录", WS_TABSTOP, Browse);
        input = child(L"BUTTON", L"输入路径", WS_TABSTOP, InputPath);
        remove = child(L"BUTTON", L"移除仓库", WS_TABSTOP, Remove);
        close = child(L"BUTTON", L"关闭", WS_TABSTOP | BS_DEFPUSHBUTTON, IDCANCEL);
        if (!list || !browse || !input || !remove || !close) {
            return false;
        }
        queue.open(dialog);
        for (const auto& repo : repos) addRow(repo);
        setFont();
        updateControls();
        SendMessageW(dialog, DM_SETDEFID, IDCANCEL, 0);
        return true;
    }

    void setFont() {
        const HFONT next = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                       DEFAULT_PITCH, L"Segoe UI");
        const auto selected = next ? next : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        for (HWND child : {list, browse, input, remove, close}) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(selected), TRUE);
        }
        if (font) DeleteObject(font);
        font = next;
        resizeListExtent();
    }

    void layout(HWND dialog, const RECT* suggested = nullptr) const {
        const HMONITOR monitor = suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST)
                                           : MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) return;
        const RECT work = info.rcWork;
        RECT anchor{};
        if (suggested) anchor = *suggested;
        else if (!GetWindowRect(owner, &anchor)) anchor = work;

        RECT frame{};
        AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE)), FALSE,
                                static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE)), dpi);
        const int frameWidth = frame.right - frame.left;
        const int frameHeight = frame.bottom - frame.top;
        const int width = (std::min)(px(540), static_cast<int>(work.right - work.left) - frameWidth);
        const int height = (std::min)(px(310), static_cast<int>(work.bottom - work.top) - frameHeight);
        const LONG outerWidth = width + frameWidth;
        const LONG outerHeight = height + frameHeight;
        const LONG x = std::clamp((anchor.left + anchor.right - outerWidth) / 2, work.left, work.right - outerWidth);
        const LONG y = std::clamp((anchor.top + anchor.bottom - outerHeight) / 2, work.top, work.bottom - outerHeight);
        SetWindowPos(dialog, nullptr, x, y, outerWidth, outerHeight, SWP_NOZORDER | SWP_NOACTIVATE);

        const int pad = px(14), gap = px(8), bh = px(28);
        const int body = width - 2 * pad;
        const int bw = (std::min)(px(96), (body - 3 * gap) / 4);
        const int buttonsY = height - pad - bh;
        MoveWindow(list, pad, pad, body, (std::max)(1, buttonsY - pad - gap), TRUE);
        MoveWindow(browse, pad, buttonsY, bw, bh, TRUE);
        MoveWindow(input, pad + bw + gap, buttonsY, bw, bh, TRUE);
        MoveWindow(remove, pad + (bw + gap) * 2, buttonsY, bw, bh, TRUE);
        MoveWindow(close, width - pad - bw, buttonsY, bw, bh, TRUE);
    }

    void addRow(const settings::Repo& repo) const {
        const auto label = repo.name + L"  ·  " + repo.path;
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }

    void resizeListExtent() const {
        const HDC dc = GetDC(list);
        if (!dc) return;
        const auto selected = font ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        const HGDIOBJ original = SelectObject(dc, selected);
        int width = 0;
        for (const auto& repo : repos) {
            const auto label = repo.name + L"  ·  " + repo.path;
            SIZE measured{};
            GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &measured);
            width = (std::max)(width, static_cast<int>(measured.cx));
        }
        SelectObject(dc, original);
        ReleaseDC(list, dc);
        SendMessageW(list, LB_SETHORIZONTALEXTENT, width + px(14), 0);
    }

    void updateControls() const {
        EnableWindow(remove, pending == 0 && SendMessageW(list, LB_GETSELCOUNT, 0, 0) > 0);
        EnableWindow(browse, pending == 0);
        EnableWindow(input, pending == 0);
        EnableWindow(close, !closeRequested);
    }

    void addError(const std::wstring& detail) {
        if (!errors.empty()) errors += L"\r\n\r\n";
        errors += detail;
    }

    void finishBatch(HWND dialog) {
        updateControls();
        if (pending != 0) return;
        if (!errors.empty()) {
            const auto message = std::exchange(errors, {});
            MessageBoxW(dialog, message.c_str(), L"仓库登记", MB_OK | MB_ICONINFORMATION);
        }
        if (closeRequested) {
            EndDialog(dialog, IDCANCEL);
        } else if (const HWND button = std::exchange(returnFocus, nullptr)) {
            SetFocus(button);
        }
    }

    void start(HWND dialog, HWND button, std::vector<std::wstring> paths, bool pickerFailed = false) {
        if (pending || closeRequested || (paths.empty() && !pickerFailed)) return;
        returnFocus = button;
        errors.clear();
        if (pickerFailed) addError(L"部分目录未能从选择器读取，可使用「输入路径」添加。");
        for (auto& path : paths) {
            if (queue.submit({reads::Kind::Repository, path, {}})) ++pending;
            else addError(L"未能开始校验 · " + path);
        }
        finishBatch(dialog);
    }

    void removeSelected() {
        const auto selected = SendMessageW(list, LB_GETSELCOUNT, 0, 0);
        if (selected <= 0 || pending || closeRequested) return;
        std::vector<int> indices(static_cast<std::size_t>(selected));
        const auto actual = SendMessageW(list, LB_GETSELITEMS, indices.size(), reinterpret_cast<LPARAM>(indices.data()));
        if (actual <= 0) return;
        indices.resize(static_cast<std::size_t>(actual));
        std::sort(indices.rbegin(), indices.rend());
        for (int index : indices) {
            if (index < 0 || static_cast<std::size_t>(index) >= repos.size()) continue;
            repos.erase(repos.begin() + index);
            SendMessageW(list, LB_DELETESTRING, static_cast<WPARAM>(index), 0);
        }
        resizeListExtent();
        updateControls();
        SetFocus(list);
    }

    void complete(HWND dialog) {
        bool added = false;
        for (auto& reply : queue.take()) {
            if (pending) --pending;
            if (!reply.error.empty()) {
                addError(L"无法添加 · " + reply.request.path + L"\r\n" + reply.error);
                continue;
            }
            const auto key = pathKey(reply.repository.path);
            const auto samePath = [&key](const settings::Repo& repo) {
                return CompareStringOrdinal(pathKey(repo.path).c_str(), -1, key.c_str(), -1, TRUE) == CSTR_EQUAL;
            };
            if (std::any_of(repos.begin(), repos.end(), samePath)) {
                addError(L"已登记 · " + reply.request.path);
                continue;
            }
            const auto previous = std::find_if(initialRepos.begin(), initialRepos.end(), samePath);
            if (previous != initialRepos.end()) {
                repos.push_back(*previous);
            } else {
                repos.push_back({std::move(reply.repository.path), std::move(reply.repository.name)});
            }
            addRow(repos.back());
            added = true;
        }
        if (added) {
            resizeListExtent();
            SendMessageW(list, LB_SETTOPINDEX, repos.size() - 1, 0);
        }
        finishBatch(dialog);
    }

    void requestClose(HWND dialog) {
        if (pending == 0) EndDialog(dialog, IDCANCEL);
        else {
            closeRequested = true;
            updateControls();
        }
    }

    void drawButton(const NMCUSTOMDRAW& draw) const {
        const bool primary = draw.hdr.hwndFrom == browse;
        const bool disabled = (draw.uItemState & CDIS_DISABLED) != 0;
        const bool hot = (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
        const HDC dc = draw.hdc;
        const int saved = SaveDC(dc);
        if (!saved) return;
        RECT area = draw.rc;
        if (pane) FillRect(dc, &area, pane);
        const COLORREF face = disabled ? palette.disabled : primary ? (hot ? palette.pressed : palette.action)
                                                                   : (hot ? palette.selected : palette.raised);
        chrome::drawSurface(dc, area, px(8), face, disabled || !primary ? palette.line : face);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, disabled ? palette.muted : primary ? palette.actionText : palette.ink);
        const auto caption = windowText(draw.hdr.hwndFrom);
        DrawTextW(dc, caption.c_str(), static_cast<int>(caption.size()), &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (draw.uItemState & CDIS_FOCUS) {
            InflateRect(&area, -px(4), -px(4));
            DrawFocusRect(dc, &area);
        }
        RestoreDC(dc, saved);
    }
};

inline INT_PTR CALLBACK procedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<Modal*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        HIGHCONTRASTW settings{sizeof(HIGHCONTRASTW), 0, nullptr};
        state.highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
                             (settings.dwFlags & HCF_HIGHCONTRASTON);
        const COLORREF color = state.palette.pane;
        theme::applyCaption(dialog, state.palette, GetRValue(color) + GetGValue(color) + GetBValue(color) < 384,
                            state.highContrast);
        if (!state.create(dialog)) { EndDialog(dialog, -1); return TRUE; }
        state.layout(dialog);
        SetFocus(state.list);
        return FALSE;
    }

    auto* state = reinterpret_cast<Modal*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case Browse:
            if (!state->pending) {
                auto choice = chooseFolders(dialog);
                state->start(dialog, state->browse, std::move(choice.paths), choice.failed);
            }
            return TRUE;
        case InputPath:
            if (!state->pending) {
                auto path = config_dialog::inputPath(dialog, state->palette, state->dpi);
                if (!path.empty()) state->start(dialog, state->input, {std::move(path)});
            }
            return TRUE;
        case Remove:
            state->removeSelected();
            return TRUE;
        case List:
            if (HIWORD(wParam) == LBN_SELCHANGE) state->updateControls();
            return TRUE;
        case IDCANCEL:
        case IDOK:
            state->requestClose(dialog);
            return TRUE;
        }
        break;
    case reads::Ready:
        state->complete(dialog);
        return TRUE;
    case WM_CLOSE:
        state->requestClose(dialog);
        return TRUE;
    case WM_NCDESTROY:
        state->queue.close();
        break;
    case WM_DPICHANGED:
        state->dpi = LOWORD(wParam);
        state->setFont();
        state->layout(dialog, reinterpret_cast<const RECT*>(lParam));
        return TRUE;
    case WM_CTLCOLORDLG:
        return reinterpret_cast<INT_PTR>(state->pane);
    case WM_CTLCOLORLISTBOX: {
        const auto dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, state->palette.ink);
        SetBkColor(dc, state->palette.field);
        return reinterpret_cast<INT_PTR>(state->field);
    }
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<const NMHDR*>(lParam);
        if (state->highContrast || header.code != NM_CUSTOMDRAW) break;
        if (header.idFrom != Browse && header.idFrom != Remove && header.idFrom != InputPath && header.idFrom != IDCANCEL) break;
        const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
        if (draw.dwDrawStage != CDDS_PREPAINT) break;
        state->drawButton(draw);
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
        return TRUE;
    }
    }
    return FALSE;
}

} // namespace detail

inline bool manage(HWND owner, const theme::Palette& palette, UINT dpi, std::vector<settings::Repo>& repos) {
    const config_dialog::detail::Template layout{{WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME,
                                                   WS_EX_DLGMODALFRAME, 0, 0, 0, 300, 220},
                                                   0, 0, L"管理仓库"};
    detail::Modal state(owner, palette, dpi ? dpi : USER_DEFAULT_SCREEN_DPI, repos);
    if (DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, owner, detail::procedure,
                                reinterpret_cast<LPARAM>(&state)) == -1) return false;
    if (std::equal(repos.begin(), repos.end(), state.repos.begin(), state.repos.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.path == rhs.path && lhs.name == rhs.name;
    })) return false;
    repos = std::move(state.repos);
    return true;
}

} // namespace repo_dialog
