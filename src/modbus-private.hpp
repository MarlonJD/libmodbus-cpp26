/*
 * Copyright © Stéphane Raimbault <stephane.raimbault@gmail.com>
 * Modified 2026-12-25 for the Windows C++26 port.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#pragma once

#include <cerrno>
#include <cstdint>
#include <modbus/modbus.h>
#include <windows.h>
#include <winsock2.h>

static_assert(__cplusplus > 202302L, "Build libmodbus with -std=c++26");

enum class transport {
    tcp,
    tcp_pi,
    rtu
};

enum msg_type_t {
    MSG_INDICATION,
    MSG_CONFIRMATION
};

struct sft_t {
    int slave;
    int function;
    int t_id;
};

struct modbus_context {
    explicit modbus_context(transport type)
        : kind(type),
          header_length(type == transport::rtu ? 1 : 7),
          checksum_length(type == transport::rtu ? 2 : 0),
          max_adu_length(type == transport::rtu ? MODBUS_RTU_MAX_ADU_LENGTH
                                                : MODBUS_TCP_MAX_ADU_LENGTH),
          slave(type == transport::rtu ? -1 : MODBUS_TCP_SLAVE)
    {
    }

    virtual ~modbus_context() = default;
    modbus_context(const modbus_context &) = delete;
    modbus_context &operator=(const modbus_context &) = delete;

    const transport kind;
    const int header_length;
    const int checksum_length;
    const int max_adu_length;
    int slave;
    bool debug = false;
    unsigned error_recovery = MODBUS_ERROR_RECOVERY_NONE;
    unsigned quirks = MODBUS_QUIRK_NONE;
    timeval response_timeout{0, 500000};
    timeval byte_timeout{0, 500000};
    timeval indication_timeout{};

    int build_request_basis(int function, int address, int count, uint8_t *request);
    virtual int build_response_basis(const sft_t *header, uint8_t *response) = 0;
    virtual int get_response_tid(const uint8_t *request) const = 0;
    virtual int send_msg_pre(uint8_t *message, int length) = 0;
    virtual int check_integrity(const uint8_t *message, int length) = 0;
    virtual int pre_check_confirmation(const uint8_t *request,
                                       const uint8_t *response) = 0;
    virtual int connect() = 0;
    virtual bool is_connected() const = 0;
    virtual void close() = 0;
    virtual int flush() = 0;
    virtual int send(const uint8_t *data, int size) = 0;
    virtual int recv(uint8_t *data, int size, const timeval *timeout) = 0;
    virtual int receive(uint8_t *request);

  private:
    uint16_t transaction_id = 0;
};

int receive_msg(modbus_t *ctx, uint8_t *msg, msg_type_t type);

inline int fail(int code)
{
    errno = code;
    return -1;
}
