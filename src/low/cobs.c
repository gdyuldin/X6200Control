/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2026 Georgy Dyuldin aka R2RFE
 */

#include "aether_radio/x6200_control/low/cobs.h"

#include <string.h>

ssize_t x6200_cobs_encode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_size)
{
    size_t out = 0;
    size_t code_idx = 0;
    uint8_t code = 1;

    if (dst_size == 0)
        return -1;

    dst[out++] = 0;

    for (size_t i = 0; i < len; i++) {
        if (src[i] == 0) {
            dst[code_idx] = code;
            if (out >= dst_size)
                return -1;
            code_idx = out++;
            code = 1;
        } else {
            if (out >= dst_size)
                return -1;
            dst[out++] = src[i];
            if (++code == 0xFF) {
                dst[code_idx] = code;
                if (out >= dst_size)
                    return -1;
                code_idx = out++;
                code = 1;
            }
        }
    }

    dst[code_idx] = code;

    return (ssize_t)out;
}

ssize_t x6200_cobs_decode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_size)
{
    size_t in = 0;
    size_t out = 0;

    while (in < len) {
        uint8_t code = src[in++];

        /* 0x00 is the frame delimiter and never appears inside an encoded frame. */
        if (code == 0)
            return -1;

        size_t run = code - 1;

        if (in + run > len)
            return -1;
        if (out + run > dst_size)
            return -1;

        memcpy(dst + out, src + in, run);
        out += run;
        in += run;

        if (code < 0xFF && in < len) {
            if (out >= dst_size)
                return -1;
            dst[out++] = 0;
        }
    }

    return (ssize_t)out;
}