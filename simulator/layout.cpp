// SPDX-License-Identifier: LGPL-2.1-or-later
#include "window.hpp"
#include <algorithm>
#include <format>

namespace simulator
{
using namespace ui;
constexpr int panel_top = 166;
constexpr int grid_top = 288;

void window::layout()
{
    RECT bounds;
    GetClientRect(handle, &bounds);
    // Keep the bottom controls reachable on small desktops with high display scaling.
    const int scale = std::min<int>({int(GetDpiForWindow(handle)),
                                     int(bounds.right * 96 / 920),
                                     int(bounds.bottom * 96 / 570)});
    if (scale > 0 && fonts.dpi != scale)
        fonts.reset(scale);
    width = fonts.dip(bounds.right);
    height = fonts.dip(bounds.bottom);
    split = width * 59 / 100;
    int pane = split - 64;
    auto move = [&](int id, int x, int y, int w, int h, HFONT font = nullptr) {
        HWND child = item(id);
        SetWindowPos(child,
                     nullptr,
                     fonts.px(x),
                     fonts.px(y),
                     fonts.px(w),
                     fonts.px(h),
                     SWP_NOACTIVATE | SWP_NOZORDER);
        SendMessageW(
            child, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : fonts.body), TRUE);
    };
    move(toggle, width - 164, 15, 144, 36);
    move(tcp, 20, 101, 70, 32);
    move(rtu, 94, 101, 70, 32);
    move(endpoint, 196, 107, width - 778, 21, fonts.mono);
    move(port, width - 538, 107, 83, 21, fonts.mono);
    move(unit, width - 411, 107, 54, 21, fonts.mono);
    move(normal, width - 313, 101, 98, 32);
    move(busy, width - 211, 101, 82, 32);
    move(silent, width - 125, 101, 105, 32);
    move(demo, split - 232, 178, 95, 30);
    move(reset, split - 129, 178, 101, 30);
    int x = 36;
    for (int id : {holding, inputs, coils, discrete}) {
        int w = id == holding  ? pane * 29 / 100
                : id == inputs ? pane * 27 / 100
                : id == coils  ? pane * 16 / 100
                               : split - 28 - x;
        move(id, x, 220, w - 4, 32);
        x += w;
    }
    // Fit complete rows. In particular, never hide part of a value behind the editor.
    auto rows = [&](int id, int x, int y, int w, int available, int preferred) {
        const int pixels = fonts.px(available);
        const int count =
            std::max(1, (pixels + fonts.px(preferred / 2)) / fonts.px(preferred));
        const int size = std::max(1, pixels / count);
        SendMessageW(item(id), LB_SETITEMHEIGHT, 0, size);
        SetWindowPos(item(id),
                     nullptr,
                     fonts.px(x),
                     fonts.px(y),
                     fonts.px(w),
                     count * size,
                     SWP_NOACTIVATE | SWP_NOZORDER);
    };
    rows(grid, 22, grid_top, split - 36, height - grid_top - 192, 33);
    move(offset, 45, height - 159, 90, 22, fonts.mono);
    move(value, 179, height - 159, split - 370, 22, fonts.mono);
    move(apply, split - 156, height - 166, 124, 34);
    move(clear, width - 104, 178, 68, 30);
    rows(traffic, split + 2, 218, width - split - 24, height - 341, 64);
    move(copy, width - 308, height - 68, 134, 38);
    move(run, width - 162, height - 68, 142, 38);
    move(output, 24, height - 42, width - 350, 26, fonts.body);
    refresh();
}

void window::paint(HDC dc)
{
    painter p{dc, fonts};
    p.fill(0, 0, width + 1, height + 1, canvas);
    p.fill(0, 0, width + 1, 66, ink);
    p.logo(20, 16);
    p.text(67, 0, 205, 65, L"Modbus Simulator", fonts.title, paper);
    p.box(279, 29, 9, 9, running ? lime : steel, running ? lime : steel, 5);
    p.text(297,
           0,
           100,
           66,
           running ? L"Running" : L"Stopped",
           fonts.body,
           running ? lime : steel);
    auto counter = [&](int x, const wchar_t *label, unsigned long long n, color c) {
        p.text(x, 9, 105, 22, label, fonts.label, steel);
        p.text(x, 30, 105, 26, std::to_wstring(n), fonts.value, c);
    };
    if (!serial)
        counter(width - 514, L"Clients", stats.clients, paper);
    counter(width - 411, L"Requests", stats.requests, paper);
    counter(
        width - 291, L"Errors", stats.errors, stats.errors ? RGB(255, 172, 141) : paper);

    p.fill(0, 66, width + 1, 82, paper);
    p.fill(0, 148, width + 1, 1, line);
    p.text(20, 73, 155, 24, L"Protocol", fonts.label, muted);
    auto field = [&](int id, int x, int w, const wchar_t *label) {
        p.text(x, 73, w, 24, label, fonts.label, muted);
        p.box(x,
              100,
              w,
              34,
              paper,
              GetFocus() == item(id) ? teal
              : running              ? line
                                     : border,
              5);
    };
    field(endpoint, 185, width - 756, serial ? L"Serial port  /  8N1" : L"Bind address");
    field(port, width - 549, 105, serial ? L"Baud rate" : L"TCP port");
    field(unit, width - 422, 76, L"Unit ID");
    p.text(width - 313, 73, 200, 24, L"Response", fonts.label, muted);

    p.box(20, panel_top, split - 32, height - panel_top - 116, paper, line, 9);
    p.box(split, panel_top, width - split - 20, height - panel_top - 116, paper, line, 9);
    p.text(37, 176, 160, 32, L"Data map", fonts.heading);
    p.text(split + 17, 176, 200, 32, L"Traffic log", fonts.heading);
    p.fill(split + 1, 216, width - split - 22, 1, line);

    p.fill(21, grid_top - 27, split - 34, 27, light);
    int col = (split - 58) / 4;
    int x = 40;
    for (auto label : {L"OFFSET", L"REFERENCE", L"VALUE", L"HEX"}) {
        p.text(x, grid_top - 27, col, 27, label, fonts.label, muted);
        x += col;
    }
    p.fill(21, height - 192, split - 34, 1, line);
    p.text(36, height - 189, 131, 22, L"Offset (0–4095)", fonts.label, muted);
    p.text(168,
           height - 189,
           split - 334,
           22,
           table == area::coils || table == area::discrete ? L"Value (0 or 1)"
                                                           : L"Value (0–65535)",
           fonts.label,
           muted);
    p.box(
        35, height - 166, 110, 34, paper, GetFocus() == item(offset) ? teal : border, 5);
    p.box(168,
          height - 166,
          split - 348,
          34,
          paper,
          GetFocus() == item(value) ? teal : border,
          5);

    p.fill(0, height - 98, width + 1, 1, line);
    p.fill(0, height - 97, width + 1, 98, paper);
    p.text(24, height - 79, width - 350, 29, command_line(), fonts.mono, ink);
}

void window::draw(const DRAWITEMSTRUCT &it)
{
    painter p{it.hDC, fonts};
    int id = static_cast<int>(it.CtlID);
    int w = fonts.dip(it.rcItem.right - it.rcItem.left);
    int h = fonts.dip(it.rcItem.bottom - it.rcItem.top);
    int y = fonts.dip(it.rcItem.top);
    if (it.CtlType == ODT_LISTBOX) {
        const bool active = (it.itemState & ODS_SELECTED) && id == grid;
        p.fill(0, y, w + 1, h + 1, active ? mint : paper);
        if (it.itemID == UINT(-1))
            return;
        p.fill(14, y + h - 1, w - 26, 1, line);
        if (id == grid && it.itemID < capacity) {
            const int index = static_cast<int>(it.itemID);
            const int number = model.get(table, index);
            const int reference[] = {40001, 30001, 1, 10001};
            const int col = (split - 58) / 4;
            if (active)
                p.fill(0, y, 3, h, teal);
            p.text(
                18, y, col, h, std::to_wstring(index), fonts.mono, active ? teal : muted);
            p.text(18 + col,
                   y,
                   col,
                   h,
                   std::format(L"{:05}", reference[static_cast<int>(table)] + index),
                   fonts.mono);
            p.text(18 + 2 * col,
                   y,
                   col,
                   h,
                   std::to_wstring(number),
                   fonts.value,
                   number ? teal : ink);
            p.text(18 + 3 * col,
                   y,
                   col - 10,
                   h,
                   std::format(L"0x{:04X}", number),
                   fonts.mono,
                   muted);
        } else if (id == traffic && it.itemID < history.size()) {
            auto &event = history[it.itemID];
            auto accent = event.type == kind::read      ? blue
                          : event.type == kind::write   ? teal
                          : event.type == kind::warning ? rust
                                                        : muted;
            y += (h - 59) / 2;
            p.box(15, y + 17, 7, 7, accent, accent, 4);
            p.text(30, y + 6, w - 112, 25, wide(event.title), fonts.label, accent);
            p.text(w - 80, y + 7, 65, 22, wide(event.time), fonts.small, muted, DT_RIGHT);
            p.text(30, y + 29, w - 38, 24, wide(event.detail), fonts.label, muted);
        }
        return;
    }
    const bool pressed = it.itemState & ODS_SELECTED;
    const bool disabled = it.itemState & ODS_DISABLED;
    const bool tab = id >= holding && id <= discrete;
    const bool active =
        id == (serial ? rtu : tcp) || id == normal + static_cast<int>(mode) ||
        id == holding + static_cast<int>(table) || (id == demo && animate);
    const bool primary = id == run || id == apply;
    color bg = paper, fg = muted, outline = border;
    if (active) {
        bool failure = id == silent || id == busy;
        bg = failure ? peach : mint;
        fg = failure ? rust : teal;
        outline = fg;
    } else if (primary) {
        bg = outline = teal;
        fg = paper;
    } else if (id == toggle) {
        bg = running ? RGB(44, 63, 85) : lime;
        outline = running ? RGB(94, 116, 138) : lime;
        fg = running ? paper : ink;
    } else if (tab || id == clear) {
        bg = outline = canvas;
    }
    if (disabled && !active) {
        fg = RGB(124, 140, 157);
        bg = outline = canvas;
    }
    if (pressed) {
        bg = teal;
        fg = paper;
    }
    p.fill(0, 0, w + 1, h + 1, id == toggle ? ink : paper);
    p.box(0, 0, w, h, bg, outline, 6);
    p.text(3, 0, w - 6, h, read_text(it.hwndItem), fonts.label, fg, DT_CENTER);
    if ((it.itemState & ODS_FOCUS) && !(it.itemState & ODS_NOFOCUSRECT)) {
        auto r = p.rect(4, 4, w - 8, h - 8);
        DrawFocusRect(it.hDC, &r);
    }
}
} // namespace simulator
