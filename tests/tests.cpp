// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../src/rtu-frame.hpp"
#include <modbus/modbus.hpp>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <future>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>

using namespace std::chrono_literals;
using modbus::context;
static_assert(__cplusplus > 202302L, "Select C++26 mode");
static_assert(sizeof(SOCKET) == sizeof(modbus_socket_t));
static_assert(!std::is_copy_constructible_v<context>);
static_assert(std::is_nothrow_move_constructible_v<context>);
static_assert(!std::is_copy_constructible_v<modbus::mapping>);

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr))                                                                   \
            throw std::runtime_error(std::string("Line ") + std::to_string(__LINE__) + \
                                     " failed: " #expr);                               \
    } while (false)

void expect_error(int code, auto operation)
{
    try {
        operation();
    } catch (const modbus::error &e) {
        CHECK(e.code() == code);
        return;
    }
    throw std::runtime_error("Expected a Modbus error");
}

void data_test()
{
    CHECK(libmodbus_version_major == 3 && libmodbus_version_minor == 2 &&
          libmodbus_version_micro == 0);
    CHECK(LIBMODBUS_VERSION_CHECK(3, 2, 0));
    std::array<uint8_t, 16> bits{};
    constexpr uint8_t bytes[] = {0xa9, 0x05};
    modbus_set_bits_from_bytes(bits.data(), 1, 11, bytes);
    CHECK(modbus_get_byte_from_bits(bits.data(), 1, 10) == bytes[0]);
    CHECK(modbus_get_byte_from_bits(bits.data(), 9, 3) == bytes[1]);
    modbus_set_bits_from_byte(bits.data(), 0, 0x80);
    CHECK(bits[7] == 1 && bits[0] == 0);
    constexpr auto value = std::bit_cast<float>(0xc1234567u);
    auto check_order = [&](auto encode, auto decode, uint16_t hi, uint16_t lo) {
        uint16_t words[2]{};
        encode(value, words);
        CHECK(words[0] == hi && words[1] == lo);
        CHECK(decode(words) == value);
    };
    check_order(modbus_set_float_abcd, modbus_get_float_abcd, 0xc123, 0x4567);
    check_order(modbus_set_float_badc, modbus_get_float_badc, 0x23c1, 0x6745);
    check_order(modbus_set_float_cdab, modbus_get_float_cdab, 0x4567, 0xc123);
    check_order(modbus_set_float_dcba, modbus_get_float_dcba, 0x6745, 0x23c1);
    modbus::mapping tables({.coils = 1, .holding_registers = 3});
    CHECK(tables.holding_registers().at(2) == 0);
    CHECK(tables.coils().size() == 1 && tables.input_registers().empty());
    CHECK(!modbus_mapping_new_start_address(65535, 2, 0, 0, 0, 0, 0, 0));
    expect_error(EINVAL, [] { modbus::mapping invalid({.coils = -1}); });
    auto *last = modbus_mapping_new_start_address(0, 0, 0, 0, 65535, 1, 0, 0);
    CHECK(last && last->nb_registers == 1 && last->start_registers == 65535);
    modbus_mapping_free(last);
}

void rtu_test()
{
    constexpr std::array<uint8_t, 8> reference{1, 3, 0, 0, 0, 10, 0xc5, 0xcd};
    static_assert(modbus::detail::crc16(reference) == 0);
    auto request = reference;
    request[6] = request[7] = 0;
    CHECK(modbus::detail::append_crc(request.data(), 6) == 8);
    CHECK(request == reference);
    request[4] ^= 1;
    CHECK(modbus::detail::crc16(request) != 0);
    auto serial = context::rtu("COM99999", 19200, 17, 'E');
    auto *ctx = serial.native_handle();
    CHECK(modbus_get_header_length(ctx) == 1 && modbus_get_slave(ctx) == 17);
    CHECK(modbus_rtu_set_serial_mode(ctx, MODBUS_RTU_RS485) == 0);
    CHECK(modbus_rtu_get_serial_mode(ctx) == MODBUS_RTU_RS485);
    CHECK(modbus_rtu_set_rts(ctx, MODBUS_RTU_RTS_UP) == 0);
    CHECK(modbus_rtu_get_rts(ctx) == MODBUS_RTU_RTS_UP);
    CHECK(modbus_rtu_set_rts_delay(ctx, 1000) == 0 &&
          modbus_rtu_get_rts_delay(ctx) == 1000);
    CHECK(modbus_rtu_set_rts_delay(ctx, -1) == -1);
    CHECK(modbus_rtu_set_custom_rts(ctx, nullptr) == -1);
    CHECK(modbus_set_socket(ctx, 99) == -1);
    CHECK(modbus_connect(ctx) == -1);
    serial.close();
    serial.close();
    expect_error(EINVAL, [&] { serial.set_unit(248); });
    expect_error(EINVAL, [] { context::rtu("COM4", 0, 1).connect(); });
    expect_error(EINVAL, [] { context::rtu("COM4", 9600, 1, 'X').connect(); });
    std::array<uint16_t, 1> value{};
    expect_error(ENOTCONN, [&] { serial.read_holding_registers(0, value); });
}

int local_port(const modbus::listener &listener)
{
    sockaddr_storage addr{};
    int len = sizeof(addr);
    CHECK(getsockname(
              listener.native_handle(), reinterpret_cast<sockaddr *>(&addr), &len) == 0);
    if (addr.ss_family == AF_INET6)
        return ntohs(reinterpret_cast<const sockaddr_in6 *>(&addr)->sin6_port);
    CHECK(addr.ss_family == AF_INET);
    return ntohs(reinterpret_cast<const sockaddr_in *>(&addr)->sin_port);
}

struct connection {
    context server;
    modbus::listener listener;
    context client;

    explicit connection(bool pi = false)
        : server(pi ? context::tcp_pi("::1", "0") : context::tcp("127.0.0.1", 0)),
          listener(server.listen()),
          client(pi ? context::tcp_pi("::1", std::to_string(local_port(listener)).c_str())
                    : context::tcp("127.0.0.1", local_port(listener)))
    {
        server.set_indication_timeout(2s);
        client.set_response_timeout(2s);
        client.set_unit(17);
        client.connect();
        server.accept(listener);
    }
};

void tcp_test(bool pi)
{
    connection pair(pi);
    auto &client = pair.client;
    auto *ctx = client.native_handle();
    modbus::mapping map({.coils = 2000,
                         .discrete_inputs = 9,
                         .holding_registers = 125,
                         .input_registers = 2});
    map.discrete_inputs().at(8) = 1;
    map.input_registers().at(0) = 0xdead;
    map.input_registers().at(1) = 0xbeef;
    auto server = std::async(std::launch::async, [&] {
        for (int i = 0; i < 14; ++i)
            CHECK(pair.server.reply_once(map) > 0);
    });

    std::array<uint16_t, 3> out{};
    const std::array<uint16_t, 3> values{0x1234, 0x8000, 0xffff};
    client.write_registers(1, values);
    client.read_holding_registers(1, out);
    CHECK(out == values);
    client.write_register(1, 0x1234);
    client.mask_write_register(1, 0xff00, 0x00ab);
    client.read_holding_registers(1, out);
    CHECK(out[0] == 0x12ab);
    client.write_and_read_registers(1, values, 1, out);
    CHECK(out == values);
    client.read_input_registers(0, std::span(out).first<2>());
    CHECK(out[0] == 0xdead && out[1] == 0xbeef);
    std::array<uint8_t, 9> coils{1, 0, 1, 0, 0, 1, 1, 1, 1}, read{};
    client.write_coils(3, coils);
    client.read_coils(3, read);
    CHECK(read == coils);
    client.write_coil(3, false);
    client.read_coils(3, read);
    CHECK(read[0] == 0 && read[8] == 1);
    client.read_discrete_inputs(0, read);
    CHECK(read[0] == 0 && read[8] == 1);
    std::array<uint8_t, 32> id{};
    CHECK(modbus_report_slave_id(ctx, int(id.size()), id.data()) > 2);
    CHECK(id[0] == 180 && id[1] == 0xff);
    expect_error(EMBXILADD, [&] { client.read_holding_registers(124, out); });
    server.get();
    CHECK(map.holding_registers().at(1) == values[0]);
    CHECK(modbus_flush(ctx) == 0);
    client.close();
    CHECK(modbus_get_socket(ctx) == MODBUS_INVALID_SOCKET);
    client.connect();
    pair.server.accept(pair.listener);
    CHECK(modbus_get_socket(ctx) != MODBUS_INVALID_SOCKET);
}

void errors_test()
{
    expect_error(EINVAL, [] { context::tcp("not-an-ip").connect(); });
    expect_error(EINVAL, [] { context::tcp("127.0.0.1", 65536).connect(); });
    connection pair;
    auto &client = pair.client;
    auto *ctx = client.native_handle();
    uint32_t sec{}, us{};
    client.set_response_timeout(1234567us);
    CHECK(modbus_get_response_timeout(ctx, &sec, &us) == 0 && sec == 1 && us == 234567);
    expect_error(EINVAL, [&] { client.set_response_timeout(0us); });
    expect_error(EINVAL, [&] { client.set_byte_timeout(-1us); });
    std::array<uint16_t, 2> out{};
    expect_error(EINVAL, [&] { client.read_holding_registers(65535, out); });
    expect_error(EINVAL, [&] { client.read_holding_registers(0, {}); });
    CHECK(modbus_receive_confirmation(ctx, nullptr) == -1 && errno == EINVAL);
    CHECK(modbus_rtu_get_serial_mode(ctx) == -1 && errno == EINVAL);

    std::array<uint8_t, MODBUS_MAX_ADU_LENGTH> frame{};
    client.set_response_timeout(50ms);
    CHECK(modbus_receive_confirmation(ctx, frame.data()) == -1 && errno == ETIMEDOUT);
    client.set_response_timeout(2s);
    // Use a known wire image, independent of the library's message builder.
    auto peer = std::async(std::launch::async, [&] {
        auto *s = pair.server.native_handle();
        CHECK(modbus_receive(s, frame.data()) == 12);
        constexpr std::array<uint8_t, 12> expected{0, 1, 0, 0, 0, 6, 17, 3, 0, 4, 0, 2};
        CHECK(std::equal(expected.begin(), expected.end(), frame.begin()));
        // Wrong transaction, valid frame split across two writes.
        constexpr uint8_t response[]{0, 2, 0, 0, 0, 7, 17, 3, 4, 0, 0, 0, 0};
        const auto socket = modbus_get_socket(s);
        CHECK(send(socket, reinterpret_cast<const char *>(response), 4, 0) == 4);
        CHECK(send(socket, reinterpret_cast<const char *>(response + 4), 9, 0) == 9);
    });
    expect_error(EMBBADDATA, [&] { client.read_holding_registers(4, out); });
    peer.get();
}

void boundaries_test()
{
    connection pair;
    modbus::mapping map(
        {.coils = MODBUS_MAX_READ_BITS, .holding_registers = MODBUS_MAX_READ_REGISTERS});
    auto server = std::async(std::launch::async, [&] {
        for (int i = 0; i < 4; ++i)
            CHECK(pair.server.reply_once(map) > 0);
    });
    std::array<uint8_t, MODBUS_MAX_WRITE_BITS> bits{};
    std::array<uint8_t, MODBUS_MAX_READ_BITS> read_bits{};
    bits.front() = bits.back() = 1;
    pair.client.write_coils(0, bits);
    pair.client.read_coils(0, read_bits);
    CHECK(std::equal(bits.begin(), bits.end(), read_bits.begin()));
    std::array<uint16_t, MODBUS_MAX_WRITE_REGISTERS> words{};
    std::array<uint16_t, MODBUS_MAX_READ_REGISTERS> read_words{};
    words.front() = 0x80ff;
    words.back() = 0xff80;
    pair.client.write_registers(0, words);
    pair.client.read_holding_registers(0, read_words);
    CHECK(std::equal(words.begin(), words.end(), read_words.begin()));
    server.get();
    auto *ctx = pair.client.native_handle();
    CHECK(modbus_write_register(ctx, -1, 5) == -1 && errno == EINVAL);
    CHECK(modbus_read_registers(ctx, 0xffff, 2, read_words.data()) == -1 &&
          errno == EINVAL);
    CHECK(modbus_read_registers(
              ctx, 0, MODBUS_MAX_READ_REGISTERS + 1, read_words.data()) == -1 &&
          errno == EMBXILVAL);
}

void pipeline_test()
{
    // The server receives a complete invalid request followed by a valid one.
    // Its exception response must leave the next transaction queued.
    connection pair;
    auto *client = pair.client.native_handle();
    constexpr uint8_t empty[]{17, 3, 0, 0, 0, 0};
    constexpr uint8_t valid[]{17, 3, 0, 0, 0, 1};
    CHECK(modbus_send_raw_request_tid(client, empty, sizeof(empty), 0x1234) == 12);
    CHECK(modbus_send_raw_request_tid(client, valid, sizeof(valid), 0x1235) == 12);
    modbus::mapping map({.holding_registers = 1});
    map.holding_registers().at(0) = 0xcafe;
    CHECK(pair.server.reply_once(map) == 9);
    CHECK(pair.server.reply_once(map) == 11);
    std::array<uint8_t, MODBUS_MAX_ADU_LENGTH> frame{};
    CHECK(modbus_receive_confirmation(client, frame.data()) == 9);
    CHECK(frame[0] == 0x12 && frame[1] == 0x34 && frame[7] == 0x83 && frame[8] == 3);
    CHECK(modbus_receive_confirmation(client, frame.data()) == 11);
    CHECK(frame[0] == 0x12 && frame[1] == 0x35 && frame[9] == 0xca && frame[10] == 0xfe);
}

void recovery_test()
{
    connection pair;
    pair.client.set_response_timeout(250ms);
    pair.client.set_byte_timeout(20ms);
    auto *ctx = pair.client.native_handle();
    CHECK(modbus_set_error_recovery(ctx, MODBUS_ERROR_RECOVERY_LINK) == 0);
    auto peer = std::async(std::launch::async, [&] {
        auto *server = pair.server.native_handle();
        std::array<uint8_t, MODBUS_MAX_ADU_LENGTH> frame{};
        CHECK(modbus_receive(server, frame.data()) == 12);
        const auto socket = modbus_get_socket(server);
        constexpr uint8_t response[]{0, 1, 0, 0, 0, 5, 17, 3, 2, 0, 1};
        CHECK(send(socket, reinterpret_cast<const char *>(response), 2, 0) == 2);
        std::this_thread::sleep_for(100ms);
        CHECK(send(socket, reinterpret_cast<const char *>(response + 2), 9, 0) == 9);
        modbus::mapping map({.holding_registers = 1});
        map.holding_registers().at(0) = 42;
        CHECK(pair.server.reply_once(map) == 11);
    });
    std::array<uint16_t, 1> value{99};
    expect_error(ETIMEDOUT, [&] { pair.client.read_holding_registers(0, value); });
    CHECK(value.front() == 99);
    pair.client.read_holding_registers(0, value);
    CHECK(value.front() == 42);
    peer.get();
}

void proxy_test()
{
    connection frontend;
    connection backend;
    modbus::mapping map({.holding_registers = 1});
    map.holding_registers().at(0) = 0x7abc;
    auto gateway = std::async(std::launch::async, [&] {
        std::array<uint8_t, MODBUS_MAX_ADU_LENGTH> frame{};
        auto *in = frontend.server.native_handle();
        const int n = modbus_receive(in, frame.data());
        CHECK(n == 12);
        CHECK(modbus_proxy(in, backend.client.native_handle(), frame.data(), n) == 11);
    });
    auto peer = std::async(std::launch::async,
                           [&] { CHECK(backend.server.reply_once(map) == 11); });
    std::array<uint16_t, 1> value{};
    frontend.client.read_holding_registers(0, value);
    gateway.get();
    peer.get();
    CHECK(value[0] == 0x7abc);
}

int main(int argc, char **argv)
{
    try {
        CHECK(argc == 2);
        const std::string_view name(argv[1]);
        if (name == "data")
            data_test();
        else if (name == "rtu")
            rtu_test();
        else if (name == "tcp")
            tcp_test(false);
        else if (name == "tcp-pi")
            tcp_test(true);
        else if (name == "errors")
            errors_test();
        else if (name == "boundaries")
            boundaries_test();
        else if (name == "pipeline")
            pipeline_test();
        else if (name == "recovery")
            recovery_test();
        else if (name == "proxy")
            proxy_test();
        else
            return 2;
        std::printf("PASS %s\n", argv[1]);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
