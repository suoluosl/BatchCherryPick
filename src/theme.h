#pragma once

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>

namespace theme {

struct Palette {
    COLORREF canvas;
    COLORREF pane;
    COLORREF field;
    COLORREF raised;
    COLORREF line;
    COLORREF ink;
    COLORREF muted;
    COLORREF accent;
    COLORREF action;
    COLORREF pressed;
    COLORREF selected;
    COLORREF disabled;
    COLORREF actionText;
    COLORREF rail;
    COLORREF toolbar;
};

inline Palette colors(bool dark, bool highContrast) {
    if (highContrast) {
        const COLORREF window = GetSysColor(COLOR_WINDOW);
        const COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
        const COLORREF highlight = GetSysColor(COLOR_HIGHLIGHT);
        return {
            window, window, window, GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_WINDOWFRAME),
            text, text, GetSysColor(COLOR_HOTLIGHT), highlight, highlight, highlight,
            GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_HIGHLIGHTTEXT), window, window
        };
    }
    if (dark) {
        return {
            RGB(32, 35, 41), RGB(36, 39, 45), RGB(42, 45, 52), RGB(48, 51, 58),
            RGB(58, 63, 72), RGB(242, 243, 246), RGB(170, 177, 190), RGB(138, 186, 255),
            RGB(168, 202, 255), RGB(145, 185, 246), RGB(43, 58, 80), RGB(38, 41, 48),
            RGB(21, 38, 61), RGB(32, 35, 40), RGB(42, 44, 51)
        };
    }
    return {
        RGB(245, 246, 249), RGB(255, 255, 255), RGB(249, 250, 252), RGB(236, 239, 245),
        RGB(216, 221, 230), RGB(29, 36, 49), RGB(83, 94, 113), RGB(32, 86, 169),
        RGB(38, 96, 188), RGB(22, 74, 158), RGB(222, 234, 253), RGB(243, 245, 248),
        RGB(255, 255, 255), RGB(246, 247, 250), RGB(245, 247, 251)
    };
}

inline void applyCaption(HWND window, const Palette& palette, bool dark, bool highContrast) {
    const BOOL immersive = dark && !highContrast;
    const COLORREF background = immersive ? palette.toolbar : DWMWA_COLOR_DEFAULT;
    const COLORREF text = immersive ? palette.ink : DWMWA_COLOR_DEFAULT;
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
    // Explicit caption colors take effect on Windows 11 even when the system is in Light mode.
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &background, sizeof(background));
    DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

inline HIMAGELIST makeCheckboxImages(HWND window, int size, const Palette& palette) {
    if (size < 8) {
        return nullptr;
    }

    const HDC display = GetDC(window);
    if (!display) {
        return nullptr;
    }
    const HDC tiles = CreateCompatibleDC(display);
    const HDC masks = CreateCompatibleDC(display);
    const HBITMAP bitmap = CreateCompatibleBitmap(display, size * 2, size);
    const HBITMAP mask = CreateBitmap(size * 2, size, 1, 1, nullptr);
    ReleaseDC(window, display);

    HIMAGELIST images = nullptr;
    if (tiles && masks && bitmap && mask) {
        const auto previousBitmap = SelectObject(tiles, bitmap);
        const auto previousMask = SelectObject(masks, mask);
        SelectObject(tiles, GetStockObject(DC_BRUSH));
        SelectObject(tiles, GetStockObject(DC_PEN));
        const RECT surface{0, 0, size * 2, size};
        FillRect(tiles, &surface, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        FillRect(masks, &surface, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        SelectObject(masks, GetStockObject(BLACK_BRUSH));
        SelectObject(masks, GetStockObject(BLACK_PEN));

        const int pad = size / 8;
        const int side = size - pad * 2;
        const int corner = size / 4;
        SetDCBrushColor(tiles, palette.field);
        SetDCPenColor(tiles, palette.muted);
        RoundRect(tiles, pad, pad, pad + side, pad + side, corner, corner);
        RoundRect(masks, pad, pad, pad + side, pad + side, corner, corner);

        const int left = size + pad;
        SetDCBrushColor(tiles, palette.action);
        SetDCPenColor(tiles, palette.accent);
        RoundRect(tiles, left, pad, left + side, pad + side, corner, corner);
        RoundRect(masks, left, pad, left + side, pad + side, corner, corner);

        const int stroke = size / 12 + 1;
        const POINT mark[] = {
            {left + side / 5, pad + side / 2},
            {left + side / 5 + stroke, pad + side / 2 - stroke},
            {left + side * 2 / 5, pad + side * 3 / 5},
            {left + side * 3 / 4, pad + side / 4},
            {left + side * 3 / 4 + stroke, pad + side / 4 + stroke},
            {left + side * 2 / 5, pad + side * 3 / 5 + stroke}
        };
        SetDCBrushColor(tiles, palette.actionText);
        SetDCPenColor(tiles, palette.actionText);
        Polygon(tiles, mark, ARRAYSIZE(mark));
        SelectObject(tiles, previousBitmap);
        SelectObject(masks, previousMask);

        // Image slots 0 and 1 map to the control's one-based unchecked and checked states.
        images = ImageList_Create(size, size, ILC_COLOR24 | ILC_MASK, 2, 0);
        if (images && ImageList_Add(images, bitmap, mask) < 0) {
            ImageList_Destroy(images);
            images = nullptr;
        }
    }
    if (bitmap) {
        DeleteObject(bitmap);
    }
    if (mask) {
        DeleteObject(mask);
    }
    if (tiles) {
        DeleteDC(tiles);
    }
    if (masks) {
        DeleteDC(masks);
    }
    return images;
}

} // namespace theme
