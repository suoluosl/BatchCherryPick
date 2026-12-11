#pragma once

#include "chrome.h"
#include "theme.h"

#include <algorithm>
#include <array>
#include <new>

namespace execution_overlay {
namespace detail {

constexpr wchar_t WindowClass[] = L"BatchCherryPickExecutionOverlay";
constexpr UINT_PTR SpinnerTimer = 1;
constexpr UINT SpinnerPeriodMs = 100;

struct Card {
    RECT bounds{};
    RECT glyph{};
    RECT text{};
};

struct View {
    theme::Palette palette = theme::colors(true, false);
    UINT dpi = USER_DEFAULT_SCREEN_DPI;
    HFONT font = nullptr;
    bool demo = false;
    bool animating = false;
    std::size_t frame = 0;
    int regionWidth = 0;
    int regionHeight = 0;
    int regionDiameter = 0;

    ~View() { if (font) DeleteObject(font); }

    int px(int dip) const { return MulDiv(dip, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); }

    const wchar_t* title() const { return demo ? L"正在演示" : L"正在执行 Cherry-pick"; }

    void update(const theme::Palette& colors, UINT scale) {
        palette = colors;
        const UINT next = scale ? scale : USER_DEFAULT_SCREEN_DPI;
        if (next != dpi && font) {
            DeleteObject(font);
            font = nullptr;
        }
        dpi = next;
    }

    RECT placement(const RECT& workspace) const {
        const int availableWidth = (std::max)(0L, workspace.right - workspace.left);
        const int availableHeight = (std::max)(0L, workspace.bottom - workspace.top);
        const int width = (std::min)(px(308), availableWidth);
        const int height = (std::min)(px(67), availableHeight);
        const LONG x = workspace.left + (availableWidth - width) / 2;
        const LONG y = workspace.top + (availableHeight - height) / 2;
        return {x, y, x + width, y + height};
    }

    bool applyRegion(HWND window, int width, int height, bool visible) {
        if (width <= 0 || height <= 0) return true;
        const int diameter = 2 * (std::min)(px(10), (std::min)(width, height) / 2);
        if (width == regionWidth && height == regionHeight && diameter == regionDiameter) return true;
        HRGN region = diameter > 0 ? CreateRoundRectRgn(0, 0, width, height, diameter, diameter)
                                    : CreateRectRgn(0, 0, width, height);
        if (!region) return false;
        // A successful SetWindowRgn transfers the region to Windows.
        if (!SetWindowRgn(window, region, visible)) {
            DeleteObject(region);
            return false;
        }
        regionWidth = width;
        regionHeight = height;
        regionDiameter = diameter;
        return true;
    }

    Card geometry(const RECT& client) const {
        const int width = client.right - client.left;
        const int height = client.bottom - client.top;
        if (width <= 0 || height <= 0) return {};
        Card result;
        result.bounds = client;
        const int icon = px(22);
        const int gap = px(9);
        const int label = (std::min)(px(demo ? 84 : 192), width - px(24) - icon - gap);
        if (label > px(30) && height >= icon + px(8)) {
            const int left = client.left + (width - label - icon - gap) / 2;
            const int top = client.top + (height - icon) / 2;
            result.glyph = {left, top, left + icon, top + icon};
            result.text = {left + icon + gap, client.top, left + icon + gap + label, client.bottom};
        } else {
            result.text = result.bounds;
            InflateRect(&result.text, -px(8), 0);
        }
        return result;
    }

    void refreshAnimation(HWND window) {
        BOOL enabled = FALSE;
        if (IsWindowVisible(window) && !IsIconic(GetAncestor(window, GA_ROOT)) &&
            SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && enabled) {
            if (!animating) animating = SetTimer(window, SpinnerTimer, SpinnerPeriodMs, nullptr) != 0;
        } else {
            stopAnimation(window);
        }
    }

    void stopAnimation(HWND window) {
        if (!animating) return;
        KillTimer(window, SpinnerTimer);
        animating = false;
        frame = 0;
    }

    void step(HWND window) {
        if (!animating) return;
        if (!IsWindowVisible(window) || IsIconic(GetAncestor(window, GA_ROOT))) {
            stopAnimation(window);
            return;
        }
        RECT client{};
        GetClientRect(window, &client);
        const auto card = geometry(client);
        if (IsRectEmpty(&card.glyph)) return;
        ++frame;
        InvalidateRect(window, &card.glyph, FALSE);
    }

    void paintSpinner(HDC dc, const RECT& glyph) const {
        if (IsRectEmpty(&glyph)) return;
        constexpr std::array<POINT, 8> Dots{{{0, -8}, {6, -6}, {8, 0}, {6, 6},
                                             {0, 8}, {-6, 6}, {-8, 0}, {-6, -6}}};
        constexpr std::array<int, 8> Trail{100, 76, 57, 42, 32, 28, 24, 20};
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, palette.pane);
        FillRect(dc, &glyph, brush);
        SelectObject(dc, brush);
        SelectObject(dc, GetStockObject(NULL_PEN));
        const int x = (glyph.left + glyph.right) / 2;
        const int y = (glyph.top + glyph.bottom) / 2;
        const int radius = (std::max)(1, px(2));
        for (std::size_t index = 0; index < Dots.size(); ++index) {
            const int weight = animating ? Trail[(frame + Dots.size() - index) % Dots.size()] : 100;
            const auto color = [&](int accent, int pane) { return (accent * weight + pane * (100 - weight)) / 100; };
            SetDCBrushColor(dc, RGB(color(GetRValue(palette.accent), GetRValue(palette.pane)),
                                   color(GetGValue(palette.accent), GetGValue(palette.pane)),
                                   color(GetBValue(palette.accent), GetBValue(palette.pane))));
            const int left = x + px(Dots[index].x);
            const int top = y + px(Dots[index].y);
            Ellipse(dc, left - radius, top - radius, left + radius, top + radius);
        }
    }

    void paint(HWND window, HDC dc, const RECT* dirty = nullptr) {
        RECT background{};
        if (!GetClientRect(window, &background)) return;
        const int saved = SaveDC(dc);
        if (!saved) return;

        Card card = geometry(background);
        if (dirty && !IsRectEmpty(&card.glyph) && dirty->left >= card.glyph.left && dirty->right <= card.glyph.right &&
            dirty->top >= card.glyph.top && dirty->bottom <= card.glyph.bottom) {
            paintSpinner(dc, card.glyph);
            RestoreDC(dc, saved);
            return;
        }
        SetDCBrushColor(dc, palette.pane);
        FillRect(dc, &background, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (!IsRectEmpty(&card.bounds)) {
            chrome::drawSurface(dc, card.bounds, px(10), palette.pane, palette.line);
            paintSpinner(dc, card.glyph);
            if (!font) {
                font = CreateFontW(-MulDiv(13, static_cast<int>(dpi), 72), 0, 0, 0, FW_SEMIBOLD,
                                   FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            }
            SelectObject(dc, font ? static_cast<HGDIOBJ>(font) : GetStockObject(DEFAULT_GUI_FONT));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, palette.ink);
            DrawTextW(dc, title(), -1, &card.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        RestoreDC(dc, saved);
    }
};

inline View* view(HWND window) { return reinterpret_cast<View*>(GetWindowLongPtrW(window, GWLP_USERDATA)); }

inline LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* state = new (std::nothrow) View;
        if (!state) return FALSE;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        return TRUE;
    }
    auto* state = view(window);
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        if (state && dc) state->paint(window, dc, &paint.rcPaint);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_TIMER:
        if (state && wParam == SpinnerTimer) state->step(window);
        return 0;
    case WM_SHOWWINDOW:
        if (state) {
            if (wParam) state->refreshAnimation(window);
            else state->stopAnimation(window);
        }
        break;
    case WM_SETTINGCHANGE:
        if (state) {
            state->refreshAnimation(window);
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_PRINTCLIENT:
        if (state) state->paint(window, reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATEANDEAT;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_CONTEXTMENU:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
        return 0;
    case WM_NCDESTROY:
        if (state) state->stopAnimation(window);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        delete state;
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

inline bool parentFootprint(HWND child, HWND parent, RECT& footprint) {
    if (!parent || !GetWindowRect(child, &footprint)) return false;
    MapWindowPoints(HWND_DESKTOP, parent, reinterpret_cast<POINT*>(&footprint), 2);
    return !IsRectEmpty(&footprint);
}

inline void repaintFootprint(HWND parent, const RECT& footprint) {
    RedrawWindow(parent, &footprint, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

inline void place(HWND window, const RECT& bounds, const theme::Palette& palette, UINT dpi, UINT flags) {
    auto* state = view(window);
    if (!state) return;
    state->update(palette, dpi);
    const RECT card = state->placement(bounds);
    const int width = card.right - card.left;
    const int height = card.bottom - card.top;
    const bool visible = IsWindowVisible(window);
    const HWND parent = GetParent(window);
    RECT previous{};
    const bool moved = visible && parentFootprint(window, parent, previous) && !EqualRect(&previous, &card);
    if (!state->applyRegion(window, width, height, visible)) return;
    SetWindowPos(window, HWND_TOP, card.left, card.top, width, height, SWP_NOACTIVATE | flags);
    if (moved) repaintFootprint(parent, previous);
    InvalidateRect(window, nullptr, FALSE);
}

} // namespace detail

inline HWND create(HWND parent) {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW definition{};
    definition.cbSize = sizeof(definition);
    definition.lpfnWndProc = detail::procedure;
    definition.hInstance = instance;
    definition.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    definition.lpszClassName = detail::WindowClass;
    if (!RegisterClassExW(&definition) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    return CreateWindowExW(0, detail::WindowClass, L"正在执行 Cherry-pick", WS_CHILD | WS_CLIPSIBLINGS,
                           0, 0, 0, 0, parent, nullptr, instance, nullptr);
}

inline void show(HWND overlay, const RECT& bounds, const theme::Palette& palette, UINT dpi, bool demo) {
    if (auto* state = detail::view(overlay)) {
        state->demo = demo;
        SetWindowTextW(overlay, state->title());
        detail::place(overlay, bounds, palette, dpi, SWP_SHOWWINDOW);
        state->refreshAnimation(overlay);
        UpdateWindow(overlay);
    }
}

inline void layout(HWND overlay, const RECT& bounds, const theme::Palette& palette, UINT dpi) {
    detail::place(overlay, bounds, palette, dpi, 0);
    if (auto* state = detail::view(overlay); state && !state->animating && IsWindowVisible(overlay)) {
        state->refreshAnimation(overlay);
    }
}

inline void hide(HWND overlay) {
    if (!(GetWindowLongPtrW(overlay, GWL_STYLE) & WS_VISIBLE)) return;
    if (auto* state = detail::view(overlay)) state->stopAnimation(overlay);
    const HWND parent = GetParent(overlay);
    RECT exposed{};
    const bool repaint = detail::parentFootprint(overlay, parent, exposed);
    ShowWindow(overlay, SW_HIDE);
    if (repaint) detail::repaintFootprint(parent, exposed);
}

} // namespace execution_overlay
