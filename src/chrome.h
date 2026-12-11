#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>

namespace chrome {

enum class Icon {
    Fork, Folder, Branch, Layers, Search, Bookmark, Plus, Close, ArrowRight,
    Sun, Moon, Settings, Clear, Copy, Chevron, ChevronUp, More
};

inline void drawSurface(HDC dc, RECT bounds, int radiusPx, COLORREF background,
                        COLORREF border = CLR_INVALID) {
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) {
        return;
    }

    const int saved = SaveDC(dc);
    if (!saved) {
        return;
    }
    const HBRUSH fill = CreateSolidBrush(background);
    const HPEN outline = border == CLR_INVALID ? nullptr : CreatePen(PS_SOLID, 1, border);
    if (fill) {
        IntersectClipRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
        SelectObject(dc, fill);
        SelectObject(dc, outline ? static_cast<HGDIOBJ>(outline) : GetStockObject(NULL_PEN));
        const int radius = std::clamp(radiusPx, 0, std::min(width, height) / 2);
        if (radius > 0) {
            RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, radius * 2, radius * 2);
        } else {
            Rectangle(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
        }
    }
    RestoreDC(dc, saved);
    if (outline) {
        DeleteObject(outline);
    }
    if (fill) {
        DeleteObject(fill);
    }
}

namespace detail {

struct IconCanvas {
    HDC dc;
    int left;
    int top;
    int side;

    int coordinate(LONG value) const { return (value * side + 12) / 24; }

    POINT point(POINT normalized) const {
        return {left + coordinate(normalized.x), top + coordinate(normalized.y)};
    }

    template <std::size_t Count>
    void line(const POINT (&source)[Count]) const {
        std::array<POINT, Count> path{};
        std::transform(std::begin(source), std::end(source), path.begin(),
                       [this](POINT p) { return point(p); });
        Polyline(dc, path.data(), static_cast<int>(path.size()));
    }

    template <std::size_t Count>
    void curve(const POINT (&source)[Count]) const {
        std::array<POINT, Count> path{};
        std::transform(std::begin(source), std::end(source), path.begin(),
                       [this](POINT p) { return point(p); });
        PolyBezier(dc, path.data(), static_cast<DWORD>(path.size()));
    }

    void circle(int x, int y, int radius) const {
        Ellipse(dc, left + coordinate(x - radius), top + coordinate(y - radius),
                left + coordinate(x + radius), top + coordinate(y + radius));
    }
};

} // namespace detail

inline void drawIcon(HDC dc, RECT bounds, Icon icon, COLORREF color) {
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    const int side = std::min(width, height);
    if (side <= 0) {
        return;
    }

    const LOGBRUSH stroke{BS_SOLID, color, 0};
    const HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                                  std::max(1, (side + 4) / 12), &stroke, 0, nullptr);
    if (!pen) {
        return;
    }
    const int saved = SaveDC(dc);
    if (!saved) {
        DeleteObject(pen);
        return;
    }
    IntersectClipRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
    SelectObject(dc, pen);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    const detail::IconCanvas canvas{
        dc, bounds.left + (width - side) / 2, bounds.top + (height - side) / 2, side
    };
    HBRUSH dotBrush = nullptr;

    switch (icon) {
    case Icon::Fork:
        canvas.circle(6, 6, 3);
        canvas.circle(18, 6, 3);
        canvas.circle(12, 19, 3);
        canvas.curve({{6, 9}, {6, 13}, {9, 13}, {12, 13}, {15, 13}, {18, 13}, {18, 9}});
        canvas.line({{12, 13}, {12, 16}});
        break;
    case Icon::Folder:
        canvas.line({{3, 7}, {9, 7}, {11, 9}, {21, 9}, {21, 19}, {3, 19}, {3, 7}});
        break;
    case Icon::Branch:
        canvas.circle(7, 5, 2);
        canvas.circle(7, 19, 2);
        canvas.circle(17, 7, 2);
        canvas.line({{7, 7}, {7, 17}});
        canvas.curve({{7, 14}, {11, 14}, {17, 14}, {17, 9}});
        break;
    case Icon::Layers:
        canvas.line({{3, 8}, {12, 3}, {21, 8}, {12, 13}, {3, 8}});
        canvas.line({{3, 12}, {12, 17}, {21, 12}});
        canvas.line({{3, 16}, {12, 21}, {21, 16}});
        break;
    case Icon::Search:
        canvas.circle(10, 10, 6);
        canvas.line({{14, 14}, {20, 20}});
        break;
    case Icon::Bookmark:
        canvas.line({{7, 4}, {17, 4}, {17, 20}, {12, 16}, {7, 20}, {7, 4}});
        break;
    case Icon::Plus:
        canvas.line({{12, 5}, {12, 19}});
        canvas.line({{5, 12}, {19, 12}});
        break;
    case Icon::Close:
        canvas.line({{6, 6}, {18, 18}});
        canvas.line({{18, 6}, {6, 18}});
        break;
    case Icon::ArrowRight:
        canvas.line({{4, 12}, {19, 12}});
        canvas.line({{13, 6}, {19, 12}, {13, 18}});
        break;
    case Icon::Sun:
        canvas.circle(12, 12, 4);
        canvas.line({{12, 2}, {12, 5}});
        canvas.line({{12, 19}, {12, 22}});
        canvas.line({{2, 12}, {5, 12}});
        canvas.line({{19, 12}, {22, 12}});
        canvas.line({{5, 5}, {7, 7}});
        canvas.line({{17, 17}, {19, 19}});
        canvas.line({{19, 5}, {17, 7}});
        canvas.line({{7, 17}, {5, 19}});
        break;
    case Icon::Moon:
        canvas.curve({{11, 3}, {5, 4}, {2, 10}, {5, 16}, {9, 23}, {19, 21}, {21, 13},
                      {16, 16}, {9, 11}, {11, 3}});
        break;
    case Icon::Settings:
        canvas.line({{10, 3}, {14, 3}, {15, 6}, {17, 7}, {20, 7}, {22, 11}, {20, 13},
                      {20, 15}, {21, 17}, {18, 20}, {15, 19}, {14, 21}, {10, 21},
                      {9, 19}, {6, 20}, {3, 17}, {4, 15}, {4, 13}, {2, 11}, {4, 7},
                      {7, 7}, {9, 6}, {10, 3}});
        canvas.circle(12, 12, 3);
        break;
    case Icon::Clear:
        canvas.line({{4, 7}, {20, 7}});
        canvas.line({{9, 7}, {9, 4}, {15, 4}, {15, 7}});
        canvas.line({{6, 7}, {7, 20}, {17, 20}, {18, 7}});
        canvas.line({{10, 10}, {10, 17}});
        canvas.line({{14, 10}, {14, 17}});
        break;
    case Icon::Copy:
        canvas.line({{8, 8}, {20, 8}, {20, 20}, {8, 20}, {8, 8}});
        canvas.line({{4, 16}, {4, 4}, {16, 4}});
        break;
    case Icon::Chevron:
        canvas.line({{6, 9}, {12, 15}, {18, 9}});
        break;
    case Icon::ChevronUp:
        canvas.line({{6, 15}, {12, 9}, {18, 15}});
        break;
    case Icon::More:
        dotBrush = CreateSolidBrush(color);
        if (dotBrush) {
            SelectObject(dc, dotBrush);
            SelectObject(dc, GetStockObject(NULL_PEN));
        }
        canvas.circle(5, 12, 2);
        canvas.circle(12, 12, 2);
        canvas.circle(19, 12, 2);
        break;
    }

    RestoreDC(dc, saved);
    if (dotBrush) {
        DeleteObject(dotBrush);
    }
    DeleteObject(pen);
}

} // namespace chrome
