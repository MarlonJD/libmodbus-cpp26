// SPDX-License-Identifier: LGPL-2.1-or-later
#include <array>
#include <charconv>
#include <cstdio>
#include <modbus/modbus.hpp>
#include <string_view>

int number(std::string_view text)
{
    int value = 0;
    const auto end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end)
        throw std::invalid_argument("Expected an integer");
    return value;
}

int main(int argc, char **argv)
{
    if (argc != 6 ||
        (std::string_view(argv[1]) != "tcp" && std::string_view(argv[1]) != "rtu")) {
        std::fprintf(stderr,
                     "Usage: modbus-read tcp <IPv4> <port> <unit> <address>\n"
                     "       modbus-read rtu <COM port> <baud> <unit> <address>\n");
        return 2;
    }
    try {
        const int unit = number(argv[4]);
        const int address = number(argv[5]);
        auto client = std::string_view(argv[1]) == "rtu"
                          ? modbus::context::rtu(argv[2], number(argv[3]), unit)
                          : modbus::context::tcp(argv[2], number(argv[3]));
        if (std::string_view(argv[1]) == "tcp")
            client.set_unit(unit);
        client.set_response_timeout(std::chrono::seconds(2));
        client.connect();
        std::array<uint16_t, 1> value{};
        client.read_holding_registers(address, value);
        std::printf("Holding register %d = %u\n", address, unsigned(value[0]));
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
