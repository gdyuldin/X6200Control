/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2025 Georgy Dyuldin aka R2RFE
 */

#pragma once

#include "aether_radio/x6200_control/api.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

AETHER_X6200CTRL_API bool x6200_uart_open_fd();
AETHER_X6200CTRL_API bool x6200_uart_close_fd();

AETHER_X6200CTRL_NO_EXPORT void x6200_uart_lock();
AETHER_X6200CTRL_NO_EXPORT void x6200_uart_unlock();

/* While suspended, x6200_uart_read()/x6200_uart_read_wait() return 0 without
 * touching the port. Used to hand the UART over to the firmware updater so the
 * flow parser stops consuming bytes. x6200_uart_communicate() is not gated. */
AETHER_X6200CTRL_NO_EXPORT void x6200_uart_set_suspended(bool on);

AETHER_X6200CTRL_NO_EXPORT ssize_t x6200_uart_read(void *buf, size_t nbytes);
AETHER_X6200CTRL_NO_EXPORT ssize_t x6200_uart_read_wait(void *buf, size_t nbytes, int timeout_ms);

/* Returns after the first read once data is available, so a streaming decoder
 * does not have to wait for a fixed byte count. Drains everything already
 * queued on the port before returning, to keep the RX buffer from overflowing. */
AETHER_X6200CTRL_NO_EXPORT ssize_t x6200_uart_read_some(void *buf, size_t nbytes, int timeout_ms);

AETHER_X6200CTRL_NO_EXPORT bool x6200_uart_write_all(const void *buf, size_t nbytes);
AETHER_X6200CTRL_NO_EXPORT void x6200_uart_flush();

/* Hardware RTS/CTS flow control. Off by default; enable only if the base drives
 * RTS/CTS, otherwise writes can stall forever on a floating CTS. */
AETHER_X6200CTRL_NO_EXPORT bool x6200_uart_set_flow_control(bool on);

typedef struct
{
    uint32_t rx;
    uint32_t overrun;
    uint32_t frame;
    uint32_t parity;
    uint32_t brk;
    uint32_t buf_overrun;
} x6200_uart_errors_t;

/* Kernel RX error counters (TIOCGICOUNT). A growing overrun/buf_overrun means
 * the port is being drained too slowly and bytes are being dropped. */
AETHER_X6200CTRL_NO_EXPORT bool x6200_uart_get_errors(x6200_uart_errors_t *out);

AETHER_X6200CTRL_NO_EXPORT bool x6200_uart_communicate(char *data, size_t data_len, char *answer,
                                                       size_t answer_len, size_t wait_for_ms);
