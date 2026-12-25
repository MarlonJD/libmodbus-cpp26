/*
 * Copyright © Stéphane Raimbault <stephane.raimbault@gmail.com>
 * Modified 2026-12-26 for the Windows C++26 port.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "modbus-private.hpp"
#include "rtu-frame.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>

namespace
{
int serial_error(DWORD error = GetLastError())
{
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return fail(ENOENT);
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return fail(EACCES);
    case ERROR_INVALID_HANDLE:
        return fail(ENOTCONN);
    case ERROR_INVALID_PARAMETER:
        return fail(EINVAL);
    case ERROR_SEM_TIMEOUT:
    case ERROR_TIMEOUT:
        return fail(ETIMEDOUT);
    default:
        return fail(EIO);
    }
}

struct rtu_context final : modbus_context {
    std::string device;
    int baud;
    char parity;
    int bits;
    int stops;
    int serial_mode = MODBUS_RTU_RS232;
    int rts = MODBUS_RTU_RTS_NONE;
    int rts_delay;
    void (*custom_rts)(modbus_t *, int) = nullptr;
    HANDLE handle = INVALID_HANDLE_VALUE;
    DCB saved_state{};
    COMMTIMEOUTS saved_timeouts{};
    bool ignore_confirmation = false;

    rtu_context(const char *name, int rate, char p, int data, int stop)
        : modbus_context(transport::rtu),
          device(name),
          baud(rate),
          parity(p),
          bits(data),
          stops(stop),
          rts_delay(1000000 * (1 + data + (p != 'N') + stop) / rate)
    {
        if (_strnicmp(name, "COM", 3) == 0)
            device.insert(0, R"(\\.\)");
    }

    ~rtu_context() override
    {
        close();
    }

    int build_response_basis(const sft_t *header, uint8_t *out) override
    {
        out[0] = header->slave;
        out[1] = header->function;
        return 2;
    }

    int get_response_tid(const uint8_t *) const override
    {
        return 0;
    }

    int send_msg_pre(uint8_t *msg, int length) override
    {
        return modbus::detail::append_crc(msg, length);
    }

    int check_integrity(const uint8_t *msg, int length) override
    {
        if (length < 4 ||
            modbus::detail::crc16({msg, static_cast<size_t>(length)}) != 0) {
            if (error_recovery & MODBUS_ERROR_RECOVERY_PROTOCOL)
                flush();
            return fail(EMBBADCRC);
        }
        if (msg[0] != slave && msg[0] != MODBUS_BROADCAST_ADDRESS)
            return 0;
        return length;
    }

    int pre_check_confirmation(const uint8_t *req, const uint8_t *rsp) override
    {
        if (req[0] != MODBUS_BROADCAST_ADDRESS && req[0] != rsp[0])
            return fail(EMBBADSLAVE);
        return 0;
    }

    int receive(uint8_t *request) override
    {
        if (std::exchange(ignore_confirmation, false)) {
            receive_msg(this, request, MSG_CONFIRMATION);
            return 0;
        }
        const int n = receive_msg(this, request, MSG_INDICATION);
        ignore_confirmation = n == 0;
        return n;
    }

    bool is_connected() const override
    {
        return handle != INVALID_HANDLE_VALUE;
    }

    int configure(int mode, int direction)
    {
        if (!is_connected())
            return 0;
        auto state = saved_state;
        state.BaudRate = baud;
        state.ByteSize = static_cast<BYTE>(bits);
        state.StopBits = stops == 1 ? ONESTOPBIT : TWOSTOPBITS;
        state.Parity = parity == 'N' ? NOPARITY : parity == 'E' ? EVENPARITY : ODDPARITY;
        state.fParity = parity != 'N';
        state.fBinary = TRUE;
        state.fOutxCtsFlow = state.fOutxDsrFlow = state.fDsrSensitivity = FALSE;
        state.fOutX = state.fInX = state.fNull = state.fErrorChar = FALSE;
        state.fAbortOnError = FALSE;
        if (direction != MODBUS_RTU_RTS_NONE)
            state.fRtsControl =
                direction == MODBUS_RTU_RTS_UP ? RTS_CONTROL_DISABLE : RTS_CONTROL_ENABLE;
        else
            state.fRtsControl =
                mode == MODBUS_RTU_RS485 ? RTS_CONTROL_TOGGLE : RTS_CONTROL_ENABLE;
        if (!SetCommState(handle, &state))
            return serial_error();
        return 0;
    }

    int connect() override
    {
        if (is_connected())
            return 0;
        if (debug)
            printf(
                "Opening %s at %d (%d%c%d)\n", device.c_str(), baud, bits, parity, stops);
        handle = CreateFileA(device.c_str(),
                             GENERIC_READ | GENERIC_WRITE,
                             0,
                             nullptr,
                             OPEN_EXISTING,
                             0,
                             nullptr);
        if (!is_connected())
            return serial_error();
        saved_state.DCBlength = sizeof(saved_state);
        if (!GetCommState(handle, &saved_state) ||
            !GetCommTimeouts(handle, &saved_timeouts)) {
            const DWORD error = GetLastError();
            CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
            return serial_error(error);
        }
        COMMTIMEOUTS timeouts{};
        timeouts.WriteTotalTimeoutConstant = 1000;
        if (!SetCommTimeouts(handle, &timeouts)) {
            const DWORD error = GetLastError();
            close();
            return serial_error(error);
        }
        if (configure(serial_mode, rts) < 0) {
            const int error = errno;
            close();
            return fail(error);
        }
        return 0;
    }

    void close() override
    {
        if (!is_connected())
            return;
        SetCommState(handle, &saved_state);
        SetCommTimeouts(handle, &saved_timeouts);
        CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
        ignore_confirmation = false;
    }

    int flush() override
    {
        return PurgeComm(handle, PURGE_RXCLEAR) ? 0 : serial_error();
    }

    int set_direction(bool transmit)
    {
        const bool high = (rts == MODBUS_RTU_RTS_UP) == transmit;
        if (custom_rts)
            custom_rts(this, high);
        else if (!EscapeCommFunction(handle, high ? SETRTS : CLRRTS))
            return serial_error();
        return 0;
    }

    int send(const uint8_t *data, int size) override
    {
        if (!is_connected())
            return fail(ENOTCONN);
        const bool manual = rts != MODBUS_RTU_RTS_NONE;
        if (manual) {
            if (set_direction(true) < 0)
                return -1;
            std::this_thread::sleep_for(std::chrono::microseconds(rts_delay));
        }
        DWORD written = 0;
        bool success = WriteFile(handle, data, size, &written, nullptr);
        if (manual && success)
            success = FlushFileBuffers(handle);
        const DWORD error = success ? ERROR_SUCCESS : GetLastError();
        if (manual) {
            std::this_thread::sleep_for(std::chrono::microseconds(rts_delay));
            if (set_direction(false) < 0)
                return -1;
        }
        if (!success)
            return serial_error(error);
        return written == static_cast<DWORD>(size) ? size : fail(ETIMEDOUT);
    }

    int recv(uint8_t *data, int size, const timeval *timeout) override
    {
        COMMTIMEOUTS timeouts{};
        timeouts.WriteTotalTimeoutConstant = 1000;
        if (timeout) {
            // Return already buffered bytes or wait only for the next byte.
            const auto ms =
                uint64_t(timeout->tv_sec) * 1000 + (timeout->tv_usec + 999) / 1000;
            timeouts.ReadIntervalTimeout = MAXDWORD;
            timeouts.ReadTotalTimeoutMultiplier = MAXDWORD;
            timeouts.ReadTotalTimeoutConstant =
                static_cast<DWORD>(std::clamp<uint64_t>(ms, 1, MAXDWORD - 1));
        } else {
            // Wait indefinitely for the initial byte, then use the byte timeout.
            size = 1;
        }
        DWORD received = 0;
        if (!SetCommTimeouts(handle, &timeouts) ||
            !ReadFile(handle, data, size, &received, nullptr))
            return serial_error();
        return received ? static_cast<int>(received) : fail(ETIMEDOUT);
    }
};

rtu_context *serial(modbus_t *ctx)
{
    if (!ctx || ctx->kind != transport::rtu) {
        errno = EINVAL;
        return nullptr;
    }
    return static_cast<rtu_context *>(ctx);
}
} // namespace

modbus_t *modbus_new_rtu(const char *device, int baud, char parity, int bits, int stops)
{
    if (!device || !*device || baud <= 0 ||
        (parity != 'N' && parity != 'E' && parity != 'O') || bits < 5 || bits > 8 ||
        (stops != 1 && stops != 2) || (bits == 5 && stops == 2)) {
        errno = EINVAL;
        return nullptr;
    }
    try {
        return new rtu_context(device, baud, parity, bits, stops);
    } catch (const std::bad_alloc &) {
        errno = ENOMEM;
        return nullptr;
    }
}

int modbus_rtu_set_serial_mode(modbus_t *ctx, int mode)
{
    auto *port = serial(ctx);
    if (!port || (mode != MODBUS_RTU_RS232 && mode != MODBUS_RTU_RS485))
        return fail(EINVAL);
    if (port->configure(mode, port->rts) < 0)
        return -1;
    port->serial_mode = mode;
    return 0;
}

int modbus_rtu_get_serial_mode(modbus_t *ctx)
{
    auto *port = serial(ctx);
    return port ? port->serial_mode : -1;
}

int modbus_rtu_get_rts(modbus_t *ctx)
{
    auto *port = serial(ctx);
    return port ? port->rts : -1;
}

int modbus_rtu_set_rts(modbus_t *ctx, int mode)
{
    auto *port = serial(ctx);
    if (!port || mode < MODBUS_RTU_RTS_NONE || mode > MODBUS_RTU_RTS_DOWN)
        return fail(EINVAL);
    if (port->configure(port->serial_mode, mode) < 0)
        return -1;
    port->rts = mode;
    return 0;
}

int modbus_rtu_set_custom_rts(modbus_t *ctx, void (*set_rts)(modbus_t *, int))
{
    auto *port = serial(ctx);
    if (!port || !set_rts)
        return fail(EINVAL);
    port->custom_rts = set_rts;
    return 0;
}

int modbus_rtu_get_rts_delay(modbus_t *ctx)
{
    auto *port = serial(ctx);
    return port ? port->rts_delay : -1;
}

int modbus_rtu_set_rts_delay(modbus_t *ctx, int us)
{
    auto *port = serial(ctx);
    if (!port || us < 0)
        return fail(EINVAL);
    port->rts_delay = us;
    return 0;
}
