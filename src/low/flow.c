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

#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

/* SLIP framing used by the default MCU stream (see slip_encode_frame):
 *   0xC0            -> 0xDB 0xDC
 *   0xDB            -> 0xDB 0xDD
 *   frame terminator -> 0xC0
 * Every byte of the packet can be escaped, so the encoded frame is at most
 * `sizeof(x6200_flow_t) * 2 + 1` bytes long. */
#define SLIP_END 0xC0
#define SLIP_ESC 0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD

#define FLOW_READ_TIMEOUT_MS 20

/* Largest telemetry packet, over which the input buffer and the reassembly
 * buffer are sized. */
#define TELEM_MAX_PACKET sizeof(x6200_telemetry_flow_v1_t)

#define STREAM_BUF_SIZE (X6200_CUSTOM_MAX_ENCODED(X6200_CUSTOM_MAX_PAYLOAD) + TELEM_MAX_PACKET)

#define AUDIO_MAX_FRAME_SAMPLES ((X6200_CUSTOM_MAX_PAYLOAD - 2u) / 2u)

/* PCM queue for the library-owned transmit thread. Bounded to keep latency
 * low; an overflowing queue drops its oldest frame. */
#define AUDIO_TX_QUEUE_FRAMES 16u

static uint8_t *buf = NULL;
static uint8_t *buf_write = NULL;

static uint8_t *frame_buf = NULL;

static uint8_t telem_buf[TELEM_MAX_PACKET] __attribute__((aligned(4)));
static size_t telem_next_off = 0;
static size_t telem_expected = 0;
static uint8_t telem_frame_id = 0;
static bool telem_active = false;
static x6200_telemetry_format_t telem_format = X6200_TELEMETRY_OEM;

static uint32_t prev_hkey = 0;

static const uint32_t magic = 0xAA5555AA;

/* Lock order: parse_lock -> config_lock, and tx_send_lock -> tx_lock.
 * stats_lock and telem_deliver_lock are leaves. tx_send_lock is held only for
 * one UART write, so the enqueue path (tx_lock) is never blocked by a slow or
 * suspended link. */
static pthread_mutex_t parse_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t tx_send_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t stats_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t telem_deliver_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tx_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t telem_deliver_cond = PTHREAD_COND_INITIALIZER;

static bool custom_mode = false;
static bool custom_ready = false;
static uint32_t custom_routes = 0;
static uint32_t frame_samples = 0;
static bool reset_pending = false;

static x6200_audio_callback_t audio_cb = NULL;
static void *audio_user = NULL;
static x6200_telemetry_callback_t telemetry_cb = NULL;
static void *telemetry_user = NULL;

static pthread_t reader_thread;
static pthread_t writer_thread;
static pthread_t telem_thread;
static bool reader_thread_valid = false;
static bool writer_thread_valid = false;
static bool telem_thread_valid = false;
static bool reader_running = false;
static bool writer_running = false;
static bool telem_running = false;

static uint8_t *tx_slots = NULL;
static size_t tx_slot_size = 0;
static size_t tx_slot_samples = 0;
static size_t tx_head = 0;
static size_t tx_tail = 0;
static size_t tx_count = 0;
static uint8_t tx_seq_play = 0;
static uint8_t tx_seq_txin = 0;

static int16_t silence_frame[AUDIO_MAX_FRAME_SAMPLES];

typedef struct
{
    bool have_last;
    uint8_t last;
} audio_seq_t;

static audio_seq_t rx_seq[2];

static x6200_telemetry_t telem_slot;
static bool telem_pending = false;

static x6200_audio_stats_t audio_stats;

typedef struct
{
    bool custom;
    uint32_t samples;
    x6200_audio_callback_t audio_cb;
    void *audio_user;
} parse_view_t;

static void stats_add(uint32_t *field, uint32_t value)
{
    pthread_mutex_lock(&stats_lock);
    *field += value;
    pthread_mutex_unlock(&stats_lock);
}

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

bool x6200_flow_init()
{
    if (!x6200_uart_open_fd()) {
        return false;
    }

    if (buf != NULL)
        return true;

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

AETHER_X6200CTRL_API bool x6200_flow_restart()
{
    bool was_running = x6200_flow_is_running();
    if (was_running)
        x6200_flow_stop();

    pthread_mutex_lock(&parse_lock);
    buf_write = buf;
    telem_active = false;
    rx_seq[0].have_last = false;
    rx_seq[1].have_last = false;
    pthread_mutex_unlock(&parse_lock);

    x6200_uart_close_fd();

    usleep(10000);

    bool opened = x6200_uart_open_fd();

    if (was_running && opened)
        return x6200_flow_start();

    return opened;
}

/* SLIP-decode the bytes in [src, end) into dst. `dst` must hold the full
 * decoded packet; extra decoded bytes set *overflow (the caller rejects such
 * frames). The frame delimiter itself is not part of [src, end). */
static size_t slip_decode(const uint8_t *src, const uint8_t *end, uint8_t *dst, size_t dst_size,
                          bool *overflow)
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

    uint8_t *read_ptr = buf;

    bool result = false;
    while (read_ptr < buf_write) {
        /* 0xC0 never appears in the payload (it is escaped), so it reliably
         * delimits frames. Keep the trailing bytes if no terminator is in
         * sight yet: they belong to a frame still being received. */
        uint8_t *end = memchr(read_ptr, SLIP_END, (size_t)(buf_write - read_ptr));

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
        uint32_t crc = calc_crc32((const uint32_t *)frame, sizeof(x6200_flow_t) / 4 - 1);

        if (pack_crc != crc) {
            // Try use previous hkey
            cand->hkey = prev_hkey;
            crc = calc_crc32((const uint32_t *)frame, sizeof(x6200_flow_t) / 4 - 1);
        }

        if (pack_crc == crc) {
            memcpy((void *)pack, (void *)frame, sizeof(x6200_flow_t));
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
        uint32_t crc = calc_crc32((const uint32_t *)telem_buf, (uint16_t)(sizeof(*cand) / 4 - 1));
        if (cand->crc != crc)
            return false;
        memcpy(&pack->pack.v1, telem_buf, sizeof(*cand));
    } else {
        x6200_flow_t *cand = (x6200_flow_t *)telem_buf;
        uint32_t crc = calc_crc32((const uint32_t *)telem_buf, (uint16_t)(sizeof(*cand) / 4 - 1));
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

static void audio_deliver(x6200_audio_route_t route, uint8_t seq, const int16_t *samples,
                          size_t count, x6200_audio_callback_t cb, void *user)
{
    audio_seq_t *st = &rx_seq[route == X6200_ROUTE_DEMOD ? 0 : 1];

    if (st->have_last) {
        uint8_t diff = (uint8_t)(seq - st->last);

        if (diff == 0) {
            stats_add(&audio_stats.rx_duplicates, 1);
            return;
        }

        if (diff > 1) {
            uint32_t missing = (uint32_t)diff - 1u;
            uint32_t fill =
                missing > X6200_AUDIO_MAX_GAP_FRAMES ? X6200_AUDIO_MAX_GAP_FRAMES : missing;

            stats_add(&audio_stats.rx_gaps, 1);
            stats_add(&audio_stats.rx_silence_frames, fill);

            for (uint32_t i = 0; i < fill; i++) {
                uint8_t gap_seq = (uint8_t)(st->last + 1u + i);
                if (cb != NULL)
                    cb(route, gap_seq, silence_frame, count, user);
            }
        }
    }

    st->last = seq;
    st->have_last = true;

    stats_add(&audio_stats.rx_frames, 1);

    if (cb != NULL)
        cb(route, seq, samples, count, user);
}

static bool custom_dispatch(const uint8_t *payload, size_t len, const parse_view_t *view,
                            x6200_telemetry_t *pack)
{
    switch (payload[0]) {
    case X6200_FRAME_DEMOD:
    case X6200_FRAME_MIC: {
        size_t expected = 2u + 2u * (size_t)view->samples;
        if (!view->custom || view->samples == 0 || len != expected)
            return false;

        x6200_audio_route_t route =
            payload[0] == X6200_FRAME_DEMOD ? X6200_ROUTE_DEMOD : X6200_ROUTE_MIC;
        audio_deliver(route, payload[1], (const int16_t *)(payload + 2), (size_t)view->samples,
                      view->audio_cb, view->audio_user);
        return false;
    }

    case X6200_FRAME_TELEM_CHUNK:
        return telemetry_chunk(payload, len, pack);

    default:
        return false;
    }
}

static bool custom_check(x6200_telemetry_t *pack, const parse_view_t *view)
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

        if (custom_dispatch(frame_buf, (size_t)len, view, pack))
            result = true;
    }

    stream_consume(read_ptr);

    return result;
}

static void parse_begin_locked(parse_view_t *view, bool *running)
{
    pthread_mutex_lock(&config_lock);

    if (reset_pending) {
        buf_write = buf;
        telem_active = false;
        rx_seq[0].have_last = false;
        rx_seq[1].have_last = false;
        reset_pending = false;
    }

    view->custom = custom_mode;
    view->samples = frame_samples;
    view->audio_cb = audio_cb;
    view->audio_user = audio_user;

    if (running != NULL)
        *running = reader_running;

    pthread_mutex_unlock(&config_lock);
}

static bool flow_read_packet_locked(x6200_telemetry_t *pack, const parse_view_t *view)
{
    if (buf == NULL || pack == NULL)
        return false;

    stream_make_room();

    size_t space = (size_t)(buf + STREAM_BUF_SIZE - buf_write);
    ssize_t res = x6200_uart_read_some(buf_write, space, FLOW_READ_TIMEOUT_MS);

    if (res <= 0)
        return false;

    buf_write += res;

    if (view->custom)
        return custom_check(pack, view);

    if (!flow_check(&pack->pack.oem))
        return false;

    pack->format = X6200_TELEMETRY_OEM;

    return true;
}

static void telemetry_publish(const x6200_telemetry_t *pack)
{
    pthread_mutex_lock(&config_lock);
    x6200_telemetry_callback_t cb = telemetry_cb;
    pthread_mutex_unlock(&config_lock);

    if (cb == NULL)
        return;

    pthread_mutex_lock(&telem_deliver_lock);
    telem_slot = *pack;
    telem_pending = true;
    pthread_cond_signal(&telem_deliver_cond);
    pthread_mutex_unlock(&telem_deliver_lock);
}

static void *reader_main(void *arg)
{
    (void)arg;

    while (true) {
        pthread_mutex_lock(&parse_lock);

        parse_view_t view;
        bool running;
        parse_begin_locked(&view, &running);

        if (!running) {
            pthread_mutex_unlock(&parse_lock);
            break;
        }

        if (x6200_uart_is_suspended()) {
            pthread_mutex_unlock(&parse_lock);
            usleep(10000);
            continue;
        }

        x6200_telemetry_t pack;
        bool got = flow_read_packet_locked(&pack, &view);

        pthread_mutex_unlock(&parse_lock);

        if (got)
            telemetry_publish(&pack);
    }

    return NULL;
}

static bool transmit_audio(x6200_audio_route_t route, const int16_t *samples, size_t count)
{
    if (samples == NULL || count == 0)
        return false;

    size_t payload_len = 2u + 2u * count;
    if (payload_len > X6200_CUSTOM_MAX_PAYLOAD)
        return false;

    if (x6200_uart_is_suspended())
        return false;

    uint8_t frame[X6200_CUSTOM_MAX_PAYLOAD];
    uint8_t encoded[X6200_CUSTOM_MAX_ENCODED(X6200_CUSTOM_MAX_PAYLOAD)];

    pthread_mutex_lock(&tx_send_lock);
    pthread_mutex_lock(&tx_lock);

    if (route == X6200_ROUTE_PLAY) {
        frame[0] = X6200_FRAME_PLAY;
        frame[1] = tx_seq_play;
        tx_seq_play = (uint8_t)(tx_seq_play + 1u);
    } else if (route == X6200_ROUTE_TXIN) {
        frame[0] = X6200_FRAME_TXIN;
        frame[1] = tx_seq_txin;
        tx_seq_txin = (uint8_t)(tx_seq_txin + 1u);
    } else {
        pthread_mutex_unlock(&tx_lock);
        pthread_mutex_unlock(&tx_send_lock);
        return false;
    }

    memcpy(frame + 2, samples, 2u * count);

    size_t enc_len = x6200_cobs_encode(frame, payload_len, encoded);
    encoded[enc_len++] = 0x00;

    pthread_mutex_unlock(&tx_lock);

    bool ok = x6200_uart_write_all(encoded, enc_len);

    pthread_mutex_unlock(&tx_send_lock);

    return ok;
}

static void *writer_main(void *arg)
{
    (void)arg;

    uint8_t work[X6200_CUSTOM_MAX_PAYLOAD];

    while (true) {
        pthread_mutex_lock(&tx_lock);

        while (writer_running && tx_count == 0)
            pthread_cond_wait(&tx_cond, &tx_lock);

        if (!writer_running) {
            pthread_mutex_unlock(&tx_lock);
            break;
        }

        size_t offset = tx_tail * tx_slot_size;
        uint8_t route = tx_slots[offset];
        size_t count = tx_slot_samples;
        memcpy(work, tx_slots + offset, tx_slot_size);

        tx_tail = (tx_tail + 1u) % (size_t)AUDIO_TX_QUEUE_FRAMES;
        tx_count--;

        pthread_mutex_unlock(&tx_lock);

        if (x6200_uart_is_suspended()) {
            stats_add(&audio_stats.tx_dropped, 1);
            continue;
        }

        x6200_audio_route_t audio_route =
            route == X6200_FRAME_PLAY ? X6200_ROUTE_PLAY : X6200_ROUTE_TXIN;

        if (transmit_audio(audio_route, (const int16_t *)(work + 1), count))
            stats_add(&audio_stats.tx_frames, 1);
        else
            stats_add(&audio_stats.tx_dropped, 1);
    }

    return NULL;
}

static void *telemetry_main(void *arg)
{
    (void)arg;

    while (true) {
        pthread_mutex_lock(&telem_deliver_lock);

        while (telem_running && !telem_pending)
            pthread_cond_wait(&telem_deliver_cond, &telem_deliver_lock);

        if (!telem_running) {
            pthread_mutex_unlock(&telem_deliver_lock);
            break;
        }

        x6200_telemetry_t pack = telem_slot;
        telem_pending = false;
        pthread_mutex_unlock(&telem_deliver_lock);

        pthread_mutex_lock(&config_lock);
        x6200_telemetry_callback_t cb = telemetry_cb;
        void *user = telemetry_user;
        pthread_mutex_unlock(&config_lock);

        if (cb != NULL)
            cb(&pack, user);
    }

    return NULL;
}

bool x6200_flow_start(void)
{
    pthread_mutex_lock(&config_lock);

    if (reader_running) {
        pthread_mutex_unlock(&config_lock);
        return true;
    }

    if (buf == NULL || frame_buf == NULL) {
        pthread_mutex_unlock(&config_lock);
        return false;
    }

    reader_running = true;
    pthread_mutex_unlock(&config_lock);

    pthread_mutex_lock(&tx_lock);
    writer_running = true;
    pthread_mutex_unlock(&tx_lock);

    pthread_mutex_lock(&telem_deliver_lock);
    telem_running = true;
    pthread_mutex_unlock(&telem_deliver_lock);

    if (pthread_create(&writer_thread, NULL, writer_main, NULL) != 0)
        goto fail;
    writer_thread_valid = true;

    if (pthread_create(&reader_thread, NULL, reader_main, NULL) != 0)
        goto fail;
    reader_thread_valid = true;

    if (pthread_create(&telem_thread, NULL, telemetry_main, NULL) != 0)
        goto fail;
    telem_thread_valid = true;

    return true;

fail:
    pthread_mutex_lock(&config_lock);
    reader_running = false;
    pthread_mutex_unlock(&config_lock);

    pthread_mutex_lock(&tx_lock);
    writer_running = false;
    pthread_cond_broadcast(&tx_cond);
    pthread_mutex_unlock(&tx_lock);

    pthread_mutex_lock(&telem_deliver_lock);
    telem_running = false;
    pthread_cond_broadcast(&telem_deliver_cond);
    pthread_mutex_unlock(&telem_deliver_lock);

    if (reader_thread_valid) {
        pthread_join(reader_thread, NULL);
        reader_thread_valid = false;
    }
    if (writer_thread_valid) {
        pthread_join(writer_thread, NULL);
        writer_thread_valid = false;
    }
    if (telem_thread_valid) {
        pthread_join(telem_thread, NULL);
        telem_thread_valid = false;
    }

    return false;
}

void x6200_flow_stop(void)
{
    pthread_mutex_lock(&config_lock);
    reader_running = false;
    pthread_mutex_unlock(&config_lock);

    pthread_mutex_lock(&tx_lock);
    writer_running = false;
    pthread_cond_broadcast(&tx_cond);
    pthread_mutex_unlock(&tx_lock);

    pthread_mutex_lock(&telem_deliver_lock);
    telem_running = false;
    pthread_cond_broadcast(&telem_deliver_cond);
    pthread_mutex_unlock(&telem_deliver_lock);

    if (reader_thread_valid) {
        pthread_join(reader_thread, NULL);
        reader_thread_valid = false;
    }
    if (writer_thread_valid) {
        pthread_join(writer_thread, NULL);
        writer_thread_valid = false;
    }
    if (telem_thread_valid) {
        pthread_join(telem_thread, NULL);
        telem_thread_valid = false;
    }

    pthread_mutex_lock(&telem_deliver_lock);
    telem_pending = false;
    pthread_mutex_unlock(&telem_deliver_lock);
}

bool x6200_flow_is_running(void)
{
    pthread_mutex_lock(&config_lock);
    bool running = reader_running;
    pthread_mutex_unlock(&config_lock);

    return running;
}

bool x6200_flow_read(x6200_flow_t *pack)
{
    if (pack == NULL)
        return false;

    x6200_telemetry_t telemetry;
    if (!x6200_flow_read_telemetry(&telemetry) || telemetry.format != X6200_TELEMETRY_OEM)
        return false;

    *pack = telemetry.pack.oem;

    return true;
}

bool x6200_flow_read_telemetry(x6200_telemetry_t *pack)
{
    if (pack == NULL || buf == NULL)
        return false;

    pthread_mutex_lock(&parse_lock);

    parse_view_t view;
    bool running;
    parse_begin_locked(&view, &running);

    if (running) {
        pthread_mutex_unlock(&parse_lock);
        return false;
    }

    bool got = flow_read_packet_locked(pack, &view);

    pthread_mutex_unlock(&parse_lock);

    return got;
}

void x6200_flow_set_audio_callback(x6200_audio_callback_t cb, void *user)
{
    pthread_mutex_lock(&config_lock);
    audio_cb = cb;
    audio_user = user;
    pthread_mutex_unlock(&config_lock);
}

void x6200_flow_set_telemetry_callback(x6200_telemetry_callback_t cb, void *user)
{
    pthread_mutex_lock(&config_lock);
    telemetry_cb = cb;
    telemetry_user = user;
    pthread_mutex_unlock(&config_lock);
}

void x6200_flow_set_routes(uint32_t routes)
{
    pthread_mutex_lock(&config_lock);
    custom_routes = routes;
    pthread_mutex_unlock(&config_lock);
}

bool x6200_flow_is_custom(void)
{
    pthread_mutex_lock(&config_lock);
    bool custom = custom_mode;
    pthread_mutex_unlock(&config_lock);

    return custom;
}

uint32_t x6200_flow_frame_samples(void)
{
    pthread_mutex_lock(&config_lock);
    uint32_t samples = frame_samples;
    pthread_mutex_unlock(&config_lock);

    return samples;
}

bool x6200_flow_enter_custom(const x6200_custom_caps_t *caps, uint32_t routes)
{
    if (caps == NULL || buf == NULL || frame_buf == NULL)
        return false;
    if (caps->audio_frame_samples == 0 || caps->audio_frame_samples > AUDIO_MAX_FRAME_SAMPLES)
        return false;

    size_t samples_per_frame = (size_t)caps->audio_frame_samples;
    size_t slot_size = 1u + 2u * samples_per_frame;
    uint8_t *slots = malloc(slot_size * (size_t)AUDIO_TX_QUEUE_FRAMES);

    if (slots == NULL)
        return false;

    pthread_mutex_lock(&tx_lock);

    free(tx_slots);
    tx_slots = slots;
    tx_slot_size = slot_size;
    tx_slot_samples = samples_per_frame;
    tx_head = 0;
    tx_tail = 0;
    tx_count = 0;
    tx_seq_play = 0;
    tx_seq_txin = 0;

    pthread_mutex_unlock(&tx_lock);

    pthread_mutex_lock(&config_lock);
    frame_samples = caps->audio_frame_samples;
    custom_routes = routes;
    custom_ready = true;
    custom_mode = true;
    reset_pending = true;
    pthread_mutex_unlock(&config_lock);

    return true;
}

bool x6200_flow_send_audio(x6200_audio_route_t route, const int16_t *samples, size_t count)
{
    if (samples == NULL)
        return false;
    if (route != X6200_ROUTE_PLAY && route != X6200_ROUTE_TXIN)
        return false;

    pthread_mutex_lock(&config_lock);
    bool custom = custom_mode && custom_ready;
    bool allowed = (custom_routes & (uint32_t)route) != 0;
    uint32_t samples_per_frame = frame_samples;
    bool running = reader_running;
    pthread_mutex_unlock(&config_lock);

    if (!custom || !allowed || samples_per_frame == 0 || count != (size_t)samples_per_frame)
        return false;

    if (!running)
        return transmit_audio(route, samples, count);

    size_t slot_size = 1u + 2u * count;

    pthread_mutex_lock(&tx_lock);

    if (tx_slots == NULL || tx_slot_size != slot_size || tx_slot_samples != count) {
        pthread_mutex_unlock(&tx_lock);
        return false;
    }

    if (tx_count == (size_t)AUDIO_TX_QUEUE_FRAMES) {
        tx_tail = (tx_tail + 1u) % (size_t)AUDIO_TX_QUEUE_FRAMES;
        tx_count--;
        stats_add(&audio_stats.tx_dropped, 1);
    }

    uint8_t *slot = tx_slots + tx_head * tx_slot_size;
    slot[0] = (uint8_t)route;
    memcpy(slot + 1, samples, 2u * count);

    tx_head = (tx_head + 1u) % (size_t)AUDIO_TX_QUEUE_FRAMES;
    tx_count++;

    pthread_cond_signal(&tx_cond);

    pthread_mutex_unlock(&tx_lock);

    return true;
}

void x6200_flow_get_audio_stats(x6200_audio_stats_t *out)
{
    if (out == NULL)
        return;

    pthread_mutex_lock(&stats_lock);
    *out = audio_stats;
    pthread_mutex_unlock(&stats_lock);
}

void x6200_flow_reset_audio_stats(void)
{
    pthread_mutex_lock(&stats_lock);
    memset(&audio_stats, 0, sizeof(audio_stats));
    pthread_mutex_unlock(&stats_lock);
}