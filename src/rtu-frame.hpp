/*
 * Copyright © Stéphane Raimbault <stephane.raimbault@gmail.com>
 * Modified 2026-12-26 for the Windows C++26 port.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace modbus::detail
{
// CRC-16/MODBUS, least significant byte first on the wire.
inline constexpr auto crc_table = [] consteval {
    std::array<std::uint16_t, 256> table{};
    for (std::size_t i = 0; i < table.size(); ++i) {
        auto value = static_cast<std::uint16_t>(i);
        for (int bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ ((value & 1) ? 0xa001 : 0);
        table[i] = value;
    }
    return table;
}();

constexpr std::uint16_t crc16(std::span<const std::uint8_t> data)
{
    std::uint16_t crc = 0xffff;
    for (auto byte : data)
        crc = (crc >> 8) ^ crc_table[(crc ^ byte) & 0xff];
    return crc;
}

constexpr int append_crc(std::uint8_t *message, int length)
{
    const auto crc = crc16({message, static_cast<std::size_t>(length)});
    message[length++] = static_cast<std::uint8_t>(crc);
    message[length++] = static_cast<std::uint8_t>(crc >> 8);
    return length;
}
} // namespace modbus::detail
