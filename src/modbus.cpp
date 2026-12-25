/*
 * Modified 2026-12-26 for the Windows C++26 port.
 * Copyright © Stéphane Raimbault <stephane.raimbault@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * This library implements the Modbus protocol.
 * http://libmodbus.org/
 */

#include "modbus-private.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <thread>

constexpr int MSG_LENGTH_UNDEFINED = -1;
constexpr unsigned MODBUS_MAX_TABLE_SIZE = 65536;
constexpr int REPORT_SLAVE_ID = 180;

/* Exported version */
const unsigned int libmodbus_version_major = LIBMODBUS_VERSION_MAJOR;
const unsigned int libmodbus_version_minor = LIBMODBUS_VERSION_MINOR;
const unsigned int libmodbus_version_micro = LIBMODBUS_VERSION_MICRO;

constexpr int MAX_MESSAGE_LENGTH = MODBUS_MAX_ADU_LENGTH;

int modbus_context::build_request_basis(int function,
                                        int address,
                                        int count,
                                        uint8_t *request)
{
    const sft_t header{slave, function, ++transaction_id};
    int length = build_response_basis(&header, request);
    request[length++] = static_cast<uint8_t>(address >> 8);
    request[length++] = static_cast<uint8_t>(address);
    request[length++] = static_cast<uint8_t>(count >> 8);
    request[length++] = static_cast<uint8_t>(count);
    return length;
}

const char *modbus_strerror(int errnum)
{
    switch (errnum) {
    case EMBXILFUN:
        return "Illegal function";
    case EMBXILADD:
        return "Illegal data address";
    case EMBXILVAL:
        return "Illegal data value";
    case EMBXSFAIL:
        return "Slave device or server failure";
    case EMBXACK:
        return "Acknowledge";
    case EMBXSBUSY:
        return "Slave device or server is busy";
    case EMBXNACK:
        return "Negative acknowledge";
    case EMBXMEMPAR:
        return "Memory parity error";
    case EMBXGPATH:
        return "Gateway path unavailable";
    case EMBXGTAR:
        return "Target device failed to respond";
    case EMBBADCRC:
        return "Invalid CRC";
    case EMBBADDATA:
        return "Invalid data";
    case EMBBADEXC:
        return "Invalid exception code";
    case EMBMDATA:
        return "Too many data";
    case EMBBADSLAVE:
        return "Response not from requested slave";
    default:
        return strerror(errnum);
    }
}

static void error_print(modbus_t *ctx, const char *context)
{
    if (ctx->debug) {
        fprintf(stderr, "ERROR %s", modbus_strerror(errno));
        if (context != nullptr) {
            fprintf(stderr, ": %s\n", context);
        } else {
            fprintf(stderr, "\n");
        }
    }
}

static auto timeout_duration(const timeval &tv)
{
    return std::chrono::seconds(tv.tv_sec) + std::chrono::microseconds(tv.tv_usec);
}

static void sleep_response_timeout(modbus_t *ctx)
{
    std::this_thread::sleep_for(timeout_duration(ctx->response_timeout));
}

int modbus_flush(modbus_t *ctx)
{
    int rc;

    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    rc = ctx->flush();
    if (rc != -1 && ctx->debug) {
        /* Not all backends are able to return the number of bytes flushed */
        printf("Bytes flushed (%d)\n", rc);
    }
    return rc;
}

/* Computes the length of the expected response including checksum */
static int compute_response_length_from_request(modbus_t *ctx, const uint8_t *req)
{
    int length;
    const int offset = ctx->header_length;

    switch (req[offset]) {
    case MODBUS_FC_READ_COILS:
    case MODBUS_FC_READ_DISCRETE_INPUTS: {
        /* Header + nb values (code from write_bits) */
        int nb = (req[offset + 3] << 8) | req[offset + 4];
        length = 2 + (nb / 8) + ((nb % 8) ? 1 : 0);
    } break;
    case MODBUS_FC_WRITE_AND_READ_REGISTERS:
    case MODBUS_FC_READ_HOLDING_REGISTERS:
    case MODBUS_FC_READ_INPUT_REGISTERS:
        /* Header + 2 * nb values */
        length = 2 + 2 * (req[offset + 3] << 8 | req[offset + 4]);
        break;
    case MODBUS_FC_READ_EXCEPTION_STATUS:
        length = 3;
        break;
    case MODBUS_FC_REPORT_SLAVE_ID:
        /* The response is device specific (the header provides the
           length) */
        return MSG_LENGTH_UNDEFINED;
    case MODBUS_FC_MASK_WRITE_REGISTER:
        length = 7;
        break;
    default:
        length = 5;
    }

    return offset + length + ctx->checksum_length;
}

/* Sends a request/response */
static int send_msg(modbus_t *ctx, uint8_t *msg, int msg_length)
{
    int rc;
    int i;

    msg_length = ctx->send_msg_pre(msg, msg_length);

    if (ctx->debug) {
        for (i = 0; i < msg_length; i++)
            printf("[%.2X]", msg[i]);
        printf("\n");
    }

    do {
        rc = ctx->send(msg, msg_length);
        if (rc < 0) {
            const int saved = errno;
            error_print(ctx, nullptr);
            if (ctx->error_recovery & MODBUS_ERROR_RECOVERY_LINK) {
                ctx->close();
                sleep_response_timeout(ctx);
                ctx->connect();
            }
            errno = saved;
        }
    } while (rc < 0 && (ctx->error_recovery & MODBUS_ERROR_RECOVERY_LINK));

    if (rc >= 0 && rc != msg_length)
        return fail(EMBBADDATA);

    return rc;
}

int modbus_send_raw_request_tid(modbus_t *ctx,
                                const uint8_t *raw_req,
                                int raw_req_length,
                                int tid)
{
    sft_t sft;
    uint8_t req[MAX_MESSAGE_LENGTH];
    int req_length;

    if (ctx == nullptr || raw_req == nullptr) {
        errno = EINVAL;
        return -1;
    }

    if (raw_req_length < 2 || raw_req_length > (MODBUS_MAX_PDU_LENGTH + 1)) {
        /* The raw request must contain function and slave at least and
           must not be longer than the maximum pdu length plus the slave
           address. */
        errno = EINVAL;
        return -1;
    }

    sft.slave = raw_req[0];
    sft.function = raw_req[1];
    sft.t_id = tid;
    /* This response function only set the header so it's convenient here */
    req_length = ctx->build_response_basis(&sft, req);

    if (raw_req_length > 2) {
        /* Copy data after function code */
        memcpy(req + req_length, raw_req + 2, raw_req_length - 2);
        req_length += raw_req_length - 2;
    }

    return send_msg(ctx, req, req_length);
}

int modbus_send_raw_request(modbus_t *ctx, const uint8_t *raw_req, int raw_req_length)
{
    return modbus_send_raw_request_tid(ctx, raw_req, raw_req_length, 0);
}

/*
 *  ---------- Request     Indication ----------
 *  | Client | ---------------------->| Server |
 *  ---------- Confirmation  Response ----------
 */

/* Computes the length to read after the function received */
static uint8_t compute_meta_length_after_function(int function, msg_type_t msg_type)
{
    int length;

    if (msg_type == MSG_INDICATION) {
        if (function <= MODBUS_FC_WRITE_SINGLE_REGISTER) {
            length = 4;
        } else if (function == MODBUS_FC_WRITE_MULTIPLE_COILS ||
                   function == MODBUS_FC_WRITE_MULTIPLE_REGISTERS) {
            length = 5;
        } else if (function == MODBUS_FC_MASK_WRITE_REGISTER) {
            length = 6;
        } else if (function == MODBUS_FC_WRITE_AND_READ_REGISTERS) {
            length = 9;
        } else {
            /* MODBUS_FC_READ_EXCEPTION_STATUS, MODBUS_FC_REPORT_SLAVE_ID */
            length = 0;
        }
    } else {
        /* MSG_CONFIRMATION */
        switch (function) {
        case MODBUS_FC_WRITE_SINGLE_COIL:
        case MODBUS_FC_WRITE_SINGLE_REGISTER:
        case MODBUS_FC_WRITE_MULTIPLE_COILS:
        case MODBUS_FC_WRITE_MULTIPLE_REGISTERS:
            length = 4;
            break;
        case MODBUS_FC_MASK_WRITE_REGISTER:
            length = 6;
            break;
        default:
            length = 1;
        }
    }

    return length;
}

/* Computes the length to read after the meta information (address, count, etc) */
static int
compute_data_length_after_meta(modbus_t *ctx, const uint8_t *msg, msg_type_t msg_type)
{
    int function = msg[ctx->header_length];
    int length;

    if (msg_type == MSG_INDICATION) {
        switch (function) {
        case MODBUS_FC_WRITE_MULTIPLE_COILS:
        case MODBUS_FC_WRITE_MULTIPLE_REGISTERS:
            length = msg[ctx->header_length + 5];
            break;
        case MODBUS_FC_WRITE_AND_READ_REGISTERS:
            length = msg[ctx->header_length + 9];
            break;
        default:
            length = 0;
        }
    } else {
        /* MSG_CONFIRMATION */
        if (function <= MODBUS_FC_READ_INPUT_REGISTERS ||
            function == MODBUS_FC_REPORT_SLAVE_ID ||
            function == MODBUS_FC_WRITE_AND_READ_REGISTERS) {
            length = msg[ctx->header_length + 1];
        } else {
            length = 0;
        }
    }

    length += ctx->checksum_length;

    return length;
}

// Each read owns its wait. Only TCP uses select, RTU waits on its COM handle.
int receive_msg(modbus_t *ctx, uint8_t *msg, msg_type_t type)
{
    using namespace std::chrono;
    if (!ctx->is_connected())
        return fail(ENOTCONN);

    const auto initial = timeout_duration(type == MSG_INDICATION ? ctx->indication_timeout
                                                                 : ctx->response_timeout);
    const auto byte = timeout_duration(ctx->byte_timeout);
    const auto deadline = steady_clock::now() + initial;
    int length = 0;
    auto read_exact = [&](int count) {
        if (count < 0 || count > ctx->max_adu_length - length)
            return fail(EMBBADDATA);
        while (count > 0) {
            const bool between_bytes = length > 0 && byte.count() > 0;
            // For an inter-byte wait the transport owns the timeout. Once
            // Winsock signals readable, time spent scheduling the caller and
            // copying those bytes is not an additional gap on the wire.
            const bool use_deadline = !between_bytes && initial.count() > 0;
            timeval remaining{};
            const timeval *timeout = between_bytes ? &ctx->byte_timeout : nullptr;
            if (use_deadline) {
                const auto left = std::max<int64_t>(
                    0, ceil<microseconds>(deadline - steady_clock::now()).count());
                remaining = {static_cast<long>(left / 1000000),
                             static_cast<long>(left % 1000000)};
                timeout = &remaining;
            }
            const int n = use_deadline && !remaining.tv_sec && !remaining.tv_usec
                              ? fail(ETIMEDOUT)
                              : ctx->recv(msg + length, count, timeout);
            const bool expired =
                use_deadline && n >= 0 && steady_clock::now() >= deadline;
            if (expired || n <= 0) {
                const int saved = expired ? ETIMEDOUT : n == 0 ? ECONNRESET : errno;
                if (ctx->debug) {
                    fprintf(stderr,
                            "Read stopped after %d bytes (%s)\n",
                            length,
                            modbus_strerror(saved));
                }
                if (ctx->error_recovery & MODBUS_ERROR_RECOVERY_LINK) {
                    if (saved == ETIMEDOUT) {
                        // Allow the remainder of the delayed frame to arrive.
                        sleep_response_timeout(ctx);
                        ctx->flush();
                    } else {
                        ctx->close();
                        ctx->connect();
                    }
                }
                return fail(saved);
            }
            length += n;
            count -= n;
        }
        return 0;
    };

    if (read_exact(ctx->header_length + 1) < 0)
        return -1;

    const int function = msg[ctx->header_length];
    if (ctx->kind == transport::rtu) {
        if (read_exact(compute_meta_length_after_function(function, type)) < 0 ||
            read_exact(compute_data_length_after_meta(ctx, msg, type)) < 0)
            return -1;
    } else {
        // MBAP length counts the unit and function bytes we already read.
        const int remaining = ((msg[4] << 8) | msg[5]) - 2;
        if (read_exact(remaining) < 0)
            return -1;
        if (type == MSG_CONFIRMATION) {
            const int meta = compute_meta_length_after_function(function, type);
            if (remaining < meta ||
                remaining != meta + compute_data_length_after_meta(ctx, msg, type))
                return fail(EMBBADDATA);
        }
    }

    if (ctx->debug) {
        for (int i = 0; i < length; ++i)
            printf("<%.2X>", msg[i]);
        printf("\n");
    }
    return ctx->check_integrity(msg, length);
}

int modbus_context::receive(uint8_t *request)
{
    return receive_msg(this, request, MSG_INDICATION);
}

int modbus_receive(modbus_t *ctx, uint8_t *req)
{
    if (ctx == nullptr || req == nullptr) {
        errno = EINVAL;
        return -1;
    }

    return ctx->receive(req);
}

/* Receives the confirmation.

   The function shall store the read response in rsp and return the number of
   values (bits or words). Otherwise, its shall return -1 and errno is set.

   The function doesn't check the confirmation is the expected response to the
   initial request.
*/
int modbus_receive_confirmation(modbus_t *ctx, uint8_t *rsp)
{
    if (ctx == nullptr || rsp == nullptr) {
        errno = EINVAL;
        return -1;
    }

    return receive_msg(ctx, rsp, MSG_CONFIRMATION);
}

static int check_confirmation(modbus_t *ctx, uint8_t *req, uint8_t *rsp, int rsp_length)
{
    int rc;
    int rsp_length_computed;
    const unsigned int offset = ctx->header_length;

    if (rsp_length < ctx->header_length + 1 + ctx->checksum_length)
        return fail(EMBBADDATA);
    if (ctx->pre_check_confirmation(req, rsp) == -1) {
        const int saved = errno;
        if (ctx->error_recovery & MODBUS_ERROR_RECOVERY_PROTOCOL) {
            sleep_response_timeout(ctx);
            modbus_flush(ctx);
        }
        return fail(saved);
    }

    const int function = rsp[offset];
    rsp_length_computed = compute_response_length_from_request(ctx, req);

    /* Exception code */
    if (function >= 0x80) {
        if (rsp_length == (int) (offset + 2 + ctx->checksum_length) &&
            req[offset] == (rsp[offset] - 0x80)) {
            /* Valid exception code received */

            int exception_code = rsp[offset + 1];
            if (exception_code > 0 && exception_code < MODBUS_EXCEPTION_MAX) {
                errno = MODBUS_ENOBASE + exception_code;
            } else {
                errno = EMBBADEXC;
            }
            error_print(ctx, nullptr);
            return -1;
        } else {
            errno = EMBBADEXC;
            error_print(ctx, nullptr);
            return -1;
        }
    }

    /* Check length */
    if ((rsp_length == rsp_length_computed ||
         rsp_length_computed == MSG_LENGTH_UNDEFINED) &&
        function < 0x80) {
        int req_nb_value;
        int rsp_nb_value;
        bool resp_addr_ok = true;
        bool resp_data_ok = true;

        /* Check function code */
        if (function != req[offset]) {
            if (ctx->debug) {
                fprintf(
                    stderr,
                    "Received function not corresponding to the request (0x%X != 0x%X)\n",
                    function,
                    req[offset]);
            }
            if (ctx->error_recovery & MODBUS_ERROR_RECOVERY_PROTOCOL) {
                sleep_response_timeout(ctx);
                modbus_flush(ctx);
            }
            errno = EMBBADDATA;
            return -1;
        }

        /* Check the number of values is corresponding to the request */
        switch (function) {
        case MODBUS_FC_READ_COILS:
        case MODBUS_FC_READ_DISCRETE_INPUTS:
            /* Read functions, 8 values in a byte (nb
             * of values in the request and byte count in
             * the response. */
            req_nb_value = (req[offset + 3] << 8) + req[offset + 4];
            req_nb_value = (req_nb_value / 8) + ((req_nb_value % 8) ? 1 : 0);
            rsp_nb_value = rsp[offset + 1];
            break;
        case MODBUS_FC_WRITE_AND_READ_REGISTERS:
        case MODBUS_FC_READ_HOLDING_REGISTERS:
        case MODBUS_FC_READ_INPUT_REGISTERS:
            /* Read functions 1 value = 2 bytes */
            req_nb_value = (req[offset + 3] << 8) + req[offset + 4];
            rsp_nb_value = (rsp[offset + 1] / 2);
            break;
        case MODBUS_FC_MASK_WRITE_REGISTER:
            resp_data_ok = std::memcmp(req + offset + 1, rsp + offset + 1, 6) == 0;
            req_nb_value = rsp_nb_value = 1;
            break;
        case MODBUS_FC_WRITE_MULTIPLE_COILS:
        case MODBUS_FC_WRITE_MULTIPLE_REGISTERS:
            /* address in request and response must be equal */
            if ((req[offset + 1] != rsp[offset + 1]) ||
                (req[offset + 2] != rsp[offset + 2])) {
                resp_addr_ok = false;
            }
            /* N Write functions */
            req_nb_value = (req[offset + 3] << 8) + req[offset + 4];
            rsp_nb_value = (rsp[offset + 3] << 8) | rsp[offset + 4];
            break;
        case MODBUS_FC_REPORT_SLAVE_ID:
            /* Report slave ID (bytes received) */
            req_nb_value = rsp_nb_value = rsp[offset + 1];
            break;
        case MODBUS_FC_WRITE_SINGLE_COIL:
        case MODBUS_FC_WRITE_SINGLE_REGISTER:
            /* address in request and response must be equal */
            if ((req[offset + 1] != rsp[offset + 1]) ||
                (req[offset + 2] != rsp[offset + 2])) {
                resp_addr_ok = false;
            }
            /* data in request and response must be equal */
            if ((req[offset + 3] != rsp[offset + 3]) ||
                (req[offset + 4] != rsp[offset + 4])) {
                resp_data_ok = false;
            }
            /* 1 Write functions & others */
            req_nb_value = rsp_nb_value = 1;
            break;
        default:
            /* 1 Write functions & others */
            req_nb_value = rsp_nb_value = 1;
            break;
        }

        if (req_nb_value == rsp_nb_value && resp_addr_ok && resp_data_ok) {
            rc = rsp_nb_value;
        } else {
            if (ctx->debug) {
                fprintf(stderr,
                        "Received data not corresponding to the request (%d != %d)\n",
                        rsp_nb_value,
                        req_nb_value);
            }

            if (ctx->error_recovery & MODBUS_ERROR_RECOVERY_PROTOCOL) {
                sleep_response_timeout(ctx);
                modbus_flush(ctx);
            }

            errno = EMBBADDATA;
            rc = -1;
        }
    } else {
        if (ctx->debug) {
            fprintf(
                stderr,
                "Message length not corresponding to the computed length (%d != %d)\n",
                rsp_length,
                rsp_length_computed);
        }
        if (ctx->error_recovery & MODBUS_ERROR_RECOVERY_PROTOCOL) {
            sleep_response_timeout(ctx);
            modbus_flush(ctx);
        }
        errno = EMBBADDATA;
        rc = -1;
    }

    return rc;
}

static int
response_io_status(uint8_t *tab_io_status, int address, int nb, uint8_t *rsp, int offset)
{
    int shift = 0;
    /* Instead of byte (not allowed in Win32) */
    int one_byte = 0;
    int i;

    for (i = address; i < address + nb; i++) {
        one_byte |= tab_io_status[i] << shift;
        if (shift == 7) {
            /* Byte is full */
            rsp[offset++] = one_byte;
            one_byte = shift = 0;
        } else {
            shift++;
        }
    }

    if (shift != 0)
        rsp[offset++] = one_byte;

    return offset;
}

/* Build the exception response */
static int response_exception(modbus_t *ctx,
                              sft_t *sft,
                              int exception_code,
                              uint8_t *rsp,
                              unsigned int to_flush,
                              const char *format,
                              ...)
{
    int rsp_length;

    /* Print debug message */
    if (ctx->debug) {
        va_list ap;

        va_start(ap, format);
        vfprintf(stderr, format, ap);
        va_end(ap);
    }

    // A TCP frame has already been consumed up to its MBAP boundary.
    // Flushing here could discard the following pipelined request.
    if (to_flush && ctx->kind == transport::rtu) {
        sleep_response_timeout(ctx);
        modbus_flush(ctx);
    }

    /* Build exception response */
    sft->function = sft->function + 0x80;
    rsp_length = ctx->build_response_basis(sft, rsp);
    rsp[rsp_length++] = exception_code;

    return rsp_length;
}

/* Send a response to the received request.
   Analyses the request and constructs a response.

   If an error occurs, this function construct the response
   accordingly.
*/
int modbus_reply(modbus_t *ctx,
                 const uint8_t *req,
                 int req_length,
                 modbus_mapping_t *mb_mapping)
{
    unsigned int offset;
    int slave;
    int function;
    uint16_t address;
    uint8_t rsp[MAX_MESSAGE_LENGTH];
    int rsp_length = 0;
    sft_t sft;
    uint8_t meta_length;
    int data_length;

    if (ctx == nullptr || req == nullptr || mb_mapping == nullptr) {
        errno = EINVAL;
        return -1;
    }

    offset = ctx->header_length;

    /* The request must contain at least a slave address and a function code
       before they can be read. */
    if (req_length < (int) (offset + 1) || req_length > ctx->max_adu_length) {
        errno = EMBBADDATA;
        return -1;
    }

    slave = req[offset - 1];
    function = req[offset];

    /* Some function codes (eg. FC_READ_EXCEPTION_STATUS, FC_REPORT_SLAVE_ID)
       carry no address in the request PDU, so only read when available. Reading
       them is safe as it fits within MODBUS_MAX_ADU_LENGTH, it's just for
       coherency.
    */
    if (req_length >= (int) (offset + 3))
        address = (req[offset + 1] << 8) + req[offset + 2];
    else
        address = 0;

    sft.slave = slave;
    sft.function = function;
    sft.t_id = ctx->get_response_tid(req);

    /* Ensure the request is long enough to contain the meta fields (address,
       quantity, byte count...) and the declared data read by the handlers
       below. On the canonical modbus_receive() path the framing layer already
       guarantees a complete PDU; this check defends direct callers that pass a
       truncated or untrusted request to modbus_reply(). */
    meta_length = compute_meta_length_after_function(function, MSG_INDICATION);
    data_length = 0;
    if (req_length >= (int) (offset + 1 + meta_length)) {
        /* The meta fields (including the byte count) are present, so the
           declared data length can be read safely. */
        data_length = compute_data_length_after_meta(ctx, req, MSG_INDICATION);
    }
    if (req_length < (int) (offset + 1 + meta_length + data_length)) {
        rsp_length = response_exception(ctx,
                                        &sft,
                                        MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                                        rsp,
                                        TRUE,
                                        "Truncated request (length %d) for function "
                                        "0x%0X in modbus_reply\n",
                                        req_length,
                                        function);
        /* Suppress responses to broadcasts in RTU, see below. */
        if (ctx->kind == transport::rtu && slave == MODBUS_BROADCAST_ADDRESS &&
            !(ctx->quirks & MODBUS_QUIRK_REPLY_TO_BROADCAST)) {
            return 0;
        }
        return send_msg(ctx, rsp, rsp_length);
    }

    /* Data are flushed on illegal number of values errors. */
    switch (function) {
    case MODBUS_FC_READ_COILS:
    case MODBUS_FC_READ_DISCRETE_INPUTS: {
        unsigned int is_input = (function == MODBUS_FC_READ_DISCRETE_INPUTS);
        int start_bits = is_input ? mb_mapping->start_input_bits : mb_mapping->start_bits;
        int nb_bits = is_input ? mb_mapping->nb_input_bits : mb_mapping->nb_bits;
        uint8_t *tab_bits = is_input ? mb_mapping->tab_input_bits : mb_mapping->tab_bits;
        const char *const name = is_input ? "read_input_bits" : "read_bits";
        int nb = (req[offset + 3] << 8) + req[offset + 4];
        /* The mapping can be shifted to reduce memory consumption and it
           doesn't always start at address zero. */
        int mapping_address = address - start_bits;

        if (nb < 1 || MODBUS_MAX_READ_BITS < nb) {
            rsp_length = response_exception(ctx,
                                            &sft,
                                            MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                                            rsp,
                                            TRUE,
                                            "Illegal nb of values %d in %s (max %d)\n",
                                            nb,
                                            name,
                                            MODBUS_MAX_READ_BITS);
        } else if (mapping_address < 0 || (mapping_address + nb) > nb_bits) {
            rsp_length = response_exception(ctx,
                                            &sft,
                                            MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                            rsp,
                                            FALSE,
                                            "Illegal data address 0x%0X in %s\n",
                                            mapping_address < 0 ? address : address + nb,
                                            name);
        } else {
            rsp_length = ctx->build_response_basis(&sft, rsp);
            rsp[rsp_length++] = (nb / 8) + ((nb % 8) ? 1 : 0);
            rsp_length =
                response_io_status(tab_bits, mapping_address, nb, rsp, rsp_length);
        }
    } break;
    case MODBUS_FC_READ_HOLDING_REGISTERS:
    case MODBUS_FC_READ_INPUT_REGISTERS: {
        unsigned int is_input = (function == MODBUS_FC_READ_INPUT_REGISTERS);
        int start_registers =
            is_input ? mb_mapping->start_input_registers : mb_mapping->start_registers;
        int nb_registers =
            is_input ? mb_mapping->nb_input_registers : mb_mapping->nb_registers;
        uint16_t *tab_registers =
            is_input ? mb_mapping->tab_input_registers : mb_mapping->tab_registers;
        const char *const name = is_input ? "read_input_registers" : "read_registers";
        int nb = (req[offset + 3] << 8) + req[offset + 4];
        /* The mapping can be shifted to reduce memory consumption and it
           doesn't always start at address zero. */
        int mapping_address = address - start_registers;

        if (nb < 1 || MODBUS_MAX_READ_REGISTERS < nb) {
            rsp_length = response_exception(ctx,
                                            &sft,
                                            MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                                            rsp,
                                            TRUE,
                                            "Illegal nb of values %d in %s (max %d)\n",
                                            nb,
                                            name,
                                            MODBUS_MAX_READ_REGISTERS);
        } else if (mapping_address < 0 || (mapping_address + nb) > nb_registers) {
            rsp_length = response_exception(ctx,
                                            &sft,
                                            MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                            rsp,
                                            FALSE,
                                            "Illegal data address 0x%0X in %s\n",
                                            mapping_address < 0 ? address : address + nb,
                                            name);
        } else {
            int i;

            rsp_length = ctx->build_response_basis(&sft, rsp);
            rsp[rsp_length++] = nb << 1;
            for (i = mapping_address; i < mapping_address + nb; i++) {
                rsp[rsp_length++] = tab_registers[i] >> 8;
                rsp[rsp_length++] = tab_registers[i] & 0xFF;
            }
        }
    } break;
    case MODBUS_FC_WRITE_SINGLE_COIL: {
        int mapping_address = address - mb_mapping->start_bits;

        if (mapping_address < 0 || mapping_address >= mb_mapping->nb_bits) {
            rsp_length = response_exception(ctx,
                                            &sft,
                                            MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                            rsp,
                                            FALSE,
                                            "Illegal data address 0x%0X in write bit\n",
                                            address);
            break;
        }

        /* This check is only done here to ensure using memcpy is safe. */
        rsp_length = compute_response_length_from_request(ctx, req);
        if (rsp_length != req_length) {
            /* Bad use of modbus_reply */
            rsp_length = response_exception(
                ctx,
                &sft,
                MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                rsp,
                FALSE,
                "Invalid request length in modbus_reply to write bit (%d)\n",
                req_length);
            break;
        }

        /* Don't copy the CRC, if any, it will be computed later (even if identical to the
         * request) */
        rsp_length -= ctx->checksum_length;

        int data = (req[offset + 3] << 8) + req[offset + 4];
        if (data == 0xFF00 || data == 0x0) {
            /* Apply the change to mapping */
            mb_mapping->tab_bits[mapping_address] = data ? 1 : 0;
            /* Prepare response */
            memcpy(rsp, req, rsp_length);
        } else {
            rsp_length = response_exception(
                ctx,
                &sft,
                MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                rsp,
                FALSE,
                "Illegal data value 0x%0X in write_bit request at address %0X\n",
                data,
                address);
        }
    } break;
    case MODBUS_FC_WRITE_SINGLE_REGISTER: {
        int mapping_address = address - mb_mapping->start_registers;

        if (mapping_address < 0 || mapping_address >= mb_mapping->nb_registers) {
            rsp_length =
                response_exception(ctx,
                                   &sft,
                                   MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                   rsp,
                                   FALSE,
                                   "Illegal data address 0x%0X in write_register\n",
                                   address);
            break;
        }

        rsp_length = compute_response_length_from_request(ctx, req);
        if (rsp_length != req_length) {
            /* Bad use of modbus_reply */
            rsp_length = response_exception(
                ctx,
                &sft,
                MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                rsp,
                FALSE,
                "Invalid request length in modbus_reply to write register (%d)\n",
                req_length);
            break;
        }
        int data = (req[offset + 3] << 8) + req[offset + 4];

        mb_mapping->tab_registers[mapping_address] = data;

        rsp_length -= ctx->checksum_length;
        memcpy(rsp, req, rsp_length);
    } break;
    case MODBUS_FC_WRITE_MULTIPLE_COILS: {
        int nb = (req[offset + 3] << 8) + req[offset + 4];
        int nb_bits = req[offset + 5];
        int mapping_address = address - mb_mapping->start_bits;

        if (nb < 1 || MODBUS_MAX_WRITE_BITS < nb || nb_bits * 8 < nb) {
            /* May be the indication has been truncated on reading because of
             * invalid address (eg. nb is 0 but the request contains values to
             * write) so it's necessary to flush. */
            rsp_length =
                response_exception(ctx,
                                   &sft,
                                   MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                                   rsp,
                                   TRUE,
                                   "Illegal number of values %d in write_bits (max %d)\n",
                                   nb,
                                   MODBUS_MAX_WRITE_BITS);
        } else if (mapping_address < 0 || (mapping_address + nb) > mb_mapping->nb_bits) {
            rsp_length = response_exception(ctx,
                                            &sft,
                                            MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                            rsp,
                                            FALSE,
                                            "Illegal data address 0x%0X in write_bits\n",
                                            mapping_address < 0 ? address : address + nb);
        } else {
            /* 6 = byte count */
            modbus_set_bits_from_bytes(
                mb_mapping->tab_bits, mapping_address, nb, &req[offset + 6]);

            rsp_length = ctx->build_response_basis(&sft, rsp);
            /* 4 to copy the bit address (2) and the quantity of bits */
            memcpy(rsp + rsp_length, req + rsp_length, 4);
            rsp_length += 4;
        }
    } break;
    case MODBUS_FC_WRITE_MULTIPLE_REGISTERS: {
        int nb = (req[offset + 3] << 8) + req[offset + 4];
        int nb_bytes = req[offset + 5];
        int mapping_address = address - mb_mapping->start_registers;

        if (nb < 1 || MODBUS_MAX_WRITE_REGISTERS < nb || nb_bytes != nb * 2) {
            rsp_length = response_exception(
                ctx,
                &sft,
                MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                rsp,
                TRUE,
                "Illegal number of values %d in write_registers (max %d)\n",
                nb,
                MODBUS_MAX_WRITE_REGISTERS);
        } else if (mapping_address < 0 ||
                   (mapping_address + nb) > mb_mapping->nb_registers) {
            rsp_length =
                response_exception(ctx,
                                   &sft,
                                   MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                   rsp,
                                   FALSE,
                                   "Illegal data address 0x%0X in write_registers\n",
                                   mapping_address < 0 ? address : address + nb);
        } else {
            int i, j;
            for (i = mapping_address, j = 6; i < mapping_address + nb; i++, j += 2) {
                /* 6 and 7 = first value */
                mb_mapping->tab_registers[i] =
                    (req[offset + j] << 8) + req[offset + j + 1];
            }

            rsp_length = ctx->build_response_basis(&sft, rsp);
            /* 4 to copy the address (2) and the no. of registers */
            memcpy(rsp + rsp_length, req + rsp_length, 4);
            rsp_length += 4;
        }
    } break;
    case MODBUS_FC_REPORT_SLAVE_ID: {
        size_t str_len;
        int byte_count_pos;

        rsp_length = ctx->build_response_basis(&sft, rsp);
        /* Skip byte count for now */
        byte_count_pos = rsp_length++;
        rsp[rsp_length++] = REPORT_SLAVE_ID;
        /* Run indicator status to ON */
        rsp[rsp_length++] = 0xFF;
        /* LMB + length of LIBMODBUS_VERSION_STRING */
        str_len = 3 + strlen(LIBMODBUS_VERSION_STRING);
        memcpy(rsp + rsp_length, "LMB" LIBMODBUS_VERSION_STRING, str_len);
        rsp_length += static_cast<int>(str_len);
        rsp[byte_count_pos] = rsp_length - byte_count_pos - 1;
    } break;
    case MODBUS_FC_READ_EXCEPTION_STATUS:
        rsp_length =
            response_exception(ctx,
                               &sft,
                               MODBUS_EXCEPTION_ILLEGAL_FUNCTION,
                               rsp,
                               TRUE,
                               "Unsupported function: READ EXCEPTION STATUS (0x07)\n");
        break;
    case MODBUS_FC_MASK_WRITE_REGISTER: {
        int mapping_address = address - mb_mapping->start_registers;

        if (mapping_address < 0 || mapping_address >= mb_mapping->nb_registers) {
            rsp_length =
                response_exception(ctx,
                                   &sft,
                                   MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                                   rsp,
                                   FALSE,
                                   "Illegal data address 0x%0X in write_register\n",
                                   address);
        } else {
            uint16_t data;
            uint16_t and_mask = (req[offset + 3] << 8) + req[offset + 4];
            uint16_t or_mask = (req[offset + 5] << 8) + req[offset + 6];

            rsp_length = compute_response_length_from_request(ctx, req);
            if (rsp_length != req_length) {
                /* Bad use of modbus_reply */
                rsp_length = response_exception(ctx,
                                                &sft,
                                                MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                                                rsp,
                                                FALSE,
                                                "Invalid request length in modbus_reply "
                                                "to mask write register (%d)\n",
                                                req_length);
                break;
            }

            data = mb_mapping->tab_registers[mapping_address];
            data = (data & and_mask) | (or_mask & (~and_mask));
            mb_mapping->tab_registers[mapping_address] = data;

            rsp_length -= ctx->checksum_length;
            memcpy(rsp, req, rsp_length);
        }
    } break;
    case MODBUS_FC_WRITE_AND_READ_REGISTERS: {
        int nb = (req[offset + 3] << 8) + req[offset + 4];
        uint16_t address_write = (req[offset + 5] << 8) + req[offset + 6];
        int nb_write = (req[offset + 7] << 8) + req[offset + 8];
        int nb_write_bytes = req[offset + 9];
        int mapping_address = address - mb_mapping->start_registers;
        int mapping_address_write = address_write - mb_mapping->start_registers;

        if (nb_write < 1 || MODBUS_MAX_WR_WRITE_REGISTERS < nb_write || nb < 1 ||
            MODBUS_MAX_WR_READ_REGISTERS < nb || nb_write_bytes != nb_write * 2) {
            rsp_length = response_exception(
                ctx,
                &sft,
                MODBUS_EXCEPTION_ILLEGAL_DATA_VALUE,
                rsp,
                TRUE,
                "Illegal nb of values (W%d, R%d) in write_and_read_registers (max W%d, "
                "R%d)\n",
                nb_write,
                nb,
                MODBUS_MAX_WR_WRITE_REGISTERS,
                MODBUS_MAX_WR_READ_REGISTERS);
        } else if (mapping_address < 0 ||
                   (mapping_address + nb) > mb_mapping->nb_registers ||
                   mapping_address_write < 0 ||
                   (mapping_address_write + nb_write) > mb_mapping->nb_registers) {
            rsp_length = response_exception(
                ctx,
                &sft,
                MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                rsp,
                FALSE,
                "Illegal data read address 0x%0X or write address 0x%0X "
                "write_and_read_registers\n",
                mapping_address < 0 ? address : address + nb,
                mapping_address_write < 0 ? address_write : address_write + nb_write);
        } else {
            int i, j;
            rsp_length = ctx->build_response_basis(&sft, rsp);
            rsp[rsp_length++] = nb << 1;

            /* Write first.
               10 and 11 are the offset of the first values to write */
            for (i = mapping_address_write, j = 10; i < mapping_address_write + nb_write;
                 i++, j += 2) {
                mb_mapping->tab_registers[i] =
                    (req[offset + j] << 8) + req[offset + j + 1];
            }

            /* and read the data for the response */
            for (i = mapping_address; i < mapping_address + nb; i++) {
                rsp[rsp_length++] = mb_mapping->tab_registers[i] >> 8;
                rsp[rsp_length++] = mb_mapping->tab_registers[i] & 0xFF;
            }
        }
    } break;

    default:
        rsp_length = response_exception(ctx,
                                        &sft,
                                        MODBUS_EXCEPTION_ILLEGAL_FUNCTION,
                                        rsp,
                                        TRUE,
                                        "Unknown Modbus function code: 0x%0X\n",
                                        function);
        break;
    }

    /* Suppress any responses in RTU when the request was a broadcast, excepted when
     * quirk is enabled. */
    if (ctx->kind == transport::rtu && slave == MODBUS_BROADCAST_ADDRESS &&
        !(ctx->quirks & MODBUS_QUIRK_REPLY_TO_BROADCAST)) {
        return 0;
    }
    return send_msg(ctx, rsp, rsp_length);
}

int modbus_reply_exception(modbus_t *ctx, const uint8_t *req, unsigned int exception_code)
{
    unsigned int offset;
    int slave;
    int function;
    uint8_t rsp[MAX_MESSAGE_LENGTH];
    int rsp_length;
    sft_t sft;

    if (ctx == nullptr || req == nullptr) {
        errno = EINVAL;
        return -1;
    }

    offset = ctx->header_length;
    slave = req[offset - 1];
    function = req[offset];

    sft.slave = slave;
    sft.function = function | 0x80;
    sft.t_id = ctx->get_response_tid(req);
    rsp_length = ctx->build_response_basis(&sft, rsp);

    /* Positive exception code */
    if (exception_code > 0 && exception_code < MODBUS_EXCEPTION_MAX) {
        rsp[rsp_length++] = exception_code;
        return send_msg(ctx, rsp, rsp_length);
    } else {
        errno = EINVAL;
        return -1;
    }
}

/* Forward a request received on one context to another and relay the response back.
   This function is useful to implement a Modbus gateway/proxy that bridges
   two different backends (eg. TCP to RTU). */
int modbus_proxy(modbus_t *frontend_ctx,
                 modbus_t *backend_ctx,
                 const uint8_t *req,
                 int req_length)
{
    int rc;
    int frontend_header_length;
    int frontend_checksum_length;
    int backend_header_length;
    int backend_checksum_length;
    int pdu_length;
    uint8_t backend_req[MAX_MESSAGE_LENGTH];
    int backend_req_length;
    uint8_t backend_rsp[MAX_MESSAGE_LENGTH];
    int backend_rsp_length;
    uint8_t frontend_rsp[MAX_MESSAGE_LENGTH];
    int frontend_rsp_length;
    sft_t sft;

    if (frontend_ctx == nullptr || backend_ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    if (req == nullptr || req_length < 1) {
        errno = EINVAL;
        return -1;
    }

    frontend_header_length = frontend_ctx->header_length;
    frontend_checksum_length = frontend_ctx->checksum_length;
    backend_header_length = backend_ctx->header_length;
    backend_checksum_length = backend_ctx->checksum_length;

    /* Extract the PDU (slave + function + data) from the frontend request.
       The PDU sits between the header and the checksum. */
    pdu_length = req_length - frontend_header_length - frontend_checksum_length;
    if (pdu_length < 1 || pdu_length > MODBUS_MAX_PDU_LENGTH) {
        errno = EMBBADDATA;
        return -1;
    }

    /* Set the slave address on the backend context */
    rc = modbus_set_slave(backend_ctx, req[frontend_header_length - 1]);
    if (rc == -1) {
        modbus_reply_exception(frontend_ctx, req, MODBUS_EXCEPTION_GATEWAY_PATH);
        return -1;
    }

    /* Build a raw request for the backend from the PDU.
       The raw request for modbus_send_raw_request is: slave + function + data
       (ie. the PDU from the frontend request, starting at header_length - 1).
       pdu_length is bounded above by the check on MODBUS_MAX_PDU_LENGTH, so
       pdu_length + 1 always fits in backend_req[MAX_MESSAGE_LENGTH]. */
    memcpy(backend_req, req + frontend_header_length - 1, pdu_length + 1);
    backend_req_length = pdu_length + 1;

    /* Keep the transaction ID of the frontend request to restore it in the
       response sent to the frontend */
    sft.slave = backend_req[0];
    sft.function = backend_req[1];
    sft.t_id = frontend_ctx->get_response_tid(req);

    /* Send the request to the backend device using raw request.
       modbus_send_raw_request_tid wraps the PDU into the backend framing.
       The backend request uses transaction ID 0 and the pre-check of the
       confirmation below relies on it (check_sft.t_id) */
    rc = modbus_send_raw_request_tid(backend_ctx, backend_req, backend_req_length, 0);
    if (rc == -1) {
        modbus_reply_exception(frontend_ctx, req, MODBUS_EXCEPTION_GATEWAY_PATH);
        return -1;
    }

    /* Receive the response from the backend */
    backend_rsp_length = receive_msg(backend_ctx, backend_rsp, MSG_CONFIRMATION);
    if (backend_rsp_length <= 0) {
        if (errno == ETIMEDOUT)
            modbus_reply_exception(frontend_ctx, req, MODBUS_EXCEPTION_GATEWAY_TARGET);
        else
            modbus_reply_exception(frontend_ctx, req, MODBUS_EXCEPTION_GATEWAY_PATH);
        return -1;
    }

    /* Check the backend response integrity */
    {
        uint8_t check_req[MAX_MESSAGE_LENGTH]{};
        const sft_t header{sft.slave, sft.function, 0};
        backend_ctx->build_response_basis(&header, check_req);
        rc = backend_ctx->pre_check_confirmation(check_req, backend_rsp);
        if (rc == -1) {
            modbus_reply_exception(frontend_ctx, req, MODBUS_EXCEPTION_GATEWAY_TARGET);
            return -1;
        }
    }

    /* Extract the PDU from the backend response and wrap it for the frontend.
       Backend response layout: [header][function][data...][checksum] */
    pdu_length = backend_rsp_length - backend_header_length - backend_checksum_length;
    if (pdu_length < 1) {
        modbus_reply_exception(frontend_ctx, req, MODBUS_EXCEPTION_GATEWAY_TARGET);
        return -1;
    }

    /* Build the frontend response: use the original slave and function from the
       backend response, and the transaction ID from the frontend request. */
    sft.slave = backend_rsp[backend_header_length - 1];
    sft.function = backend_rsp[backend_header_length];
    /* sft.t_id was already set from the frontend request above */

    frontend_rsp_length = frontend_ctx->build_response_basis(&sft, frontend_rsp);

    /* Copy the remaining PDU data (everything after function code) */
    if (pdu_length > 1) {
        int data_length = pdu_length - 1;
        memcpy(frontend_rsp + frontend_rsp_length,
               backend_rsp + backend_header_length + 1,
               data_length);
        frontend_rsp_length += data_length;
    }

    return send_msg(frontend_ctx, frontend_rsp, frontend_rsp_length);
}

// The transport appends its own checksum or MBAP length. One exchange owns
// both frames so a failed confirmation never updates the caller's buffer.
namespace
{
struct transaction {
    modbus_t *ctx;
    uint8_t request[MODBUS_MAX_ADU_LENGTH];
    uint8_t response[MODBUS_MAX_ADU_LENGTH];
    int length;

    transaction(modbus_t *context, int function, int address, int value) : ctx(context)
    {
        length = ctx->build_request_basis(function, address, value, request);
    }

    void append(uint16_t word)
    {
        request[length++] = static_cast<uint8_t>(word >> 8);
        request[length++] = static_cast<uint8_t>(word);
    }

    void append_registers(const uint16_t *values, int count)
    {
        request[length++] = static_cast<uint8_t>(2 * count);
        for (int i = 0; i < count; ++i)
            append(values[i]);
    }

    int exchange()
    {
        if (ctx->slave < 0)
            return fail(EINVAL);
        if (send_msg(ctx, request, length) < 0)
            return -1;
        const int n = receive_msg(ctx, response, MSG_CONFIRMATION);
        if (n <= 0)
            return n == 0 ? fail(EMBBADSLAVE) : -1;
        return check_confirmation(ctx, request, response, n);
    }

    const uint8_t *payload() const
    {
        return response + ctx->header_length + 2;
    }

    int read_words(uint16_t *dest)
    {
        const int n = exchange();
        if (n < 0)
            return -1;
        const auto *bytes = payload();
        for (int i = 0; i < n; ++i)
            dest[i] = (bytes[2 * i] << 8) | bytes[2 * i + 1];
        return n;
    }
};

bool valid_range(int address, int count)
{
    return address >= 0 && address <= UINT16_MAX && count <= 65536 - address;
}

int read_bits(modbus_t *ctx, int function, int address, int count, uint8_t *dest)
{
    if (!ctx || !dest)
        return fail(EINVAL);
    if (count < 1 || count > MODBUS_MAX_READ_BITS)
        return fail(EMBXILVAL);
    if (!valid_range(address, count))
        return fail(EINVAL);
    transaction msg(ctx, function, address, count);
    if (msg.exchange() < 0)
        return -1;
    modbus_set_bits_from_bytes(dest, 0, count, msg.payload());
    return count;
}

int read_registers(modbus_t *ctx, int function, int address, int count, uint16_t *dest)
{
    if (!ctx || !dest)
        return fail(EINVAL);
    if (count < 1 || count > MODBUS_MAX_READ_REGISTERS)
        return fail(EMBXILVAL);
    if (!valid_range(address, count))
        return fail(EINVAL);
    return transaction(ctx, function, address, count).read_words(dest);
}
} // namespace

int modbus_read_bits(modbus_t *ctx, int addr, int nb, uint8_t *dest)
{
    return read_bits(ctx, MODBUS_FC_READ_COILS, addr, nb, dest);
}

int modbus_read_input_bits(modbus_t *ctx, int addr, int nb, uint8_t *dest)
{
    return read_bits(ctx, MODBUS_FC_READ_DISCRETE_INPUTS, addr, nb, dest);
}

int modbus_read_registers(modbus_t *ctx, int addr, int nb, uint16_t *dest)
{
    return read_registers(ctx, MODBUS_FC_READ_HOLDING_REGISTERS, addr, nb, dest);
}

int modbus_read_input_registers(modbus_t *ctx, int addr, int nb, uint16_t *dest)
{
    return read_registers(ctx, MODBUS_FC_READ_INPUT_REGISTERS, addr, nb, dest);
}

int modbus_write_bit(modbus_t *ctx, int addr, int status)
{
    if (!ctx || !valid_range(addr, 1))
        return fail(EINVAL);
    return transaction(ctx, MODBUS_FC_WRITE_SINGLE_COIL, addr, status ? 0xff00 : 0)
        .exchange();
}

int modbus_write_register(modbus_t *ctx, int addr, uint16_t value)
{
    if (!ctx || !valid_range(addr, 1))
        return fail(EINVAL);
    return transaction(ctx, MODBUS_FC_WRITE_SINGLE_REGISTER, addr, value).exchange();
}

int modbus_write_bits(modbus_t *ctx, int addr, int nb, const uint8_t *src)
{
    if (!ctx || !src)
        return fail(EINVAL);
    if (nb < 1 || nb > MODBUS_MAX_WRITE_BITS)
        return fail(EMBXILVAL);
    if (!valid_range(addr, nb))
        return fail(EINVAL);
    transaction msg(ctx, MODBUS_FC_WRITE_MULTIPLE_COILS, addr, nb);
    msg.request[msg.length++] = static_cast<uint8_t>((nb + 7) / 8);
    for (int i = 0; i < nb; i += 8)
        msg.request[msg.length++] = modbus_get_byte_from_bits(src, i, nb - i);
    return msg.exchange();
}

int modbus_write_registers(modbus_t *ctx, int addr, int nb, const uint16_t *src)
{
    if (!ctx || !src)
        return fail(EINVAL);
    if (nb < 1 || nb > MODBUS_MAX_WRITE_REGISTERS)
        return fail(EMBXILVAL);
    if (!valid_range(addr, nb))
        return fail(EINVAL);
    transaction msg(ctx, MODBUS_FC_WRITE_MULTIPLE_REGISTERS, addr, nb);
    msg.append_registers(src, nb);
    return msg.exchange();
}

int modbus_mask_write_register(modbus_t *ctx,
                               int addr,
                               uint16_t and_mask,
                               uint16_t or_mask)
{
    if (!ctx || !valid_range(addr, 1))
        return fail(EINVAL);
    transaction msg(ctx, MODBUS_FC_MASK_WRITE_REGISTER, addr, and_mask);
    msg.append(or_mask);
    return msg.exchange();
}

int modbus_write_and_read_registers(modbus_t *ctx,
                                    int write_addr,
                                    int write_nb,
                                    const uint16_t *src,
                                    int read_addr,
                                    int read_nb,
                                    uint16_t *dest)
{
    if (!ctx || !src || !dest || write_nb < 1 || read_nb < 1)
        return fail(EINVAL);
    if (write_nb > MODBUS_MAX_WR_WRITE_REGISTERS ||
        read_nb > MODBUS_MAX_WR_READ_REGISTERS)
        return fail(EMBXILVAL);
    if (!valid_range(write_addr, write_nb) || !valid_range(read_addr, read_nb))
        return fail(EINVAL);
    transaction msg(ctx, MODBUS_FC_WRITE_AND_READ_REGISTERS, read_addr, read_nb);
    msg.append(static_cast<uint16_t>(write_addr));
    msg.append(static_cast<uint16_t>(write_nb));
    msg.append_registers(src, write_nb);
    return msg.read_words(dest);
}

int modbus_report_slave_id(modbus_t *ctx, int max_dest, uint8_t *dest)
{
    if (!ctx || !dest || max_dest <= 0)
        return fail(EINVAL);
    transaction msg(ctx, MODBUS_FC_REPORT_SLAVE_ID, 0, 0);
    msg.length = ctx->header_length + 1;
    const int n = msg.exchange();
    if (n > 0)
        std::memcpy(dest, msg.payload(), std::min(n, max_dest));
    return n;
}

/* Define the slave number */
int modbus_set_slave(modbus_t *ctx, int slave)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    const int limit = (ctx->quirks & MODBUS_QUIRK_MAX_SLAVE) ? 255 : 247;
    if (slave < 0 ||
        (slave > limit && !(ctx->kind != transport::rtu && slave == MODBUS_TCP_SLAVE)))
        return fail(EINVAL);
    ctx->slave = slave;
    return 0;
}

int modbus_get_slave(modbus_t *ctx)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    return ctx->slave;
}

int modbus_set_error_recovery(modbus_t *ctx, modbus_error_recovery_mode error_recovery)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    ctx->error_recovery = static_cast<unsigned>(error_recovery);
    return 0;
}

/* Get the timeout interval used to wait for a response */
int modbus_get_response_timeout(modbus_t *ctx, uint32_t *to_sec, uint32_t *to_usec)
{
    if (ctx == nullptr || to_sec == nullptr || to_usec == nullptr) {
        errno = EINVAL;
        return -1;
    }

    *to_sec = ctx->response_timeout.tv_sec;
    *to_usec = ctx->response_timeout.tv_usec;
    return 0;
}

int modbus_set_response_timeout(modbus_t *ctx, uint32_t to_sec, uint32_t to_usec)
{
    if (ctx == nullptr || (to_sec == 0 && to_usec == 0) || to_sec > LONG_MAX ||
        to_usec > 999999) {
        errno = EINVAL;
        return -1;
    }

    ctx->response_timeout.tv_sec = to_sec;
    ctx->response_timeout.tv_usec = to_usec;
    return 0;
}

/* Get the timeout interval between two consecutive bytes of a message */
int modbus_get_byte_timeout(modbus_t *ctx, uint32_t *to_sec, uint32_t *to_usec)
{
    if (ctx == nullptr || to_sec == nullptr || to_usec == nullptr) {
        errno = EINVAL;
        return -1;
    }

    *to_sec = ctx->byte_timeout.tv_sec;
    *to_usec = ctx->byte_timeout.tv_usec;
    return 0;
}

int modbus_set_byte_timeout(modbus_t *ctx, uint32_t to_sec, uint32_t to_usec)
{
    /* Byte timeout can be disabled when both values are zero */
    if (ctx == nullptr || to_sec > LONG_MAX || to_usec > 999999) {
        errno = EINVAL;
        return -1;
    }

    ctx->byte_timeout.tv_sec = to_sec;
    ctx->byte_timeout.tv_usec = to_usec;
    return 0;
}

/* Get the timeout interval used by the server to wait for an indication from a client
 */
int modbus_get_indication_timeout(modbus_t *ctx, uint32_t *to_sec, uint32_t *to_usec)
{
    if (ctx == nullptr || to_sec == nullptr || to_usec == nullptr) {
        errno = EINVAL;
        return -1;
    }

    *to_sec = ctx->indication_timeout.tv_sec;
    *to_usec = ctx->indication_timeout.tv_usec;
    return 0;
}

int modbus_set_indication_timeout(modbus_t *ctx, uint32_t to_sec, uint32_t to_usec)
{
    /* Indication timeout can be disabled when both values are zero */
    if (ctx == nullptr || to_sec > LONG_MAX || to_usec > 999999) {
        errno = EINVAL;
        return -1;
    }

    ctx->indication_timeout.tv_sec = to_sec;
    ctx->indication_timeout.tv_usec = to_usec;
    return 0;
}

int modbus_get_header_length(modbus_t *ctx)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    return ctx->header_length;
}

int modbus_enable_quirks(modbus_t *ctx, unsigned int quirks_mask)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    /* Enable quirks that have a true value at their index in the mask */
    ctx->quirks |= quirks_mask;
    return 0;
}

int modbus_disable_quirks(modbus_t *ctx, unsigned int quirks_mask)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    /* Disable quirks that have a true value at ther index in the mask */
    ctx->quirks &= ~quirks_mask;
    return 0;
}

int modbus_connect(modbus_t *ctx)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    return ctx->connect();
}

void modbus_close(modbus_t *ctx)
{
    if (ctx == nullptr)
        return;

    ctx->close();
}

void modbus_free(modbus_t *ctx)
{
    delete ctx;
}

int modbus_set_debug(modbus_t *ctx, int flag)
{
    if (ctx == nullptr) {
        errno = EINVAL;
        return -1;
    }

    ctx->debug = flag != 0;
    return 0;
}

/* Allocates 4 arrays to store bits, input bits, registers and inputs
   registers. The pointers are stored in modbus_mapping structure.

   The modbus_mapping_new_start_address() function shall return the new allocated
   structure if successful. Otherwise it shall return nullptr and set errno to
   ENOMEM. */
modbus_mapping_t *modbus_mapping_new_start_address(unsigned int start_bits,
                                                   unsigned int nb_bits,
                                                   unsigned int start_input_bits,
                                                   unsigned int nb_input_bits,
                                                   unsigned int start_registers,
                                                   unsigned int nb_registers,
                                                   unsigned int start_input_registers,
                                                   unsigned int nb_input_registers)
{
    const auto valid = [](unsigned start, unsigned count) {
        return start < MODBUS_MAX_TABLE_SIZE && count <= MODBUS_MAX_TABLE_SIZE - start;
    };
    if (!valid(start_bits, nb_bits) || !valid(start_input_bits, nb_input_bits) ||
        !valid(start_registers, nb_registers) ||
        !valid(start_input_registers, nb_input_registers)) {
        errno = EINVAL;
        return nullptr;
    }

    auto *map = new (std::nothrow) modbus_mapping_t{};
    if (!map) {
        errno = ENOMEM;
        return nullptr;
    }
    map->start_bits = start_bits;
    map->nb_bits = nb_bits;
    map->start_input_bits = start_input_bits;
    map->nb_input_bits = nb_input_bits;
    map->start_registers = start_registers;
    map->nb_registers = nb_registers;
    map->start_input_registers = start_input_registers;
    map->nb_input_registers = nb_input_registers;
    if (nb_bits)
        map->tab_bits = new (std::nothrow) uint8_t[nb_bits]{};
    if (nb_input_bits)
        map->tab_input_bits = new (std::nothrow) uint8_t[nb_input_bits]{};
    if (nb_registers)
        map->tab_registers = new (std::nothrow) uint16_t[nb_registers]{};
    if (nb_input_registers)
        map->tab_input_registers = new (std::nothrow) uint16_t[nb_input_registers]{};
    if ((nb_bits && !map->tab_bits) || (nb_input_bits && !map->tab_input_bits) ||
        (nb_registers && !map->tab_registers) ||
        (nb_input_registers && !map->tab_input_registers)) {
        modbus_mapping_free(map);
        errno = ENOMEM;
        return nullptr;
    }
    return map;
}

modbus_mapping_t *modbus_mapping_new(int nb_bits,
                                     int nb_input_bits,
                                     int nb_registers,
                                     int nb_input_registers)
{
    /* Reject negative counts: they would otherwise be converted to very large
       unsigned dimensions and drive huge allocations. */
    if (nb_bits < 0 || nb_input_bits < 0 || nb_registers < 0 || nb_input_registers < 0) {
        errno = EINVAL;
        return nullptr;
    }

    return modbus_mapping_new_start_address(
        0, nb_bits, 0, nb_input_bits, 0, nb_registers, 0, nb_input_registers);
}

/* Frees the 4 arrays */
void modbus_mapping_free(modbus_mapping_t *mb_mapping)
{
    if (mb_mapping == nullptr) {
        return;
    }

    delete[] mb_mapping->tab_input_registers;
    delete[] mb_mapping->tab_registers;
    delete[] mb_mapping->tab_input_bits;
    delete[] mb_mapping->tab_bits;
    delete mb_mapping;
}
