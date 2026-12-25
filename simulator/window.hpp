// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "client.hpp"
#include "drawing.hpp"
#include "server.hpp"
#include <future>

namespace simulator
{
enum control {
    toggle = 100,
    tcp,
    rtu,
    endpoint,
    port,
    unit,
    normal,
    busy,
    silent,
    holding = 120,
    inputs,
    coils,
    discrete,
    grid,
    offset,
    value,
    apply,
    demo,
    reset,
    traffic = 140,
    clear,
    copy,
    run,
    output
};

struct window {
    HWND handle{};
    ui::metrics fonts;
    server model;
    settings config;
    bool running = false, serial = false, animate = false, dirty = false;
    area table = area::holding;
    behavior mode = behavior::normal;
    status stats;
    std::deque<entry> history;
    std::future<client_result> pending;
    ui::color message_color = ui::muted;
    int width{}, height{}, split{};

    HWND item(int id) const
    {
        return GetDlgItem(handle, id);
    }

    void create();
    void layout();
    void paint(HDC dc);
    void draw(const DRAWITEMSTRUCT &item);
    void command(int id, int notification);
    void update();
    void switch_server();
    void select(int index);
    void message(const std::wstring &text, ui::color color = ui::muted);
    void sync_value();
    void refresh();
    int selected() const;
    std::wstring command_line() const;
    LRESULT dispatch(UINT msg, WPARAM wp, LPARAM lp);
};

inline std::wstring wide(const std::string &text)
{
    return {text.begin(), text.end()};
}

inline std::wstring read_text(HWND item)
{
    wchar_t text[256]{};
    GetWindowTextW(item, text, std::size(text));
    return text;
}
} // namespace simulator
