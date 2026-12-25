/*
 * Copyright © Stéphane Raimbault <stephane.raimbault@gmail.com>
 * Modified 2026-12-26 for the Windows C++26 port.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <algorithm>
#include <bit>
#include <modbus/modbus.h>
#include <utility>

void modbus_set_bits_from_byte(uint8_t *dest, int idx, uint8_t value)
{
    modbus_set_bits_from_bytes(dest, idx, 8, &value);
}

void modbus_set_bits_from_bytes(uint8_t *dest,
                                int idx,
                                unsigned count,
                                const uint8_t *bytes)
{
    for (unsigned i = 0; i < count; ++i)
        dest[idx + i] = (bytes[i / 8] >> (i % 8)) & 1;
}

uint8_t modbus_get_byte_from_bits(const uint8_t *src, int idx, unsigned count)
{
    uint8_t value = 0;
    for (unsigned i = 0; i < std::min(count, 8u); ++i)
        value |= (src[idx + i] != 0) << i;
    return value;
}

namespace
{
// Each permutation is its own inverse. Registers are already in host order.
enum class order {
    abcd,
    dcba,
    badc,
    cdab
};

constexpr uint32_t reorder(uint32_t bits, order layout)
{
    switch (layout) {
    case order::abcd:
        return bits;
    case order::dcba:
        return std::byteswap(bits);
    case order::badc:
        return std::rotl(std::byteswap(bits), 16);
    case order::cdab:
        return std::rotl(bits, 16);
    }
    std::unreachable();
}

float get_float(const uint16_t *src, order layout)
{
    const auto bits = (uint32_t{src[0]} << 16) | src[1];
    return std::bit_cast<float>(reorder(bits, layout));
}

void set_float(float value, uint16_t *dest, order layout)
{
    const auto bits = reorder(std::bit_cast<uint32_t>(value), layout);
    dest[0] = static_cast<uint16_t>(bits >> 16);
    dest[1] = static_cast<uint16_t>(bits);
}
} // namespace

float modbus_get_float_abcd(const uint16_t *src)
{
    return get_float(src, order::abcd);
}

float modbus_get_float_dcba(const uint16_t *src)
{
    return get_float(src, order::dcba);
}

float modbus_get_float_badc(const uint16_t *src)
{
    return get_float(src, order::badc);
}

float modbus_get_float_cdab(const uint16_t *src)
{
    return get_float(src, order::cdab);
}

float modbus_get_float(const uint16_t *src)
{
    return modbus_get_float_cdab(src);
}

void modbus_set_float_abcd(float f, uint16_t *dest)
{
    set_float(f, dest, order::abcd);
}

void modbus_set_float_dcba(float f, uint16_t *dest)
{
    set_float(f, dest, order::dcba);
}

void modbus_set_float_badc(float f, uint16_t *dest)
{
    set_float(f, dest, order::badc);
}

void modbus_set_float_cdab(float f, uint16_t *dest)
{
    set_float(f, dest, order::cdab);
}

void modbus_set_float(float f, uint16_t *dest)
{
    modbus_set_float_cdab(f, dest);
}
