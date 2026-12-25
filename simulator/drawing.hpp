// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <string_view>
#include <windows.h>

namespace ui
{
using color = COLORREF;
constexpr color ink = RGB(21, 36, 55), muted = RGB(81, 99, 122),
                paper = RGB(255, 255, 255), canvas = RGB(242, 246, 249),
                line = RGB(217, 225, 233), border = RGB(188, 201, 214),
                teal = RGB(0, 110, 101), mint = RGB(220, 246, 239),
                lime = RGB(105, 239, 199), blue = RGB(37, 87, 172),
                rust = RGB(177, 57, 30), peach = RGB(255, 237, 229),
                steel = RGB(174, 194, 215), light = RGB(248, 250, 252);

struct metrics {
    int dpi = 96;
    HFONT body{}, label{}, heading{}, title{}, mono{}, small{}, value{};

    int px(int dip) const
    {
        return MulDiv(dip, dpi, 96);
    }

    int dip(int pixels) const
    {
        return MulDiv(pixels, 96, dpi);
    }

    void reset(int resolution)
    {
        clear();
        dpi = resolution;
        auto font = [&](int size, int weight, const wchar_t *face = L"Segoe UI") {
            return CreateFontW(-px(size),
                               0,
                               0,
                               0,
                               weight,
                               FALSE,
                               FALSE,
                               FALSE,
                               DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY,
                               DEFAULT_PITCH,
                               face);
        };
        body = font(14, FW_NORMAL);
        label = font(13, FW_SEMIBOLD);
        heading = font(17, FW_SEMIBOLD);
        title = font(21, FW_SEMIBOLD);
        mono = font(15, FW_NORMAL, L"Consolas");
        small = font(13, FW_NORMAL, L"Consolas");
        value = font(16, FW_BOLD, L"Consolas");
    }

    void clear()
    {
        for (auto handle : {body, label, heading, title, mono, small, value})
            if (handle)
                DeleteObject(handle);
    }

    ~metrics()
    {
        clear();
    }
};

struct painter {
    HDC dc;
    const metrics &m;

    RECT rect(int x, int y, int w, int h) const
    {
        return {m.px(x), m.px(y), m.px(x + w), m.px(y + h)};
    }

    void box(int x, int y, int w, int h, color fill, color stroke, int radius) const
    {
        RECT r = rect(x, y, w, h);
        const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
        const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        SetDCPenColor(dc, stroke);
        SetDCBrushColor(dc, fill);
        RoundRect(
            dc, r.left, r.top, r.right, r.bottom, m.px(radius * 2), m.px(radius * 2));
        SelectObject(dc, brush);
        SelectObject(dc, pen);
    }

    void fill(int x, int y, int w, int h, color c) const
    {
        RECT r = rect(x, y, w, h);
        SetDCBrushColor(dc, c);
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    void text(int x,
              int y,
              int w,
              int h,
              std::wstring_view value,
              HFONT font,
              color c = ink,
              unsigned align = DT_LEFT) const
    {
        RECT r = rect(x, y, w, h);
        const auto old = SelectObject(dc, font);
        SetTextColor(dc, c);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc,
                  value.data(),
                  static_cast<int>(value.size()),
                  &r,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | align);
        SelectObject(dc, old);
    }

    void logo(int x, int y) const
    {
        box(x, y, 34, 34, lime, lime, 8);
        POINT wave[] = {
            {5,  18},
            {11, 18},
            {14, 9 },
            {20, 25},
            {23, 16},
            {29, 16}
        };
        for (auto &point : wave) {
            point.x = m.px(x + point.x);
            point.y = m.px(y + point.y);
        }
        HPEN pen = CreatePen(PS_SOLID, m.px(2), ink);
        auto old = SelectObject(dc, pen);
        Polyline(dc, wave, std::size(wave));
        SelectObject(dc, old);
        DeleteObject(pen);
    }
};
} // namespace ui
