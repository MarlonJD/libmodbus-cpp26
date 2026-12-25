// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "modbus.h"
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

namespace modbus
{

class error : public std::runtime_error {
  public:
    explicit error(int code) : std::runtime_error(modbus_strerror(code)), code_(code)
    {
    }

    [[nodiscard]] int code() const noexcept
    {
        return code_;
    }

  private:
    int code_;
};

namespace detail
{
inline int checked(int result)
{
    if (result == -1)
        throw error(errno);
    return result;
}

inline int checked_count(int address, std::size_t size, int limit)
{
    if (address < 0 || address > 65535 || size == 0 ||
        size > static_cast<std::size_t>(limit) ||
        size > static_cast<std::size_t>(65536 - address))
        throw error(EINVAL);
    return static_cast<int>(size);
}
} // namespace detail

struct table_sizes {
    int coils = 0;
    int discrete_inputs = 0;
    int holding_registers = 0;
    int input_registers = 0;
};

class mapping {
  public:
    explicit mapping(table_sizes sizes)
        : map_(modbus_mapping_new(sizes.coils,
                                  sizes.discrete_inputs,
                                  sizes.holding_registers,
                                  sizes.input_registers),
               modbus_mapping_free)
    {
        if (!map_)
            throw error(errno);
    }

    [[nodiscard]] modbus_mapping_t *native_handle() const noexcept
    {
        return map_.get();
    }

    [[nodiscard]] std::span<uint8_t> coils() noexcept
    {
        return {map_->tab_bits, static_cast<std::size_t>(map_->nb_bits)};
    }

    [[nodiscard]] std::span<uint8_t> discrete_inputs() noexcept
    {
        return {map_->tab_input_bits, static_cast<std::size_t>(map_->nb_input_bits)};
    }

    [[nodiscard]] std::span<uint16_t> holding_registers() noexcept
    {
        return {map_->tab_registers, static_cast<std::size_t>(map_->nb_registers)};
    }

    [[nodiscard]] std::span<uint16_t> input_registers() noexcept
    {
        return {map_->tab_input_registers,
                static_cast<std::size_t>(map_->nb_input_registers)};
    }

  private:
    std::unique_ptr<modbus_mapping_t, decltype(&modbus_mapping_free)> map_;
};

class listener {
  public:
    listener(const listener &) = delete;
    listener &operator=(const listener &) = delete;

    listener(listener &&other) noexcept
        : socket_(std::exchange(other.socket_, MODBUS_INVALID_SOCKET))
    {
    }

    ~listener()
    {
        if (socket_ != MODBUS_INVALID_SOCKET)
            modbus_tcp_close_socket(socket_);
    }

    [[nodiscard]] modbus_socket_t native_handle() const noexcept
    {
        return socket_;
    }

  private:
    friend class context;

    explicit listener(modbus_socket_t socket) : socket_(socket)
    {
        if (socket == MODBUS_INVALID_SOCKET)
            throw error(errno);
    }

    modbus_socket_t socket_;
};

class context {
  public:
    [[nodiscard]] static context tcp(const char *address,
                                     int port = MODBUS_TCP_DEFAULT_PORT)
    {
        return context(modbus_new_tcp(address, port));
    }

    [[nodiscard]] static context tcp_pi(const char *host, const char *service = "502")
    {
        return context(modbus_new_tcp_pi(host, service), true);
    }

    [[nodiscard]] static context rtu(const char *port,
                                     int baud,
                                     int unit,
                                     char parity = 'N',
                                     int data_bits = 8,
                                     int stop_bits = 1)
    {
        context result(modbus_new_rtu(port, baud, parity, data_bits, stop_bits));
        result.set_unit(unit);
        return result;
    }

    [[nodiscard]] modbus_t *native_handle() const noexcept
    {
        return handle_.get();
    }

    void set_unit(int unit)
    {
        detail::checked(modbus_set_slave(native_handle(), unit));
    }

    void connect()
    {
        detail::checked(modbus_connect(native_handle()));
    }

    void close() noexcept
    {
        modbus_close(native_handle());
    }

    void set_response_timeout(std::chrono::microseconds timeout)
    {
        set_timeout(modbus_set_response_timeout, timeout);
    }

    void set_byte_timeout(std::chrono::microseconds timeout)
    {
        set_timeout(modbus_set_byte_timeout, timeout);
    }

    void set_indication_timeout(std::chrono::microseconds timeout)
    {
        set_timeout(modbus_set_indication_timeout, timeout);
    }

    void read_holding_registers(int address, std::span<uint16_t> out)
    {
        transfer(modbus_read_registers, address, out, MODBUS_MAX_READ_REGISTERS);
    }

    void read_input_registers(int address, std::span<uint16_t> out)
    {
        transfer(modbus_read_input_registers, address, out, MODBUS_MAX_READ_REGISTERS);
    }

    void read_coils(int address, std::span<uint8_t> out)
    {
        transfer(modbus_read_bits, address, out, MODBUS_MAX_READ_BITS);
    }

    void read_discrete_inputs(int address, std::span<uint8_t> out)
    {
        transfer(modbus_read_input_bits, address, out, MODBUS_MAX_READ_BITS);
    }

    void write_register(int address, uint16_t value)
    {
        detail::checked(modbus_write_register(native_handle(), address, value));
    }

    void write_coil(int address, bool value)
    {
        detail::checked(modbus_write_bit(native_handle(), address, value));
    }

    void write_registers(int address, std::span<const uint16_t> values)
    {
        transfer(modbus_write_registers, address, values, MODBUS_MAX_WRITE_REGISTERS);
    }

    void write_coils(int address, std::span<const uint8_t> values)
    {
        transfer(modbus_write_bits, address, values, MODBUS_MAX_WRITE_BITS);
    }

    void mask_write_register(int address, uint16_t and_mask, uint16_t or_mask)
    {
        detail::checked(
            modbus_mask_write_register(native_handle(), address, and_mask, or_mask));
    }

    void write_and_read_registers(int write_address,
                                  std::span<const uint16_t> values,
                                  int read_address,
                                  std::span<uint16_t> out)
    {
        const int writes = detail::checked_count(
            write_address, values.size(), MODBUS_MAX_WR_WRITE_REGISTERS);
        const int reads =
            detail::checked_count(read_address, out.size(), MODBUS_MAX_WR_READ_REGISTERS);
        detail::checked(modbus_write_and_read_registers(native_handle(),
                                                        write_address,
                                                        writes,
                                                        values.data(),
                                                        read_address,
                                                        reads,
                                                        out.data()));
    }

    [[nodiscard]] listener listen(int backlog = 1)
    {
        const auto start = pi_ ? modbus_tcp_pi_listen : modbus_tcp_listen;
        return listener(start(native_handle(), backlog));
    }

    void accept(const listener &server)
    {
        const auto next = pi_ ? modbus_tcp_pi_accept : modbus_tcp_accept;
        close();
        if (next(native_handle(), &server.socket_) == MODBUS_INVALID_SOCKET)
            throw error(errno);
    }

    int reply_once(mapping &tables)
    {
        std::array<uint8_t, MODBUS_MAX_ADU_LENGTH> request;
        const int length =
            detail::checked(modbus_receive(native_handle(), request.data()));
        if (!length)
            return 0;
        return detail::checked(modbus_reply(
            native_handle(), request.data(), length, tables.native_handle()));
    }

  private:
    explicit context(modbus_t *handle, bool pi = false)
        : handle_(handle, modbus_free), pi_(pi)
    {
        if (!handle_)
            throw error(errno);
    }

    void transfer(auto operation, int address, auto buffer, int limit)
    {
        const int count = detail::checked_count(address, buffer.size(), limit);
        detail::checked(operation(native_handle(), address, count, buffer.data()));
    }

    void set_timeout(auto setter, std::chrono::microseconds timeout)
    {
        using namespace std::chrono;
        const auto whole = duration_cast<seconds>(timeout);
        if (timeout < 0us || whole.count() > (std::numeric_limits<int32_t>::max)())
            throw error(EINVAL);
        detail::checked(setter(native_handle(),
                               static_cast<uint32_t>(whole.count()),
                               static_cast<uint32_t>((timeout - whole).count())));
    }

    std::unique_ptr<modbus_t, decltype(&modbus_free)> handle_;
    bool pi_;
};

} // namespace modbus
