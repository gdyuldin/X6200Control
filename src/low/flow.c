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
#include "aether_radio/x6200_control/low/cobs.h"
#include "aether_radio/x6200_control/low/crc32.h"
#include "aether_radio/x6200_control/low/uart.h"

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* SLIP framing used by the default MCU stream (see slip_encode_frame):
 *   0xC0            -> 0xDB 0xDC
 *   0xDB            -> 0xDB 0xDD
 *   frame terminator -> 0xC0
 * Every byte of the packet can be escaped, so the encoded frame is at most
 * `sizeof(x6200_flow_t) * 2 + 1` bytes long. */
#define SLIP_END     0xC0
#define SLIP_ESC     0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD

#define FLOW_READ_TIMEOUT_MS 50
#define CUSTOM_ENTER_TIMEOUT_MS 1000

/* Largest telemetry packet, over which the input buffer and the reassembly
 * buffer are sized. */
#define TELEM_MAX_PACKET sizeof(x6200_telemetry_flow_v1_t)

#define STREAM_BUF_SIZE (X6200_CUSTOM_MAX_ENCODED(X6200_CUSTOM_MAX_PAYLOAD) + TELEM_MAX_PACKET)

static uint8_t *buf = NULL;
static uint8_t *buf_write = NULL;

static uint8_t *frame_buf = NULL;
static uint8_t tx_frame[X6200_CUSTOM_MAX_PAYLOAD];
static uint8_t tx_encoded[X6200_CUSTOM_MAX_ENCODED(X6200_CUSTOM_MAX_PAYLOAD)];

static uint8_t telem_buf[TELEM_MAX_PACKET] __attribute__((aligned(4)));
static size_t telem_next_off = 0;
static size_t telem_expected = 0;
static uint8_t telem_frame_id = 0;
static bool telem_active = false;
static x6200_telemetry_format_t telem_format = X6200_TELEMETRY_OEM;

static bool custom_mode = false;
static bool custom_ready = false;
static uint32_t custom_routes = 0;
static uint32_t frame_samples = 0;
static uint8_t tx_seq_play = 0;
static uint8_t tx_seq_txin = 0;

static x6200_audio_callback_t audio_cb = NULL;
static void *audio_user = NULL;

static uint32_t prev_hkey = 0;

static const uint32_t magic = 0xAA5555AA;

static void stream_consume(const uint8_t *read_ptr)
{
    size_t tail = (size_t)(buf_write - read_ptr);
    if (tail > 0)
        memmove(buf, read_ptr, tail);
    buf_write = buf + tail;
}

static void stream_make_room(void)
{
    size_t space = (size_t)(buf + STREAM_BUF_SIZE - buf_write);
    if (space >= TELEM_MAX_PACKET)
        return;

    size_t used = (size_t)(buf_write - buf);
    size_t shift = TELEM_MAX_PACKET - space;

    if (shift >= used) {
        buf_write = buf;
        return;
    }

    memmove(buf, buf + shift, used - shift);
    buf_write -= shift;
}

static long elapsed_ms_since(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000;
}

bool x6200_flow_init()
{
    if (!x6200_uart_open_fd()) {
        return false;
    }

    buf = malloc(STREAM_BUF_SIZE);
    frame_buf = malloc(X6200_CUSTOM_MAX_PAYLOAD);
    if (buf == NULL || frame_buf == NULL) {
        free(buf);
        free(frame_buf);
        buf = NULL;
        frame_buf = NULL;
        return false;
    }

    buf_write = buf;

    return true;
}

AETHER_X6200CTRL_API bool x6200_flow_restart() {
    x6200_uart_close_fd();
    buf_write = buf;
    telem_active = false;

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

    stream_consume(read_ptr);

    return result;
}

/* Validate the reassembled packet (CRC over every 32-bit word except the
 * trailing crc word) and copy it into the tagged output. */
static bool telemetry_valid(x6200_telemetry_t *pack)
{
    if (telem_format == X6200_TELEMETRY_V1) {
        x6200_telemetry_flow_v1_t *cand = (x6200_telemetry_flow_v1_t *)telem_buf;
        uint32_t crc = calc_crc32((const uint32_t *)telem_buf,
                                  (uint16_t)(sizeof(*cand) / 4 - 1));
        if (cand->crc != crc)
            return false;
        memcpy(&pack->pack.v1, telem_buf, sizeof(*cand));
    } else {
        x6200_flow_t *cand = (x6200_flow_t *)telem_buf;
        uint32_t crc = calc_crc32((const uint32_t *)telem_buf,
                                  (uint16_t)(sizeof(*cand) / 4 - 1));
        if (cand->crc != crc)
            return false;
        memcpy(&pack->pack.oem, telem_buf, sizeof(*cand));
    }

    pack->format = telem_format;

    return true;
}

static bool telemetry_chunk(const uint8_t *payload, size_t len, x6200_telemetry_t *pack)
{
    if (len < X6200_TELEM_CHUNK_HEADER)
        return false;

    uint8_t id = payload[1];
    uint16_t off = (uint16_t)payload[2] | ((uint16_t)payload[3] << 8);
    size_t data_len = len - X6200_TELEM_CHUNK_HEADER;
    const uint8_t *data = payload + X6200_TELEM_CHUNK_HEADER;

    if (off == 0) {
        if (data_len < sizeof(uint32_t)) {
            telem_active = false;
            return false;
        }

        uint32_t pkt_magic = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                             ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);

        if ((pkt_magic & X6200_TELEMETRY_MAGIC_MASK) != X6200_TELEMETRY_MAGIC) {
            telem_active = false;
            return false;
        }

        switch (pkt_magic >> 24) {
        case X6200_TELEMETRY_VERSION_V1:
            telem_format = X6200_TELEMETRY_V1;
            telem_expected = sizeof(x6200_telemetry_flow_v1_t);
            break;
        case X6200_TELEMETRY_VERSION_OEM:
            telem_format = X6200_TELEMETRY_OEM;
            telem_expected = sizeof(x6200_flow_t);
            break;
        default:
            telem_active = false;
            return false;
        }

        telem_frame_id = id;
        telem_next_off = 0;
        telem_active = true;
    } else if (!telem_active || id != telem_frame_id || off != telem_next_off) {
        telem_active = false;
        return false;
    }

    if ((size_t)off + data_len > telem_expected) {
        telem_active = false;
        return false;
    }

    memcpy(telem_buf + off, data, data_len);
    telem_next_off = (size_t)off + data_len;

    if (telem_next_off != telem_expected)
        return false;

    telem_active = false;

    return telemetry_valid(pack);
}

static bool custom_dispatch(const uint8_t *payload, size_t len, x6200_telemetry_t *pack)
{
    switch (payload[0]) {
    case X6200_FRAME_DEMOD:
    case X6200_FRAME_MIC: {
        size_t expected = 2 + 2 * (size_t)frame_samples;
        if (!custom_ready || len != expected)
            return false;

        if (audio_cb != NULL) {
            x6200_audio_route_t route = payload[0] == X6200_FRAME_DEMOD
                                            ? X6200_ROUTE_DEMOD
                                            : X6200_ROUTE_MIC;
            audio_cb(route, payload[1], (const int16_t *)(payload + 2), frame_samples, audio_user);
        }
        return false;
    }

    case X6200_FRAME_TELEM_CHUNK:
        return telemetry_chunk(payload, len, pack);

    default:
        return false;
    }
}

static bool custom_check(x6200_telemetry_t *pack)
{
    const uint8_t *read_ptr = buf;
    bool result = false;

    while (read_ptr < buf_write) {
        uint8_t *end = memchr(read_ptr, 0x00, (size_t)(buf_write - read_ptr));
        if (end == NULL)
            break;

        size_t enc_len = (size_t)(end - read_ptr);
        ssize_t len = x6200_cobs_decode(read_ptr, enc_len, frame_buf, X6200_CUSTOM_MAX_PAYLOAD);

        read_ptr = end + 1;

        if (len <= 0)
            continue;

        if (custom_dispatch(frame_buf, (size_t)len, pack)) {
            result = true;
            custom_ready = true;
        }
    }

    stream_consume(read_ptr);

    return result;
}

static bool flow_read_packet(x6200_telemetry_t *pack)
{
    if (buf == NULL || pack == NULL)
        return false;

    stream_make_room();

    size_t space = (size_t)(buf + STREAM_BUF_SIZE - buf_write);
    ssize_t res = x6200_uart_read_some(buf_write, space, FLOW_READ_TIMEOUT_MS);

    if (res <= 0)
        return false;

    buf_write += res;

    if (custom_mode)
        return custom_check(pack);

    if (!flow_check(&pack->pack.oem))
        return false;

    pack->format = X6200_TELEMETRY_OEM;

    return true;
}

bool x6200_flow_read(x6200_flow_t *pack)
{
    if (pack == NULL)
        return false;

    x6200_telemetry_t telemetry;
    if (!flow_read_packet(&telemetry) || telemetry.format != X6200_TELEMETRY_OEM)
        return false;

    *pack = telemetry.pack.oem;

    return true;
}

bool x6200_flow_read_telemetry(x6200_telemetry_t *pack)
{
    return flow_read_packet(pack);
}

void x6200_flow_set_audio_callback(x6200_audio_callback_t cb, void *user)
{
    audio_cb = cb;
    audio_user = user;
}

void x6200_flow_set_routes(uint32_t routes)
{
    custom_routes = routes;
}

bool x6200_flow_is_custom(void)
{
    return custom_mode;
}

uint32_t x6200_flow_frame_samples(void)
{
    return frame_samples;
}

bool x6200_flow_enter_custom(const x6200_custom_caps_t *caps, uint32_t routes)
{
    if (caps == NULL || buf == NULL || frame_buf == NULL)
        return false;
    if (caps->audio_frame_samples == 0 ||
        caps->audio_frame_samples > (X6200_CUSTOM_MAX_PAYLOAD - 2) / 2)
        return false;

    frame_samples = caps->audio_frame_samples;
    custom_routes = routes;
    custom_ready = false;
    custom_mode = true;
    telem_active = false;
    tx_seq_play = 0;
    tx_seq_txin = 0;
    buf_write = buf;

    x6200_telemetry_t scratch;
    bool ready = false;

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (!ready) {
        if (elapsed_ms_since(&start) >= CUSTOM_ENTER_TIMEOUT_MS)
            break;

        stream_make_room();
        size_t space = (size_t)(buf + STREAM_BUF_SIZE - buf_write);
        ssize_t res = x6200_uart_read_some(buf_write, space, FLOW_READ_TIMEOUT_MS);
        if (res <= 0)
            continue;

        buf_write += res;
        ready = custom_check(&scratch);
    }

    if (!ready) {
        custom_mode = false;
        buf_write = buf;
        return false;
    }

    custom_ready = true;

    return true;
}

bool x6200_flow_send_audio(x6200_audio_route_t route, const int16_t *samples, size_t count)
{
    if (!custom_mode || !custom_ready || samples == NULL)
        return false;
    if (route != X6200_ROUTE_PLAY && route != X6200_ROUTE_TXIN)
        return false;
    if ((custom_routes & (uint32_t)route) == 0)
        return false;
    if (count != frame_samples)
        return false;

    size_t payload_len = 2 + 2 * count;
    if (payload_len > X6200_CUSTOM_MAX_PAYLOAD)
        return false;

    if (route == X6200_ROUTE_PLAY) {
        tx_frame[0] = X6200_FRAME_PLAY;
        tx_frame[1] = tx_seq_play++;
    } else {
        tx_frame[0] = X6200_FRAME_TXIN;
        tx_frame[1] = tx_seq_txin++;
    }
    memcpy(tx_frame + 2, samples, 2 * count);

    size_t enc_len = x6200_cobs_encode(tx_frame, payload_len, tx_encoded);
    tx_encoded[enc_len++] = 0x00;

    return x6200_uart_write_all(tx_encoded, enc_len);
}