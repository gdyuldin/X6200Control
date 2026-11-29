/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2026 Georgy Dyuldin aka R2RFE
 */

#pragma once

#include "aether_radio/x6200_control/api.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Extended audio stream, see the base firmware's
 * docs/custom-audio-protocol.md and docs/host-protocol.md.
 *
 * Control lives on the extended I2C page, data on the USART2 flow link using
 * COBS framing. The default telemetry stream is unchanged.
 */

#define X6200_EXT_MAGIC_ADDR       0x4000
#define X6200_EXT_MAGIC            "R2RFE_FW"
#define X6200_EXT_MAGIC_LEN        8u
#define X6200_EXT_LAYOUT_ADDR      0x4008
#define X6200_EXT_AUDIO_RATE_ADDR  0x400C
#define X6200_EXT_AUDIO_FRAME_ADDR 0x4010
#define X6200_EXT_WORD_NOT_SENT    0xFFFFFFFFu

/*
 * The extended page exposes one read-only block of three 32-bit little-endian
 * words: layout version at X6200_EXT_LAYOUT_ADDR, host audio sample rate at
 * X6200_EXT_AUDIO_RATE_ADDR and host audio samples per frame at
 * X6200_EXT_AUDIO_FRAME_ADDR. The layout word is the only gate: 0 means there
 * is no extended page (OEM or an older build) and the host stays on the default
 * stream; X6200_EXT_LAYOUT_VERSION means every feature below is available;
 * any other value means the page must not be used. The version is never
 * written. The host hardcodes the feature set of its own version.
 */

/*
 * Extended command block: one 32-bit word per command, written at
 * X6200_EXT_CMD_BLOCK_ADDR + cmd * 4. A word equal to the MCU shadow is not
 * reprocessed, and X6200_EXT_WORD_NOT_SENT means "not sent/skip". The words
 * are only applied while the magic page is open, see docs/mcu-protocol.md.
 */
#define X6200_EXT_CMD_BLOCK_ADDR    0x4100
#define X6200_EXT_CMD_SET_TX_FILTER 0x4100 /* cmd 0: TX band-pass filter */
#define X6200_EXT_CMD_SET_CESSB     0x4104 /* cmd 1: CESSB enable + level */
#define X6200_EXT_CMD_SET_CW_PEAK   0x4108 /* cmd 2: CW peak filter enable + Q */
#define X6200_EXT_CMD_SET_STREAM    0x410C /* cmd 3: stream framing mode */
#define X6200_EXT_CMD_SET_AUDIO     0x4110 /* cmd 4: host-audio route mask */
#define X6200_EXT_CMD_SET_DEMOD_TAP 0x4114 /* cmd 5: demod tap source */
#define X6200_EXT_CMD_SET_TELEMETRY 0x4118 /* cmd 6: telemetry profile */
#define X6200_EXT_CMD_SET_AGC       0x411C /* cmd 7: AGC noise threshold delta */

#define X6200_EXT_CMD_COUNT 8u

#define X6200_EXT_LAYOUT_VERSION 1u

/* cmd 1: the CESSB level field is a 0.1 dB value clamped to 60 (6.0 dB). */
#define X6200_CESSB_LEVEL_MAX_TENTHS 60u

/* cmd 7: noise threshold delta in dB, clamped to 50. */
#define X6200_AGC_THRESHOLD_MAX 50u

/*
 * COBS adds at most one byte per 254 and the frame is terminated by 0x00.
 * The payload bound is generous enough for the current 552-byte telemetry
 * packet and a future larger one, as well as multi-kilobyte audio frames.
 */
#define X6200_EXT_MAX_PAYLOAD  4096u
#define X6200_EXT_MAX_FRAME_SAMPLES ((X6200_EXT_MAX_PAYLOAD - 2u) / 2u)
#define X6200_EXT_MAX_ENCODED(n) ((n) + ((n) / 254u) + 1u)
#define X6200_TELEM_CHUNK_HEADER  4u

typedef struct
{
    uint32_t layout_version;
    uint32_t audio_sample_rate;
    uint32_t audio_frame_samples;
} x6200_ext_caps_t;

static inline bool x6200_ext_caps_valid(const x6200_ext_caps_t *caps)
{
    return caps != NULL && caps->layout_version == X6200_EXT_LAYOUT_VERSION &&
           caps->audio_sample_rate != 0 && caps->audio_frame_samples != 0 &&
           caps->audio_frame_samples <= X6200_EXT_MAX_FRAME_SAMPLES;
}

typedef enum
{
    X6200_ROUTE_DEMOD = 1u << 0,
    X6200_ROUTE_PLAY  = 1u << 1,
    X6200_ROUTE_MIC   = 1u << 2,
    X6200_ROUTE_TXIN  = 1u << 3,
} x6200_audio_route_t;

typedef enum
{
    X6200_FRAME_DEMOD       = 0x01,
    X6200_FRAME_PLAY        = 0x02,
    X6200_FRAME_MIC         = 0x03,
    X6200_FRAME_TXIN        = 0x04,
    X6200_FRAME_TELEM_CHUNK = 0x10,
    X6200_FRAME_STATUS      = 0x20,
} x6200_frame_type_t;

/* cmd 5: source of the demod tap frame (`X6200_FRAME_DEMOD`). */
typedef enum
{
    X6200_DEMOD_TAP_DEMOD = 0u, /* raw demodulator output */
    X6200_DEMOD_TAP_AUDIO = 1u, /* processed audio */
} x6200_demod_tap_t;