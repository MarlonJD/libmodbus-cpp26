// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../simulator/server.hpp"
#include <array>
#include <cstdio>
#include <string>
#include <thread>
#include <winsock2.h>

using namespace std::chrono_literals;
using namespace simulator;

#define CHECK(test)                                                          \
    do {                                                                     \
        if (!(test))                                                         \
            throw std::runtime_error(std::to_string(__LINE__) + ": " #test); \
    } while (false)

static void expect(int code, auto operation)
{
    try {
        operation();
    } catch (const modbus::error &e) {
        CHECK(e.code() == code);
        return;
    }
    throw std::runtime_error("Missing Modbus exception");
}

static modbus::context connect_to(int port, int unit = 1)
{
    auto client = modbus::context::tcp("127.0.0.1", port);
    client.set_unit(unit);
    client.set_response_timeout(1s);
    client.connect();
    return client;
}

static void exercise()
{
    server model;
    auto port = model.start({.port_or_baud = 0});
    CHECK(port > 0);
    server other;
    expect(EADDRINUSE, [&] { other.start({.port_or_baud = port}); });
    auto a = connect_to(port);
    auto b = connect_to(port);
    std::array<uint16_t, 1> word{};
    std::array<uint8_t, 1> bit{};
    a.read_holding_registers(0, word);
    CHECK(word[0] == 42);
    model.set(area::holding, 0, 65535);
    b.read_holding_registers(0, word);
    CHECK(word[0] == 65535);
    model.tick();
    CHECK(model.get(area::holding, 0) == 0);
    CHECK(model.get(area::discrete, 0) == 0);
    model.set(area::inputs, 2, 259);
    model.set(area::discrete, 3, 1);
    a.read_input_registers(2, word);
    b.read_discrete_inputs(3, bit);
    CHECK(bit[0] == 1 && word[0] == 259);
    a.write_coil(5, true);
    b.read_coils(5, bit);
    CHECK(bit[0] && model.get(area::coils, 5));
    b.write_register(capacity - 1, 1234);
    CHECK(model.get(area::holding, capacity - 1) == 1234);
    a.read_holding_registers(capacity - 1, word);
    CHECK(word[0] == 1234);
    expect(EMBXILADD, [&] { a.read_holding_registers(capacity, word); });
    b.set_unit(2);
    expect(EMBXGTAR, [&] { b.write_coil(5, false); });
    b.set_unit(1);
    model.set_behavior(behavior::busy);
    expect(EMBXSBUSY, [&] { b.write_coil(5, false); });
    model.set_behavior(behavior::silent);
    a.set_response_timeout(300ms);
    expect(ETIMEDOUT, [&] { a.write_coil(5, false); });
    CHECK(model.get(area::coils, 5));
    auto status = model.poll();
    CHECK(status.clients == 2 && status.errors == 4 && status.requests == 12);
    CHECK(!status.failed && !status.events.empty());
    CHECK(model.poll().events.empty());
    model.set_behavior(behavior::normal);
    model.reset();
    b.read_holding_registers(0, word);
    CHECK(word[0] == 42);
    model.clear();
    CHECK(model.poll().requests == 0);
    for (unsigned i = 0; i < history_size + 10; ++i)
        model.set(area::holding, 0, i);
    CHECK(model.poll().events.size() == history_size);
    auto partial = connect_to(port);
    CHECK(send(modbus_get_socket(partial.native_handle()), "x", 1, 0) == 1);
    std::this_thread::sleep_for(30ms);
    b.read_coils(0, bit);
    CHECK(bit[0]);
    model.stop();
    CHECK(model.poll().clients == 0);
    CHECK(model.start({.port_or_baud = port, .unit = 17}) == port);
    auto c = connect_to(port, 17);
    c.write_register(1, 0xbeef);
    CHECK(model.get(area::holding, 1) == 0xbeef);
    model.stop();
    model.start({.port_or_baud = port, .unit = 255});
    auto direct = connect_to(port, 255);
    direct.read_holding_registers(1, word);
    CHECK(word[0] == 0xbeef);
    model.stop();
    try {
        model.start({.serial = true, .endpoint = "COM99999", .port_or_baud = 9600});
        throw std::runtime_error("Opened a missing COM port");
    } catch (const modbus::error &) {
    }
}

int main()
{
    try {
        exercise();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
