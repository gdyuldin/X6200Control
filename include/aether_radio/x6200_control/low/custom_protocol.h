/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2026 Georgy Dyuldin aka R2RFE
 */

#pragma once

#include "aether_radio/x6200_control/api.h"

#include <stdint.h>

/*
 * Custom audio stream, see the base firmware's
 * docs/custom-audio-protocol.md and docs/host-protocol.md.
 *
 * Control lives on the extended I2C page, data on the USART2 flow link using
 * COBS framing. The default telemetry stream is unchanged.
 */

#define X6200_EXT_MAGIC_ADDR     0x4000
#define X6200_EXT_MAGIC          "R2RFE_FW"
#define X6200_EXT_MAGIC_LEN      8u
#define X6200_EXT_CAPS_ADDR      0x4008
#define X6200_EXT_CMD_BLOCK_ADDR 0x4100
#define X6200_EXT_CMD_SET_STREAM 0x410C
#define X6200_EXT_CMD_SET_AUDIO  0x4110
#define X6200_EXT_WORD_NOT_SENT  0xFFFFFFFFu

#define X6200_CUSTOM_LAYOUT_VERSION 2u
#define X6200_CUSTOM_PROTO_VERSION  1u
#define X6200_CUSTOM_CAP_PROTO_MASK 0x000000FFu
#define X6200_CUSTOM_CAP_STREAM     0x00000100u
#define X6200_CUSTOM_CAP_AUDIO      0x00000200u

/*
 * COBS adds at most one byte per 254 and the frame is terminated by 0x00.
 * The payload bound is generous enough for the current 552-byte telemetry
 * packet and a future larger one, as well as multi-kilobyte audio frames.
 */
#define X6200_CUSTOM_MAX_PAYLOAD  4096u
#define X6200_CUSTOM_MAX_ENCODED(n) ((n) + ((n) / 254u) + 1u)
#define X6200_TELEM_CHUNK_HEADER  4u

typedef struct
{
    uint32_t layout_version;
    uint32_t capabilities;
    uint32_t audio_sample_rate;
    uint32_t audio_frame_samples;
} x6200_custom_caps_t;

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