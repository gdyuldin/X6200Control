/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg aka R1CBU
 *  Copyright (c) 2022 Rui Oliveira aka CT7ALW
 */

#define _GNU_SOURCE
#include "aether_radio/x6200_control/low/flow.h"
#include "aether_radio/x6200_control/low/crc32.h"
#include "aether_radio/x6200_control/low/uart.h"

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

/* SLIP framing used by the MCU (see slip_encode_frame @ 0x080459b4):
 *   0xC0            -> 0xDB 0xDC
 *   0xDB            -> 0xDB 0xDD
 *   frame terminator -> 0xC0
 * Every byte of the packet can be escaped, so the encoded frame is at most
 * `sizeof(x6200_flow_t) * 2 + 1` bytes long. */
#define SLIP_END     0xC0
#define SLIP_ESC     0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD

#define FLOW_ENCODED_MAX (sizeof(x6200_flow_t) * 2 + 1)
#define BUF_SIZE (FLOW_ENCODED_MAX + sizeof(x6200_flow_t))

static uint8_t *buf = NULL;
static uint8_t *buf_write = NULL;

static uint32_t prev_hkey = 0;

static const uint32_t magic = 0xAA5555AA;

bool x6200_flow_init()
{
    if (!x6200_uart_open_fd()) {
        return false;
    }
    buf = malloc(BUF_SIZE);
    buf_write = buf;

    return true;
}

AETHER_X6200CTRL_API bool x6200_flow_restart() {
    x6200_uart_close_fd();
    buf_write = buf;

    usleep(10000);

    return x6200_uart_open_fd();
}

/* SLIP-decode the bytes in [src, end) into dst. `dst` must hold the full
 * decoded packet; extra decoded bytes set *overflow (the caller rejects such
 * frames). The frame delimiter itself is not part of [src, end). */
static size_t slip_decode(const uint8_t *src, const uint8_t *end, uint8_t *dst, size_t dst_size, bool *overflow)
{
    bool escaped = false;

    size_t len = 0;
    *overflow = false;

    for (const uint8_t *p = src; p < end; p++) {
        uint8_t ch = *p;

        if (escaped) {
            escaped = false;

            if (ch == SLIP_ESC_END) {
                ch = SLIP_END;
            } else if (ch == SLIP_ESC_ESC) {
                ch = SLIP_ESC;
            }
        } else if (ch == SLIP_ESC) {
            escaped = true;
            continue;
        }

        if (len < dst_size) {
            dst[len++] = ch;
        } else {
            *overflow = true;
        }
    }

    return len;
}

static bool flow_check(x6200_flow_t *pack)
{
    uint8_t frame[sizeof(x6200_flow_t)] __attribute__((aligned(4)));

    uint8_t* read_ptr = buf;

    bool result = false;
    while (read_ptr < buf_write) {
        /* 0xC0 never appears in the payload (it is escaped), so it reliably
         * delimits frames. Keep the trailing bytes if no terminator is in
         * sight yet: they belong to a frame still being received. */
        uint8_t *end = memchr(read_ptr, SLIP_END, buf_write - read_ptr);

        if (end == NULL) {
            break;
        }

        bool overflow;
        size_t frame_len = slip_decode(read_ptr, end, frame, sizeof(frame), &overflow);

        read_ptr = end + 1;

        if (overflow || frame_len != sizeof(x6200_flow_t)) {
            continue;
        }

        x6200_flow_t *cand = (x6200_flow_t *)frame;

        if (cand->magic != magic) {
            continue;
        }

        uint32_t hkey = cand->hkey;
        uint32_t pack_crc = cand->crc;
        uint32_t crc = calc_crc32((const uint32_t*)frame, sizeof(x6200_flow_t) / 4 - 1);

        if (pack_crc != crc) {
            // Try use previous hkey
            cand->hkey = prev_hkey;
            crc = calc_crc32((const uint32_t*)frame, sizeof(x6200_flow_t) / 4 - 1);
        }

        if (pack_crc == crc) {
            memcpy((void *) pack, (void *) frame, sizeof(x6200_flow_t));
            pack->hkey = hkey;
            prev_hkey = hkey;
            result = true;
            break;
        }
    }

    if (read_ptr < buf_write) {
        uint16_t tail_len = buf_write - read_ptr;
        memmove(buf, read_ptr, tail_len);
        buf_write = buf + tail_len;
    } else {
        buf_write = buf;
    }
    return result;
}

bool x6200_flow_read(x6200_flow_t *pack)
{
    size_t buf_space = buf + BUF_SIZE - buf_write;
    size_t buf_used = buf_write - buf;
    if (buf_space < sizeof(x6200_flow_t)) {
        size_t shift = sizeof(x6200_flow_t) - buf_space;
        memmove(buf, buf + shift, buf_used - shift);
        buf_write -= shift;
    }

    ssize_t res = x6200_uart_read_wait(buf_write, sizeof(x6200_flow_t), 50);

    if (res > 0) {
        buf_write += res;

        if ((buf_write - buf) > sizeof(x6200_flow_t)) {
            return flow_check(pack);
        }
    }

    return false;
}
