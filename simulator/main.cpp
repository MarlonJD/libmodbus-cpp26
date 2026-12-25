// SPDX-License-Identifier: LGPL-2.1-or-later
#include "window.hpp"
#include <algorithm>
#include <cstring>
#include <format>
#include <optional>

namespace simulator
{
using namespace std::chrono_literals;

static std::optional<int> number(HWND edit, int min, int max)
{
    auto text = read_text(edit);
    if (text.empty())
        return {};
    int value = 0;
    for (wchar_t c : text) {
        if (c < '0' || c > '9')
            return {};
        value = value * 10 + (c - '0');
        if (value > max)
            return {};
    }
    return value >= min ? std::optional{value} : std::nullopt;
}

void window::create()
{
    auto child = [&](int id, const wchar_t *type, const wchar_t *text, DWORD style) {
        if (!CreateWindowExW(0,
                             type,
                             text,
                             WS_CHILD | WS_VISIBLE | style,
                             0,
                             0,
                             1,
                             1,
                             handle,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                             GetModuleHandle(nullptr),
                             nullptr))
            throw std::runtime_error("Failed to create a control.");
    };
    auto button = [&](int id, const wchar_t *text) {
        child(id, L"BUTTON", text, WS_TABSTOP | BS_OWNERDRAW);
    };
    auto edit = [&](int id, const wchar_t *text, int limit) {
        child(id,
              L"EDIT",
              text,
              WS_TABSTOP | ES_AUTOHSCROLL | (id == endpoint ? 0 : ES_NUMBER));
        SendMessageW(item(id), EM_SETLIMITTEXT, limit, 0);
    };
    button(toggle, L"Start server");
    button(tcp, L"TCP");
    button(rtu, L"RTU");
    edit(endpoint, L"127.0.0.1", 15);
    edit(port, L"1502", 7);
    edit(unit, L"1", 3);
    button(normal, L"Normal");
    button(busy, L"Busy");
    button(silent, L"No reply");
    button(demo, L"Animate off");
    button(reset, L"Reset values");
    button(holding, L"Holding registers");
    button(inputs, L"Input registers");
    button(coils, L"Coils");
    button(discrete, L"Discrete inputs");
    constexpr DWORD list =
        WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_NODATA | LBS_NOINTEGRALHEIGHT;
    child(grid, L"LISTBOX", L"Data map", list | WS_TABSTOP | LBS_NOTIFY);
    edit(offset, L"0", 4);
    edit(value, L"42", 5);
    button(apply, L"Set value");
    button(clear, L"Clear");
    child(traffic, L"LISTBOX", L"Traffic", list | LBS_NOSEL);
    button(copy, L"Copy command");
    button(run, L"Run client");
    child(output, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS);
    fonts.reset(GetDpiForWindow(handle));
    layout();
    SendMessageW(item(grid), LB_SETCOUNT, capacity, 0);
    select(0);
    SendMessageW(item(grid), LB_SETTOPINDEX, 0, 0);
    switch_server();
    SetTimer(handle, 1, 100, nullptr);
}

int window::selected() const
{
    return static_cast<int>(SendMessageW(item(grid), LB_GETCURSEL, 0, 0));
}

void window::sync_value()
{
    const int index = selected();
    if (index < 0 || dirty || GetFocus() == item(value))
        return;
    auto text = std::to_wstring(model.get(table, index));
    if (read_text(item(value)) != text) {
        SetWindowTextW(item(value), text.c_str());
        dirty = false;
    }
}

void window::select(int index)
{
    if (index >= 0 && index < capacity) {
        if (selected() != index)
            SendMessageW(item(grid), LB_SETCURSEL, index, 0);
        if (number(item(offset), 0, capacity - 1) != index)
            SetWindowTextW(item(offset), std::to_wstring(index).c_str());
        dirty = false;
        sync_value();
    }
    refresh();
}

void window::message(const std::wstring &text, ui::color color)
{
    message_color = color;
    SetWindowTextW(item(output), text.c_str());
}

std::wstring window::command_line() const
{
    if (!running)
        return L"Start the server to test a holding register.";
    if (selected() < 0)
        return L"Select an offset between 0 and 4095.";
    const auto address = table == area::holding ? selected() : 0;
    auto host = config.endpoint == "0.0.0.0" ? "127.0.0.1" : config.endpoint;
    return std::format(L".\\modbus-read.exe {} {} {} {} {}",
                       serial ? L"rtu" : L"tcp",
                       serial ? L"COMx" : wide(host),
                       config.port_or_baud,
                       config.unit,
                       address);
}

void window::refresh()
{
    const bool ready = running && selected() >= 0;
    EnableWindow(item(copy), ready);
    EnableWindow(item(run), ready && !serial && !pending.valid());
    InvalidateRect(handle, nullptr, FALSE);
    InvalidateRect(item(grid), nullptr, FALSE);
    for (int id :
         {tcp, rtu, normal, busy, silent, holding, inputs, coils, discrete, demo, toggle})
        InvalidateRect(item(id), nullptr, FALSE);
}

void window::switch_server()
{
    if (running) {
        model.stop();
        running = false;
        message(L"Server stopped. You can now change the connection settings.");
    } else {
        auto address = read_text(item(endpoint));
        auto parameter = number(item(port), 1, serial ? 4000000 : 65535);
        auto id = number(item(unit), serial ? 1 : 0, serial ? 247 : 255);
        if (!parameter || !id || (*id > 247 && *id != MODBUS_TCP_SLAVE)) {
            message(
                serial ? L"Enter a baud rate from 1 to 4000000 and a unit from 1 to 247."
                       : L"Enter a port from 1 to 65535 and a unit from 0 to 247 or 255.",
                ui::rust);
            return;
        }
        if (serial) {
            if (address.size() < 4 || _wcsnicmp(address.c_str(), L"COM", 3) ||
                address[3] == L'0' ||
                address.find_first_not_of(L"0123456789", 3) != std::wstring::npos) {
                message(L"Enter a COM port such as COM3.", ui::rust);
                return;
            }
        } else if (address.empty() ||
                   address.find_first_not_of(L"0123456789.") != std::wstring::npos) {
            message(L"Enter a numeric IPv4 address.", ui::rust);
            return;
        }
        config = {serial, std::string(address.begin(), address.end()), *parameter, *id};
        try {
            model.start(config);
            running = true;
            message(serial ? L"Replace COMx with the other end of the serial pair. "
                             L"Framing is 8N1."
                           : L"Run the bundled client to read the selected holding "
                             L"register. Other tables use offset 0.");
        } catch (const std::exception &error) {
            message(L"Cannot start server. " + wide(error.what()) +
                        L". Check the address and port.",
                    ui::rust);
        }
    }
    SetWindowTextW(item(toggle), running ? L"Stop server" : L"Start server");
    for (int id : {endpoint, port, unit})
        SendMessageW(item(id), EM_SETREADONLY, running, 0);
    EnableWindow(item(tcp), !running);
    EnableWindow(item(rtu), !running);
    refresh();
}

static bool copy_text(HWND owner, const std::wstring &text)
{
    if (!OpenClipboard(owner))
        return false;
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL storage = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool copied = false;
    if (storage) {
        if (void *target = GlobalLock(storage)) {
            std::memcpy(target, text.c_str(), bytes);
            GlobalUnlock(storage);
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, storage);
        }
        if (!copied)
            GlobalFree(storage);
    }
    CloseClipboard();
    return copied;
}

void window::command(int id, int notification)
{
    if (notification == EN_SETFOCUS || notification == EN_KILLFOCUS) {
        InvalidateRect(handle, nullptr, FALSE);
        if (id == value && notification == EN_KILLFOCUS)
            sync_value();
    } else if (id == value && notification == EN_CHANGE) {
        dirty = true;
    } else if (id == offset && notification == EN_CHANGE) {
        auto index = number(item(offset), 0, capacity - 1);
        if (index)
            select(*index);
        else {
            SendMessageW(item(grid), LB_SETCURSEL, -1, 0);
            refresh();
        }
    } else if (id == grid && notification == LBN_SELCHANGE) {
        select(selected());
    } else if (notification == BN_CLICKED) {
        switch (id) {
        case toggle:
            switch_server();
            break;
        case tcp:
        case rtu:
            if (!running && serial != (id == rtu)) {
                serial = id == rtu;
                SetWindowTextW(item(endpoint), serial ? L"COM3" : L"127.0.0.1");
                SetWindowTextW(item(port), serial ? L"9600" : L"1502");
                layout();
            }
            break;
        case normal:
        case busy:
        case silent:
            mode = static_cast<behavior>(id - normal);
            model.set_behavior(mode);
            message(id == normal ? L"Normal replies enabled."
                    : id == busy
                        ? L"Requests will receive a server busy exception (0x06)."
                        : L"Requests will be dropped. The client will time out.");
            refresh();
            break;
        case holding:
        case inputs:
        case coils:
        case discrete:
            table = static_cast<area>(id - holding);
            select(std::max(0, selected()));
            break;
        case apply: {
            const bool bit = table == area::coils || table == area::discrete;
            auto next = number(item(value), 0, bit ? 1 : 65535);
            if (selected() < 0 || !next) {
                message(
                    bit ? L"Use an offset from 0 to 4095 and a value of 0 or 1."
                        : L"Use an offset from 0 to 4095 and a value from 0 to 65535.",
                    ui::rust);
                break;
            }
            model.set(table, selected(), *next);
            dirty = false;
            message(L"Value applied to the data map.", ui::teal);
            refresh();
            break;
        }
        case demo:
            animate = !animate;
            if (animate)
                SetTimer(handle, 2, 1000, nullptr);
            else
                KillTimer(handle, 2);
            SetWindowTextW(item(demo), animate ? L"Animate on" : L"Animate off");
            message(animate ? L"Each second, holding register 0 increases by one and "
                              L"discrete input 0 flips."
                            : L"Automatic changes paused.");
            refresh();
            break;
        case reset:
            if (animate)
                command(demo, BN_CLICKED);
            model.reset();
            select(0);
            message(L"All four tables restored to the demo values.");
            break;
        case clear:
            model.clear();
            history.clear();
            SendMessageW(item(traffic), LB_SETCOUNT, 0, 0);
            update();
            break;
        case copy:
            if (running)
                message(copy_text(handle, command_line()) ? L"Command copied."
                                                          : L"Clipboard unavailable.");
            break;
        case run:
            if (running && !serial && !pending.valid() && selected() >= 0) {
                pending = std::async(std::launch::async, run_client, command_line());
                SetWindowTextW(item(run), L"Reading...");
                message(L"Waiting for modbus-read.exe...");
                EnableWindow(item(toggle), FALSE);
                refresh();
            }
            break;
        }
    }
}

void window::update()
{
    if (pending.valid() && pending.wait_for(0s) == std::future_status::ready) {
        auto result = pending.get();
        SetWindowTextW(item(run), L"Run client");
        EnableWindow(item(toggle), TRUE);
        message(result.text, result.ok ? ui::teal : ui::rust);
        refresh();
    }
    auto next = model.poll();
    if (next.failed && running) {
        switch_server();
        message(L"Connection lost. Check the traffic log before restarting.", ui::rust);
    }
    const bool changes = !next.events.empty();
    if (changes) {
        for (auto &event : next.events) {
            history.push_front(std::move(event));
            if (history.size() > history_size)
                history.pop_back();
        }
        auto list = item(traffic);
        auto first = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
        SendMessageW(list, LB_SETCOUNT, history.size(), 0);
        if (first > 0)
            SendMessageW(list,
                         LB_SETTOPINDEX,
                         std::min<size_t>(first + next.events.size(), history.size() - 1),
                         0);
        InvalidateRect(list, nullptr, FALSE);
        InvalidateRect(item(grid), nullptr, FALSE);
        sync_value();
    }
    const bool counts = stats.clients != next.clients ||
                        stats.requests != next.requests || stats.errors != next.errors;
    stats = std::move(next);
    if (counts)
        InvalidateRect(handle, nullptr, FALSE);
}

LRESULT window::dispatch(UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        create();
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && item(output))
            layout();
        return 0;
    case WM_GETMINMAXINFO: {
        auto *bounds = reinterpret_cast<MINMAXINFO *>(lp);
        bounds->ptMinTrackSize = {fonts.px(948), fonts.px(613)};
        return 0;
    }
    case WM_DPICHANGED: {
        fonts.reset(HIWORD(wp));
        RECT rect = *reinterpret_cast<RECT *>(lp);
        SetWindowPos(handle,
                     nullptr,
                     rect.left,
                     rect.top,
                     rect.right - rect.left,
                     rect.bottom - rect.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_COMMAND:
        command(LOWORD(wp), HIWORD(wp));
        return 0;
    case WM_TIMER:
        if (wp == 1)
            update();
        if (wp == 2 && animate) {
            model.tick();
            sync_value();
            InvalidateRect(item(grid), nullptr, FALSE);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PRINTCLIENT:
        paint(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(handle, &ps);
        RECT bounds;
        GetClientRect(handle, &bounds);
        auto memory = CreateCompatibleDC(dc);
        auto bitmap = CreateCompatibleBitmap(dc, bounds.right, bounds.bottom);
        auto saved = SelectObject(memory, bitmap);
        paint(memory);
        BitBlt(dc, 0, 0, bounds.right, bounds.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, saved);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(handle, &ps);
        return 0;
    }
    case WM_MEASUREITEM:
        reinterpret_cast<MEASUREITEMSTRUCT *>(lp)->itemHeight = fonts.px(32);
        return TRUE;
    case WM_DRAWITEM:
        draw(*reinterpret_cast<DRAWITEMSTRUCT *>(lp));
        return TRUE;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wp);
        SetTextColor(
            dc, reinterpret_cast<HWND>(lp) == item(output) ? message_color : ui::ink);
        SetBkColor(dc, ui::paper);
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(handle, msg, wp, lp);
}

static LRESULT CALLBACK route(HWND handle, UINT msg, WPARAM wp, LPARAM lp)
{
    auto *app = reinterpret_cast<window *>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        app =
            static_cast<window *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
        app->handle = handle;
        SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    if (!app)
        return DefWindowProcW(handle, msg, wp, lp);
    try {
        return app->dispatch(msg, wp, lp);
    } catch (const std::exception &error) {
        if (msg == WM_CREATE)
            return -1;
        app->message(wide(error.what()), ui::rust);
        return 0;
    }
}
} // namespace simulator

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    simulator::window app;
    WNDCLASSW wc{};
    wc.lpfnWndProc = simulator::route;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(instance, MAKEINTRESOURCE(1));
    wc.lpszClassName = L"ModbusSimulator";
    if (!RegisterClassW(&wc))
        return 1;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int dpi = GetDpiForSystem();
    const int width = std::min<int>(work.right - work.left, MulDiv(1100, dpi, 96));
    const int height = std::min<int>(work.bottom - work.top, MulDiv(798, dpi, 96));
    auto hwnd = CreateWindowExW(0,
                                wc.lpszClassName,
                                L"Modbus Simulator",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                (work.left + work.right - width) / 2,
                                (work.top + work.bottom - height) / 2,
                                width,
                                height,
                                nullptr,
                                nullptr,
                                instance,
                                &app);
    if (!hwnd)
        return 1;
    ShowWindow(hwnd, show);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
            if (msg.hwnd == app.item(simulator::value)) {
                app.command(simulator::apply, BN_CLICKED);
                continue;
            }
            if (msg.hwnd == app.item(simulator::offset)) {
                SetFocus(app.item(simulator::value));
                SendMessageW(app.item(simulator::value), EM_SETSEL, 0, -1);
                continue;
            }
            if (IsWindowEnabled(msg.hwnd) &&
                (GetWindowLongW(msg.hwnd, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW) {
                SendMessageW(msg.hwnd, BM_CLICK, 0, 0);
                continue;
            }
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}
