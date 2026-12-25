// SPDX-License-Identifier: LGPL-2.1-or-later
#include "server.hpp"
#include <algorithm>
#include <format>
#include <optional>
#include <vector>
#include <windows.h>
#include <winsock2.h>

namespace simulator
{
using namespace std::chrono_literals;

server::server()
{
    reset();
}

void server::reset()
{
    std::lock_guard lock(mutex_);
    std::ranges::fill(data_.holding_registers(), 0);
    std::ranges::fill(data_.input_registers(), 0);
    std::ranges::fill(data_.coils(), 0);
    std::ranges::fill(data_.discrete_inputs(), 0);
    data_.holding_registers()[0] = 42;
    data_.holding_registers()[1] = 100;
    data_.holding_registers()[2] = 1500;
    data_.input_registers()[0] = 235;
    data_.coils()[0] = 1;
    data_.discrete_inputs()[0] = 1;
    record(kind::info, "Demo values loaded", "Holding register 0 = 42");
}

void server::set_behavior(behavior mode)
{
    std::lock_guard lock(mutex_);
    mode_ = mode;
}

void server::tick()
{
    std::lock_guard lock(mutex_);
    ++data_.holding_registers()[0];
    data_.discrete_inputs()[0] ^= 1;
}

void server::set(area table, int address, int value)
{
    std::lock_guard lock(mutex_);
    if (address < 0 || address >= capacity || value < 0 ||
        value > (table == area::coils || table == area::discrete ? 1 : 65535))
        throw std::invalid_argument("Invalid address or value");
    const char *name;
    switch (table) {
    case area::holding:
        data_.holding_registers()[address] = value;
        name = "Holding register";
        break;
    case area::inputs:
        data_.input_registers()[address] = value;
        name = "Input register";
        break;
    case area::coils:
        data_.coils()[address] = value;
        name = "Coil";
        break;
    case area::discrete:
        data_.discrete_inputs()[address] = value;
        name = "Discrete input";
        break;
    }
    record(kind::info, "Manual edit", std::format("{} {} = {}", name, address, value));
}

int server::get(area table, int address)
{
    std::lock_guard lock(mutex_);
    switch (table) {
    case area::holding:
        return data_.holding_registers().at(address);
    case area::inputs:
        return data_.input_registers().at(address);
    case area::coils:
        return data_.coils().at(address);
    case area::discrete:
        return data_.discrete_inputs().at(address);
    }
    throw std::invalid_argument("Invalid table");
}

// Called with the state lock held. Bound the queue even if the UI stops polling.
void server::record(kind type, std::string title, std::string detail)
{
    SYSTEMTIME now;
    GetLocalTime(&now);
    if (state_.events.size() == history_size)
        state_.events.pop_front();
    state_.events.push_back(
        {type,
         std::format("{:02}:{:02}:{:02}", now.wHour, now.wMinute, now.wSecond),
         std::move(title),
         std::move(detail)});
}

status server::poll()
{
    std::lock_guard lock(mutex_);
    status snapshot{state_.clients, state_.requests, state_.errors, state_.failed, {}};
    snapshot.events.swap(state_.events);
    return snapshot;
}

void server::clear()
{
    std::lock_guard lock(mutex_);
    state_.requests = state_.errors = 0;
    state_.events.clear();
}

int server::start(const settings &config)
{
    stop();
    auto line = config.serial
                    ? modbus::context::rtu(
                          config.endpoint.c_str(), config.port_or_baud, config.unit)
                    : modbus::context::tcp(config.endpoint.c_str(), config.port_or_baud);
    line.set_unit(config.unit);
    int port = config.port_or_baud;
    std::optional<modbus::listener> listener;
    if (config.serial) {
        line.set_indication_timeout(100ms);
        line.set_byte_timeout(100ms);
        line.set_response_timeout(150ms);
        line.connect();
    } else {
        listener.emplace(line.listen(16));
        sockaddr_in addr{};
        int length = sizeof(addr);
        u_long nonblocking = 1;
        if (getsockname(listener->native_handle(),
                        reinterpret_cast<sockaddr *>(&addr),
                        &length) ||
            ioctlsocket(listener->native_handle(), FIONBIO, &nonblocking))
            throw std::runtime_error("Cannot configure TCP listener");
        port = ntohs(addr.sin_port);
    }
    {
        std::lock_guard lock(mutex_);
        state_.failed = false;
        record(kind::info,
               config.serial ? "RTU connected" : "TCP listening",
               std::format("{}{}{}   /   Unit {}",
                           config.endpoint,
                           config.serial ? "   " : ":",
                           port,
                           config.unit));
    }
    worker_ = std::jthread(
        [this, config, line = std::move(line), listener = std::move(listener)](
            std::stop_token stop) mutable {
            try {
                if (listener)
                    tcp(stop, config, *listener);
                else
                    rtu(stop, line);
            } catch (const std::exception &error) {
                std::lock_guard lock(mutex_);
                state_.failed = true;
                ++state_.errors;
                record(kind::warning, "Server stopped", error.what());
            }
        });
    return port;
}

void server::stop()
{
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
        std::lock_guard lock(mutex_);
        state_.clients = 0;
    }
}

void server::tcp(std::stop_token stop, const settings &config, modbus::listener &listener)
{
    std::vector<modbus::context> peers;
    while (!stop.stop_requested()) {
        fd_set reads{};
        const auto socket = listener.native_handle();
        FD_SET(socket, &reads);
        for (auto &peer : peers)
            FD_SET(modbus_get_socket(peer.native_handle()), &reads);
        timeval wait{0, 50000};
        if (select(0, &reads, nullptr, nullptr, &wait) == SOCKET_ERROR)
            throw std::runtime_error("TCP listener failed");
        if (stop.stop_requested())
            break;

        std::erase_if(peers, [&](auto &peer) {
            return !stop.stop_requested() &&
                   FD_ISSET(modbus_get_socket(peer.native_handle()), &reads) &&
                   !process(peer, false);
        });
        if (FD_ISSET(socket, &reads)) {
            auto peer =
                modbus::context::tcp(config.endpoint.c_str(), config.port_or_baud);
            peer.set_unit(config.unit);
            // A partial TCP frame has a single deadline, even if bytes keep trickling in.
            peer.set_byte_timeout(0ms);
            peer.set_indication_timeout(250ms);
            peer.set_response_timeout(150ms);
            try {
                peer.accept(listener);
                if (peers.size() < 16)
                    peers.push_back(std::move(peer));
            } catch (const modbus::error &error) {
                if (error.code() != EAGAIN && error.code() != ECONNRESET &&
                    error.code() != ECONNABORTED)
                    throw;
            }
        }
        std::lock_guard lock(mutex_);
        state_.clients = static_cast<unsigned>(peers.size());
    }
}

void server::rtu(std::stop_token stop, modbus::context &line)
{
    while (!stop.stop_requested())
        process(line, true);
}

static const char *operation(int function)
{
    switch (function) {
    case MODBUS_FC_READ_COILS:
        return "Read coils";
    case MODBUS_FC_READ_DISCRETE_INPUTS:
        return "Read discrete inputs";
    case MODBUS_FC_READ_HOLDING_REGISTERS:
        return "Read holding registers";
    case MODBUS_FC_READ_INPUT_REGISTERS:
        return "Read input registers";
    case MODBUS_FC_WRITE_SINGLE_REGISTER:
        return "Write register";
    case MODBUS_FC_WRITE_SINGLE_COIL:
        return "Write coil";
    case MODBUS_FC_WRITE_MULTIPLE_COILS:
        return "Write coils";
    case MODBUS_FC_WRITE_MULTIPLE_REGISTERS:
        return "Write registers";
    case MODBUS_FC_MASK_WRITE_REGISTER:
        return "Mask register";
    case MODBUS_FC_WRITE_AND_READ_REGISTERS:
        return "Write / read registers";
    case MODBUS_FC_REPORT_SLAVE_ID:
        return "Report ID";
    default:
        return "Unsupported function";
    }
}

bool server::process(modbus::context &client, bool serial)
{
    auto *ctx = client.native_handle();
    std::array<uint8_t, MODBUS_MAX_ADU_LENGTH> request{};
    const int n = modbus_receive(ctx, request.data());
    if (n == 0)
        return true;
    if (n < 0) {
        const int error = errno;
        if (serial && error == ETIMEDOUT)
            return true;
        if (serial && error != EMBBADCRC && error != EMBBADDATA)
            throw modbus::error(error);
        if (error != ECONNRESET && error != ECONNABORTED) {
            std::lock_guard lock(mutex_);
            ++state_.errors;
            record(kind::warning, "Receive error", modbus_strerror(error));
        }
        return serial;
    }
    const int header = modbus_get_header_length(ctx);
    const int unit = request[header - 1], function = request[header];
    const int address = (request[header + 1] << 8) | request[header + 2];
    const int count = (request[header + 3] << 8) | request[header + 4];
    std::lock_guard lock(mutex_);
    ++state_.requests;
    const auto title = std::format("FC{:02}  {}", function, operation(function));
    const auto prefix = std::format("Unit {}   /   ", unit);
    int result;
    std::string detail;
    if (!serial && unit != modbus_get_slave(ctx)) {
        result =
            modbus_reply_exception(ctx, request.data(), MODBUS_EXCEPTION_GATEWAY_TARGET);
        detail = "Unit not served (0x0B)";
    } else if (mode_ != behavior::normal) {
        if (mode_ == behavior::silent || (serial && unit == 0)) {
            ++state_.errors;
            record(kind::warning, title, prefix + "No reply simulated");
            return true;
        }
        result = modbus_reply_exception(
            ctx, request.data(), MODBUS_EXCEPTION_SLAVE_OR_SERVER_BUSY);
        detail = "Server busy (0x06)";
    } else {
        result = modbus_reply(ctx, request.data(), n, data_.native_handle());
    }
    // A Modbus exception is a two-byte PDU (function with high bit set + code).
    const bool exception = result == header + 2 + (serial ? 2 : 0);
    const bool write = function >= 5 && function != MODBUS_FC_REPORT_SLAVE_ID;
    kind type = write ? kind::write : kind::read;
    if (result < 0 || exception) {
        ++state_.errors;
        type = kind::warning;
        if (result < 0)
            detail = modbus_strerror(errno);
        else if (detail.empty())
            detail = std::format("Exception at offset {}", address);
    } else if (function == MODBUS_FC_REPORT_SLAVE_ID) {
        detail = "Device ID returned";
    } else if (result == 0) {
        detail = "Broadcast";
    } else if (function == 5 || function == 6 || (function <= 4 && count == 1)) {
        int value = function == 5 ? (count != 0) : count;
        if (function == 1)
            value = data_.coils().at(address);
        if (function == 2)
            value = data_.discrete_inputs().at(address);
        if (function == 3)
            value = data_.holding_registers().at(address);
        if (function == 4)
            value = data_.input_registers().at(address);
        detail = std::format("Offset {}   /   Value {}", address, value);
    } else if (function == MODBUS_FC_MASK_WRITE_REGISTER) {
        detail = std::format("Offset {}", address);
    } else {
        detail = std::format("Offset {}   /   Qty {}", address, count);
    }
    record(type, title, prefix + detail);
    return serial || result >= 0;
}
} // namespace simulator
