/*
 * Copyright © Stéphane Raimbault <stephane.raimbault@gmail.com>
 * Modified 2026-12-26 for the Windows C++26 port.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "modbus-private.hpp"
#include <ws2tcpip.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

namespace
{
static_assert(sizeof(modbus_socket_t) == sizeof(SOCKET));
static_assert(MODBUS_INVALID_SOCKET == INVALID_SOCKET);

int socket_error(int code = WSAGetLastError())
{
    switch (code) {
    case WSAEACCES:
        return fail(EACCES);
    case WSAEADDRINUSE:
        return fail(EADDRINUSE);
    case WSAEADDRNOTAVAIL:
        return fail(EADDRNOTAVAIL);
    case WSAECONNREFUSED:
        return fail(ECONNREFUSED);
    case WSAECONNRESET:
        return fail(ECONNRESET);
    case WSAECONNABORTED:
        return fail(ECONNABORTED);
    case WSAENETUNREACH:
        return fail(ENETUNREACH);
    case WSAEHOSTUNREACH:
        return fail(EHOSTUNREACH);
    case WSAETIMEDOUT:
        return fail(ETIMEDOUT);
    case WSAENOTSOCK:
    case WSAENOTCONN:
    case WSAESHUTDOWN:
        return fail(ENOTCONN);
    case WSAEWOULDBLOCK:
        return fail(EAGAIN);
    case WSAEINVAL:
    case WSAHOST_NOT_FOUND:
    case WSANO_DATA:
        return fail(EINVAL);
    default:
        return fail(EIO);
    }
}

int configure_socket(SOCKET socket)
{
    const int enabled = 1;
    u_long nonblocking = 1;
    if (setsockopt(socket,
                   IPPROTO_TCP,
                   TCP_NODELAY,
                   reinterpret_cast<const char *>(&enabled),
                   sizeof(enabled)) ||
        ioctlsocket(socket, FIONBIO, &nonblocking))
        return socket_error();
    return 0;
}

// Winsock stores handles in an array. FD_SETSIZE limits its entry count.
// A failed connect signals exceptfds.
int wait_socket(SOCKET s, bool write, const timeval *timeout)
{
    fd_set ready{}, except{};
    FD_SET(s, &ready);
    FD_SET(s, &except);
    const int rc = ::select(0,
                            write ? nullptr : &ready,
                            write ? &ready : nullptr,
                            write ? &except : nullptr,
                            timeout);
    if (rc == SOCKET_ERROR)
        return socket_error();
    if (rc == 0)
        return fail(ETIMEDOUT);
    if (write && FD_ISSET(s, &except)) {
        int error = 0;
        int length = sizeof(error);
        if (getsockopt(
                s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &length))
            return socket_error();
        return socket_error(error ? error : WSAECONNREFUSED);
    }
    return 0;
}

struct tcp_context final : modbus_context {
    std::string node;
    std::string service;
    SOCKET socket = INVALID_SOCKET;

    tcp_context(transport kind, const char *host, const char *port)
        : modbus_context(kind),
          node(host ? host : ""),
          service(port && *port ? port : "502")
    {
    }

    ~tcp_context() override
    {
        close();
        WSACleanup();
    }

    int build_response_basis(const sft_t *header, uint8_t *out) override
    {
        out[0] = header->t_id >> 8;
        out[1] = header->t_id & 0xff;
        out[2] = out[3] = 0;
        out[6] = header->slave;
        out[7] = header->function;
        return 8;
    }

    int get_response_tid(const uint8_t *req) const override
    {
        return (req[0] << 8) | req[1];
    }

    int send_msg_pre(uint8_t *msg, int length) override
    {
        msg[4] = (length - 6) >> 8;
        msg[5] = (length - 6) & 0xff;
        return length;
    }

    int check_integrity(const uint8_t *msg, int length) override
    {
        return (msg[2] || msg[3]) ? fail(EMBBADDATA) : length;
    }

    int pre_check_confirmation(const uint8_t *req, const uint8_t *rsp) override
    {
        if (get_response_tid(req) != get_response_tid(rsp))
            return fail(EMBBADDATA);
        if (req[6] != rsp[6])
            return fail(EMBBADSLAVE);
        return 0;
    }

    int connect_to(SOCKET s, const addrinfo &address) const
    {
        if (configure_socket(s) < 0)
            return -1;
        if (::connect(s, address.ai_addr, static_cast<int>(address.ai_addrlen)) == 0)
            return 0;
        const int error = WSAGetLastError();
        if (error != WSAEWOULDBLOCK && error != WSAEINPROGRESS)
            return socket_error(error);
        return wait_socket(s, true, &response_timeout);
    }

    SOCKET open_socket(bool passive, int backlog) const
    {
        addrinfo hints{};
        hints.ai_family = kind == transport::tcp ? AF_INET : AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        hints.ai_flags = passive ? AI_PASSIVE : 0;
        if (kind == transport::tcp && !node.empty())
            hints.ai_flags |= AI_NUMERICHOST;
        if (debug)
            printf("%s [%s]:%s\n",
                   passive ? "Listening on" : "Connecting to",
                   node.c_str(),
                   service.c_str());
        addrinfo *list = nullptr;
        int rc = getaddrinfo(
            node.empty() ? nullptr : node.c_str(), service.c_str(), &hints, &list);
        if (rc != 0) {
            socket_error(rc);
            return INVALID_SOCKET;
        }
        std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(list, freeaddrinfo);
        for (auto *addr = list; addr; addr = addr->ai_next) {
            const SOCKET s =
                ::socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
            if (s == INVALID_SOCKET) {
                socket_error();
                continue;
            }
            if (passive) {
                if (::bind(s, addr->ai_addr, static_cast<int>(addr->ai_addrlen)) == 0 &&
                    ::listen(s, backlog) == 0)
                    return s;
                socket_error();
            } else if (connect_to(s, *addr) == 0) {
                return s;
            }
            closesocket(s);
        }
        return INVALID_SOCKET;
    }

    int connect() override
    {
        const SOCKET connected = open_socket(false, 0);
        if (connected == INVALID_SOCKET)
            return -1;
        close();
        socket = connected;
        return 0;
    }

    bool is_connected() const override
    {
        return socket != INVALID_SOCKET;
    }

    void close() override
    {
        if (is_connected()) {
            shutdown(socket, SD_BOTH);
            closesocket(std::exchange(socket, INVALID_SOCKET));
        }
    }

    int send(const uint8_t *data, int size) override
    {
        if (!is_connected())
            return fail(ENOTCONN);
        int sent = 0;
        while (sent < size) {
            const int n = ::send(
                socket, reinterpret_cast<const char *>(data + sent), size - sent, 0);
            if (n == SOCKET_ERROR) {
                const int error = WSAGetLastError();
                if (error != WSAEWOULDBLOCK)
                    return socket_error(error);
                if (wait_socket(socket, true, &response_timeout) < 0)
                    return -1;
            } else if (n == 0) {
                return fail(ECONNRESET);
            } else {
                sent += n;
            }
        }
        return sent;
    }

    int recv(uint8_t *data, int size, const timeval *timeout) override
    {
        if (wait_socket(socket, false, timeout) < 0)
            return -1;
        const int n = ::recv(socket, reinterpret_cast<char *>(data), size, 0);
        return n == SOCKET_ERROR ? socket_error() : n;
    }

    int flush() override
    {
        if (!is_connected())
            return fail(ENOTCONN);
        u_long pending = 0;
        if (ioctlsocket(socket, FIONREAD, &pending))
            return socket_error();
        if (pending > INT_MAX)
            return fail(EOVERFLOW);
        char discard[MODBUS_TCP_MAX_ADU_LENGTH];
        int read = 0;
        while (read < static_cast<int>(pending)) {
            const int count = (std::min) (static_cast<int>(sizeof(discard)),
                                          static_cast<int>(pending) - read);
            int n = ::recv(socket, discard, count, 0);
            if (n == SOCKET_ERROR)
                return socket_error();
            if (!n)
                break;
            read += n;
        }
        return read;
    }
};

modbus_t *new_tcp(transport type, const char *node, const char *service)
{
    WSADATA data{};
    if (const int error = WSAStartup(MAKEWORD(2, 2), &data)) {
        socket_error(error);
        return nullptr;
    }
    try {
        return new tcp_context(type, node, service);
    } catch (const std::bad_alloc &) {
        WSACleanup();
        errno = ENOMEM;
        return nullptr;
    }
}

SOCKET listen_on(modbus_t *ctx, transport kind, int backlog)
{
    if (!ctx || ctx->kind != kind || backlog < 1) {
        errno = EINVAL;
        return INVALID_SOCKET;
    }
    return static_cast<tcp_context *>(ctx)->open_socket(true, backlog);
}

SOCKET accept_on(modbus_t *ctx, transport kind, const modbus_socket_t *listener)
{
    if (!ctx || ctx->kind != kind || !listener || *listener == INVALID_SOCKET) {
        errno = EINVAL;
        return INVALID_SOCKET;
    }
    const SOCKET accepted = ::accept(*listener, nullptr, nullptr);
    if (accepted == INVALID_SOCKET) {
        socket_error();
        return INVALID_SOCKET;
    }
    if (configure_socket(accepted) < 0) {
        closesocket(accepted);
        return INVALID_SOCKET;
    }
    modbus_set_socket(ctx, accepted);
    return accepted;
}
} // namespace

modbus_t *modbus_new_tcp(const char *ip, int port)
{
    in_addr parsed{};
    if (port < 0 || port > 65535 || (ip && inet_pton(AF_INET, ip, &parsed) != 1)) {
        errno = EINVAL;
        return nullptr;
    }
    char service[6];
    std::snprintf(service, sizeof(service), "%d", port);
    return new_tcp(transport::tcp, ip, service);
}

modbus_t *modbus_new_tcp_pi(const char *node, const char *service)
{
    return new_tcp(transport::tcp_pi, node, service);
}

modbus_socket_t modbus_tcp_listen(modbus_t *ctx, int backlog)
{
    return listen_on(ctx, transport::tcp, backlog);
}

modbus_socket_t modbus_tcp_pi_listen(modbus_t *ctx, int backlog)
{
    return listen_on(ctx, transport::tcp_pi, backlog);
}

modbus_socket_t modbus_tcp_accept(modbus_t *ctx, const modbus_socket_t *listener)
{
    return accept_on(ctx, transport::tcp, listener);
}

modbus_socket_t modbus_tcp_pi_accept(modbus_t *ctx, const modbus_socket_t *listener)
{
    return accept_on(ctx, transport::tcp_pi, listener);
}

int modbus_tcp_close_socket(modbus_socket_t socket)
{
    return closesocket(socket) == 0 ? 0 : socket_error();
}

int modbus_set_socket(modbus_t *ctx, modbus_socket_t socket)
{
    if (!ctx || ctx->kind == transport::rtu)
        return fail(EINVAL);
    static_cast<tcp_context *>(ctx)->socket = socket;
    return 0;
}

modbus_socket_t modbus_get_socket(modbus_t *ctx)
{
    if (!ctx || ctx->kind == transport::rtu) {
        errno = EINVAL;
        return INVALID_SOCKET;
    }
    return static_cast<tcp_context *>(ctx)->socket;
}
