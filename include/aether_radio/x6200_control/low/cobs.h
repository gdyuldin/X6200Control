/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2026 Georgy Dyuldin aka R2RFE
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define X6200_COBS_MAX_ENCODED(len) ((len) + ((len) / 254u) + 1u)

/* Encoded bytes never contain 0x00; the caller appends the frame delimiter.
 * Returns the encoded length, or -1 if it would not fit in dst_size. */
ssize_t x6200_cobs_encode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_size);

/* Returns the decoded length, or -1 for a malformed or oversized frame. */
ssize_t x6200_cobs_decode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_size);