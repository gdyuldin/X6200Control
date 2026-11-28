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

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

#define STREAM_BUF_SIZE (X6200_EXT_MAX_ENCODED(X6200_EXT_MAX_PAYLOAD) + TELEM_MAX_PACKET)

#define AUDIO_MAX_FRAME_SAMPLES ((X6200_EXT_MAX_PAYLOAD - 2u) / 2u)

/* PCM queue for the library-owned transmit thread. Bounded to keep latency
 * low; an overflowing queue drops its oldest frame. */
#define AUDIO_TX_QUEUE_FRAMES 16u

/* RX audio delivery: two buffers, each holding up to AUDIO_RX_BLOCK_FRAMES
 * frames. The reader fills one while the dispatcher drains the other; a frame
 * that does not fit is dropped (rx_dropped) so the stream stays linear. */
#define AUDIO_RX_BLOCK_FRAMES 32u

/* Sliding-window drift estimator. One (time, cumulative-frames) sample is kept
 * per second and the rate is the least-squares slope over the last
 * AUDIO_DRIFT_WINDOW_S samples; regression ignores the one-off startup backlog
 * offset that biases a cumulative estimate. */
#define AUDIO_DRIFT_WINDOW_S 60
#define AUDIO_DRIFT_MIN_S 20

/* A frame-to-frame gap longer than this is an RX pause (squelch/mute/reconfig),
 * not drift; the estimator re-baselines instead of counting the jump. */
#define AUDIO_DRIFT_GAP_US (100 * 1000)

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

/* Lock order: parse_lock -> config_lock, parse_lock -> audio_lock, and
 * tx_send_lock -> tx_lock. stats_lock, audio_lock and telem_deliver_lock are
 * leaves. tx_send_lock is held only for one UART write, so the enqueue path
 * (tx_lock) is never blocked by a slow or suspended link. */
static pthread_mutex_t parse_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t tx_send_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t stats_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t telem_deliver_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tx_cond;
static pthread_cond_t telem_deliver_cond;
static pthread_cond_t audio_cond;
static pthread_once_t cond_once = PTHREAD_ONCE_INIT;

/* Condition variables must share the clock used for their deadlines
 * (CLOCK_MONOTONIC, see deadline_from_now), otherwise pthread_cond_timedwait
 * compares a monotonic timestamp against CLOCK_REALTIME and returns ETIMEDOUT
 * immediately. */
static void cond_init(void)
{
    pthread_condattr_t attr;

    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&tx_cond, &attr);
    pthread_cond_init(&telem_deliver_cond, &attr);
    pthread_cond_init(&audio_cond, &attr);
    pthread_condattr_destroy(&attr);
}

static bool ext_mode = false;
static bool ext_ready = false;
static uint32_t ext_routes = 0;
static uint32_t frame_samples = 0;
static bool reset_pending = false;

static x6200_audio_callback_t audio_cb = NULL;
static void *audio_user = NULL;
static x6200_telemetry_callback_t telemetry_cb = NULL;
static void *telemetry_user = NULL;

static pthread_t reader_thread;
static pthread_t writer_thread;
static pthread_t telem_thread;
static pthread_t audio_thread;
static bool reader_thread_valid = false;
static bool writer_thread_valid = false;
static bool telem_thread_valid = false;
static bool audio_thread_valid = false;
static bool reader_running = false;
static bool writer_running = false;
static bool telem_running = false;
static bool audio_running = false;

static uint8_t *tx_slots = NULL;
static size_t tx_slot_size = 0;
static size_t tx_slot_samples = 0;
static size_t tx_head = 0;
static size_t tx_tail = 0;
static size_t tx_count = 0;
static size_t tx_inflight = 0;
static uint8_t tx_seq_play = 0;
static uint8_t tx_seq_txin = 0;
static x6200_audio_route_t tx_active_route = 0;

static int16_t silence_frame[AUDIO_MAX_FRAME_SAMPLES];

/* Scratch space for the single audio writer thread, kept out of the per-frame
 * stack frame (see transmit_audio). */
static uint8_t tx_frame[X6200_EXT_MAX_PAYLOAD];
static uint8_t tx_encoded[X6200_EXT_MAX_ENCODED(X6200_EXT_MAX_PAYLOAD)];

/* Double-buffered RX audio delivery. The reader (producer) appends whole
 * frames to rx_buf[rx_wr]; the dispatcher (consumer) takes that buffer as soon
 * as it has data, clears the other one and drains it while the reader fills
 * it. rx_wr and rx_rd are never the same index, so the producer never touches
 * the buffer being consumed. */
typedef struct
{
    int16_t *samples; /* AUDIO_RX_BLOCK_FRAMES * rx_frame_samples */
    uint8_t *seq; /* AUDIO_RX_BLOCK_FRAMES */
    size_t len; /* valid frames */
    x6200_audio_route_t route;
} audio_rx_buf_t;

static audio_rx_buf_t rx_buf[2];
static uint8_t rx_wr = 0;
static uint8_t rx_rd = 0;
static size_t rx_frame_samples = 0;
static x6200_audio_route_t rx_active_route = 0;
static bool rx_have_expected = false;
static uint8_t rx_expected = 0;

/* Negotiated host audio rate (from the extended page). */
static uint32_t audio_rate = 0;

/* Clock-drift estimator: least-squares slope of cumulative RX frames vs
 * CLOCK_MONOTONIC over a sliding window. Frozen while the radio transmits. */
static bool rx_tx_active = false;
static bool drift_have = false;
static x6200_audio_route_t drift_route = 0;
static uint64_t drift_frames = 0;
static uint8_t drift_last_seq = 0;
static int64_t drift_sample_us = 0;
static int64_t drift_last_us = 0;
static int64_t drift_win_t[AUDIO_DRIFT_WINDOW_S];
static uint64_t drift_win_f[AUDIO_DRIFT_WINDOW_S];
static int drift_win_n = 0;
static int drift_win_head = 0;

/* Audio handle (single instance). The TX partial-frame accumulator and the
 * last-dispatched RX route (for STREAM_START) live here. */
struct x6200_flow_audio
{
    bool open;
    x6200_audio_route_t rx;
    x6200_audio_route_t tx;
    x6200_audio_event_callback_t event_cb;
    void *event_user;
    int16_t acc[AUDIO_MAX_FRAME_SAMPLES];
    size_t acc_len;
};

static struct x6200_flow_audio audio_handle;
static x6200_audio_route_t dispatched_route = 0;
static bool dispatched_have = false;

static x6200_telemetry_t telem_slot;
static bool telem_pending = false;

static x6200_audio_stats_t audio_stats;

typedef struct
{
    bool ext;
    bool running;
    uint32_t samples;
    x6200_audio_callback_t audio_cb;
    void *audio_user;
} parse_view_t;

static void audio_rx_reset(void);

static void stats_add(uint32_t *field, uint32_t value)
{
    pthread_mutex_lock(&stats_lock);
    *field += value;
    pthread_mutex_unlock(&stats_lock);
}

static int64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void timespec_add_ns(struct timespec *ts, int64_t ns)
{
    ts->tv_nsec += (long)ns;
    while (ts->tv_nsec >= 1000000000L) {
        ts->tv_nsec -= 1000000000L;
        ts->tv_sec++;
    }
}

static bool timespec_before(const struct timespec *a, const struct timespec *b)
{
    return a->tv_sec < b->tv_sec || (a->tv_sec == b->tv_sec && a->tv_nsec < b->tv_nsec);
}

static void deadline_from_now(struct timespec *ts, int timeout_ms)
{
    clock_gettime(CLOCK_MONOTONIC, ts);
    if (timeout_ms > 0)
        timespec_add_ns(ts, (int64_t)timeout_ms * 1000000);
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
    pthread_once(&cond_once, cond_init);

    if (!x6200_uart_open_fd()) {
        return false;
    }

    if (buf != NULL)
        return true;

    buf = malloc(STREAM_BUF_SIZE);
    frame_buf = malloc(X6200_EXT_MAX_PAYLOAD);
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
    pthread_mutex_unlock(&parse_lock);

    audio_rx_reset();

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

/* Track the per-route RX sequence and return how many silent frames must
 * precede this frame to bridge a transport gap (bounded). A route change or
 * the first frame resets the tracker; duplicates are not handled (the link
 * does not repeat frames). The caller owns the rx_* state (audio_lock in the
 * streaming path, no lock when the streams are stopped). */
static uint32_t audio_gap_before(x6200_audio_route_t route, uint8_t seq)
{
    if (rx_active_route != route || !rx_have_expected) {
        rx_active_route = route;
        rx_have_expected = false;
    }

    uint32_t fill = 0;

    if (rx_have_expected) {
        uint32_t missing = (uint8_t)(seq - rx_expected);
        fill = missing > X6200_AUDIO_MAX_GAP_FRAMES ? X6200_AUDIO_MAX_GAP_FRAMES : missing;
    }

    rx_expected = (uint8_t)(seq + 1u);
    rx_have_expected = true;

    return fill;
}

/* Caller holds audio_lock. */
static void audio_rx_reset_locked(void)
{
    rx_have_expected = false;
    rx_active_route = 0;
    rx_buf[0].len = 0;
    rx_buf[1].len = 0;
    drift_have = false;
    drift_win_n = 0;
}

/* Allocate the delivery buffers for the negotiated frame length. Must run
 * before the stream threads start; the size is fixed for the boot. */
static bool audio_rx_alloc(size_t samples_per_frame)
{
    size_t total = samples_per_frame * AUDIO_RX_BLOCK_FRAMES;

    int16_t *s0 = malloc(total * sizeof(int16_t));
    uint8_t *q0 = malloc(AUDIO_RX_BLOCK_FRAMES);
    int16_t *s1 = malloc(total * sizeof(int16_t));
    uint8_t *q1 = malloc(AUDIO_RX_BLOCK_FRAMES);

    if (s0 == NULL || q0 == NULL || s1 == NULL || q1 == NULL) {
        free(s0);
        free(q0);
        free(s1);
        free(q1);
        return false;
    }

    pthread_mutex_lock(&audio_lock);

    free(rx_buf[0].samples);
    free(rx_buf[0].seq);
    free(rx_buf[1].samples);
    free(rx_buf[1].seq);

    rx_buf[0].samples = s0;
    rx_buf[0].seq = q0;
    rx_buf[1].samples = s1;
    rx_buf[1].seq = q1;
    rx_frame_samples = samples_per_frame;
    audio_rx_reset_locked();

    pthread_mutex_unlock(&audio_lock);

    return true;
}

static void audio_rx_reset(void)
{
    pthread_mutex_lock(&audio_lock);
    audio_rx_reset_locked();
    pthread_mutex_unlock(&audio_lock);
}

static void audio_rx_flush_pending(void)
{
    pthread_mutex_lock(&audio_lock);
    rx_buf[rx_wr].len = 0;
    rx_have_expected = false;
    pthread_mutex_unlock(&audio_lock);
}

/* Estimate the host/MCU audio clock delta from RX frame arrival timing. Called
 * for every received RX frame on the reader thread. Frozen while the radio
 * transmits; re-baselines on a route change or after TX. */
static void audio_drift_note(x6200_audio_route_t route, uint8_t seq, int64_t now_us)
{
    if (rx_tx_active) {
        drift_have = false;
        drift_win_n = 0;
        return;
    }

    if (drift_have && now_us - drift_last_us > AUDIO_DRIFT_GAP_US) {
        drift_frames = 0;
        drift_last_seq = seq;
        drift_sample_us = now_us;
        drift_last_us = now_us;
        drift_win_n = 0;
        drift_win_head = 0;
        return;
    }

    if (!drift_have || drift_route != route) {
        drift_route = route;
        drift_frames = 0;
        drift_last_seq = seq;
        drift_sample_us = now_us;
        drift_last_us = now_us;
        drift_win_n = 0;
        drift_win_head = 0;
        drift_have = true;
        return;
    }

    drift_frames += (uint8_t)(seq - drift_last_seq);
    drift_last_seq = seq;
    drift_last_us = now_us;

    if (now_us - drift_sample_us < 1000000)
        return;

    drift_sample_us = now_us;
    drift_win_t[drift_win_head] = now_us;
    drift_win_f[drift_win_head] = drift_frames;
    drift_win_head = (drift_win_head + 1) % AUDIO_DRIFT_WINDOW_S;
    if (drift_win_n < AUDIO_DRIFT_WINDOW_S)
        drift_win_n++;

    int m = drift_win_n;
    if (m < AUDIO_DRIFT_MIN_S || audio_rate == 0 || frame_samples == 0)
        return;

    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    int oldest = (drift_win_head - m + AUDIO_DRIFT_WINDOW_S) % AUDIO_DRIFT_WINDOW_S;
    double x0 = (double)drift_win_t[oldest];
    double y0 = (double)drift_win_f[oldest];

    for (int k = 0; k < m; k++) {
        int idx = (oldest + k) % AUDIO_DRIFT_WINDOW_S;
        double x = ((double)drift_win_t[idx] - x0) / 1e6;
        double y = (double)drift_win_f[idx] - y0;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }

    double denom = (double)m * sxx - sx * sx;
    if (denom <= 0.0)
        return;

    double slope = ((double)m * sxy - sx * sy) / denom; /* frames per second */
    double ppm = (slope * (double)frame_samples / (double)audio_rate - 1.0) * 1e6;

    pthread_mutex_lock(&stats_lock);
    audio_stats.drift_ppm = (int32_t)(ppm >= 0.0 ? ppm + 0.5 : ppm - 0.5);
    pthread_mutex_unlock(&stats_lock);
}

/* Producer: append one received frame (plus any transport-gap silence) to the
 * write buffer. Called from the reader under parse_lock. A frame that does not
 * fit is dropped and the stream stays linear. */
static void audio_rx_feed(x6200_audio_route_t route, uint8_t seq, const int16_t *samples,
                          size_t count)
{
    int64_t now_us = mono_us();

    if (rx_frame_samples == 0 || count != rx_frame_samples)
        return;

    audio_drift_note(route, seq, now_us);

    pthread_mutex_lock(&audio_lock);

    uint32_t fill = audio_gap_before(route, seq);
    audio_rx_buf_t *b = &rx_buf[rx_wr];
    bool append = b->len + fill + 1u <= AUDIO_RX_BLOCK_FRAMES;

    if (!append) {
        stats_add(&audio_stats.rx_dropped, 1);
    } else {
        if (b->len == 0)
            b->route = route;

        for (uint32_t i = 0; i < fill; i++) {
            memset(b->samples + b->len * rx_frame_samples, 0, rx_frame_samples * sizeof(int16_t));
            b->seq[b->len] = (uint8_t)(seq - fill + i);
            b->len++;
        }

        b->seq[b->len] = seq;
        memcpy(b->samples + b->len * rx_frame_samples, samples, count * sizeof(int16_t));
        b->len++;

        stats_add(&audio_stats.rx_frames, 1);
        if (fill > 0) {
            stats_add(&audio_stats.rx_gaps, 1);
            stats_add(&audio_stats.rx_silence_frames, fill);
        }

        pthread_cond_signal(&audio_cond);
    }

    pthread_mutex_unlock(&audio_lock);
}

/* Synchronous delivery used only while the stream threads are stopped (legacy
 * polling via x6200_flow_read_telemetry()). */
static void audio_deliver_inline(x6200_audio_route_t route, uint8_t seq, const int16_t *samples,
                                 size_t count, x6200_audio_callback_t cb, void *user)
{
    uint32_t fill = audio_gap_before(route, seq);

    if (fill > 0) {
        stats_add(&audio_stats.rx_gaps, 1);
        stats_add(&audio_stats.rx_silence_frames, fill);

        for (uint32_t i = 0; i < fill; i++) {
            if (cb != NULL)
                cb(route, (uint8_t)(seq - fill + i), silence_frame, count, user);
        }
    }

    stats_add(&audio_stats.rx_frames, 1);

    if (cb != NULL)
        cb(route, seq, samples, count, user);
}

static bool ext_dispatch(const uint8_t *payload, size_t len, const parse_view_t *view,
                         x6200_telemetry_t *pack)
{
    switch (payload[0]) {
    case X6200_FRAME_DEMOD:
    case X6200_FRAME_MIC: {
        size_t expected = 2u + 2u * (size_t)view->samples;
        if (!view->ext || view->samples == 0 || len != expected)
            return false;

        x6200_audio_route_t route =
            payload[0] == X6200_FRAME_DEMOD ? X6200_ROUTE_DEMOD : X6200_ROUTE_MIC;

        if (view->running)
            audio_rx_feed(route, payload[1], (const int16_t *)(payload + 2), (size_t)view->samples);
        else
            audio_deliver_inline(route, payload[1], (const int16_t *)(payload + 2),
                                 (size_t)view->samples, view->audio_cb, view->audio_user);

        return false;
    }

    case X6200_FRAME_TELEM_CHUNK:
        return telemetry_chunk(payload, len, pack);

    default:
        return false;
    }
}

static bool ext_check(x6200_telemetry_t *pack, const parse_view_t *view)
{
    const uint8_t *read_ptr = buf;
    bool result = false;

    while (read_ptr < buf_write) {
        uint8_t *end = memchr(read_ptr, 0x00, (size_t)(buf_write - read_ptr));
        if (end == NULL)
            break;

        size_t enc_len = (size_t)(end - read_ptr);
        ssize_t len = x6200_cobs_decode(read_ptr, enc_len, frame_buf, X6200_EXT_MAX_PAYLOAD);

        read_ptr = end + 1;

        if (len <= 0)
            continue;

        if (ext_dispatch(frame_buf, (size_t)len, view, pack))
            result = true;
    }

    stream_consume(read_ptr);

    return result;
}

static void parse_begin_locked(parse_view_t *view, bool *running)
{
    bool reset;

    pthread_mutex_lock(&config_lock);

    reset = reset_pending;
    if (reset_pending) {
        buf_write = buf;
        telem_active = false;
        reset_pending = false;
    }

    view->ext = ext_mode;
    view->samples = frame_samples;
    view->audio_cb = audio_cb;
    view->audio_user = audio_user;
    view->running = reader_running;

    if (running != NULL)
        *running = reader_running;

    pthread_mutex_unlock(&config_lock);

    if (reset)
        audio_rx_reset();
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

    if (view->ext)
        return ext_check(pack, view);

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

static bool telemetry_is_tx(const x6200_telemetry_t *pack)
{
    if (pack->format == X6200_TELEMETRY_V1)
        return pack->pack.v1.flag.tx;

    return pack->pack.oem.flag.tx;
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
            audio_rx_flush_pending();
            pthread_mutex_unlock(&parse_lock);
            usleep(10000);
            continue;
        }

        x6200_telemetry_t pack;
        bool got = flow_read_packet_locked(&pack, &view);

        pthread_mutex_unlock(&parse_lock);

        if (got) {
            rx_tx_active = telemetry_is_tx(&pack);
            telemetry_publish(&pack);
        }
    }

    return NULL;
}

static bool transmit_audio(x6200_audio_route_t route, const int16_t *samples, size_t count)
{
    if (samples == NULL || count == 0)
        return false;

    size_t payload_len = 2u + 2u * count;
    if (payload_len > X6200_EXT_MAX_PAYLOAD)
        return false;

    if (x6200_uart_is_suspended())
        return false;

    pthread_mutex_lock(&tx_send_lock);
    pthread_mutex_lock(&tx_lock);

    if (route == X6200_ROUTE_PLAY) {
        tx_frame[0] = X6200_FRAME_PLAY;
        tx_frame[1] = tx_seq_play;
        tx_seq_play = (uint8_t)(tx_seq_play + 1u);
    } else if (route == X6200_ROUTE_TXIN) {
        tx_frame[0] = X6200_FRAME_TXIN;
        tx_frame[1] = tx_seq_txin;
        tx_seq_txin = (uint8_t)(tx_seq_txin + 1u);
    } else {
        pthread_mutex_unlock(&tx_lock);
        pthread_mutex_unlock(&tx_send_lock);
        return false;
    }

    memcpy(tx_frame + 2, samples, 2u * count);

    ssize_t enc_len = x6200_cobs_encode(tx_frame, payload_len, tx_encoded, sizeof(tx_encoded));
    if (enc_len < 0) {
        pthread_mutex_unlock(&tx_lock);
        pthread_mutex_unlock(&tx_send_lock);
        return false;
    }
    tx_encoded[enc_len++] = 0x00;

    pthread_mutex_unlock(&tx_lock);

    bool ok = x6200_uart_write_all(tx_encoded, (size_t)enc_len);

    pthread_mutex_unlock(&tx_send_lock);

    return ok;
}

/* One frame period in nanoseconds, or 0 when the extended stream is not
 * configured (then the writer sends as data becomes available). */
static int64_t tx_period_ns(void)
{
    uint32_t rate;
    uint32_t samples;

    pthread_mutex_lock(&config_lock);
    rate = audio_rate;
    samples = frame_samples;
    pthread_mutex_unlock(&config_lock);

    if (rate == 0 || samples == 0)
        return 0;

    return (int64_t)1000000000 * (int64_t)samples / (int64_t)rate;
}

static void *writer_main(void *arg)
{
    (void)arg;

    uint8_t work[X6200_EXT_MAX_PAYLOAD];
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);

    while (true) {
        int64_t period = tx_period_ns();

        pthread_mutex_lock(&tx_lock);

        if (!writer_running) {
            pthread_mutex_unlock(&tx_lock);
            break;
        }

        bool pace = period > 0 && (tx_active_route != 0u || tx_count > 0);

        if (pace) {
            /* Pace to the frame clock; data arriving early is sent on the next
             * tick, not immediately, so the MCU is fed at a steady rate. */
            while (writer_running) {
                int rc = pthread_cond_timedwait(&tx_cond, &tx_lock, &next);
                if (!writer_running || rc == ETIMEDOUT)
                    break;
            }
        } else {
            while (writer_running && tx_count == 0)
                pthread_cond_wait(&tx_cond, &tx_lock);
        }

        if (!writer_running) {
            pthread_mutex_unlock(&tx_lock);
            break;
        }

        bool have = tx_count > 0;
        size_t count = tx_slot_samples;
        x6200_audio_route_t route = tx_active_route;

        if (have) {
            size_t offset = tx_tail * tx_slot_size;
            uint8_t frame_route = tx_slots[offset];
            memcpy(work, tx_slots + offset, tx_slot_size);

            tx_tail = (tx_tail + 1u) % (size_t)AUDIO_TX_QUEUE_FRAMES;
            tx_count--;
            tx_inflight = 1;
            pthread_cond_broadcast(&tx_cond);

            route = frame_route == X6200_FRAME_PLAY ? X6200_ROUTE_PLAY : X6200_ROUTE_TXIN;
        }

        pthread_mutex_unlock(&tx_lock);

        if (x6200_uart_is_suspended()) {
            if (have)
                stats_add(&audio_stats.tx_dropped, 1);
        } else if (have) {
            if (transmit_audio(route, (const int16_t *)(work + 1), count))
                stats_add(&audio_stats.tx_frames, 1);
            else
                stats_add(&audio_stats.tx_dropped, 1);
        } else if (route == X6200_ROUTE_PLAY || route == X6200_ROUTE_TXIN) {
            /* Underrun: keep the MCU fed with silence so its buffer does not
             * starve when the application has no data ready. */
            transmit_audio(route, silence_frame, count);
        }

        if (have) {
            pthread_mutex_lock(&tx_lock);
            tx_inflight = 0;
            pthread_cond_broadcast(&tx_cond);
            pthread_mutex_unlock(&tx_lock);
        }

        if (pace) {
            timespec_add_ns(&next, period);

            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (timespec_before(&next, &now))
                next = now;
        }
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

/* Consumer: wait for the reader to publish a buffer, take it, swap the reader
 * onto the other buffer and drain the taken one, calling the audio callback
 * per frame outside audio_lock. */
static void *audio_main(void *arg)
{
    (void)arg;

    while (true) {
        pthread_mutex_lock(&audio_lock);

        while (audio_running && rx_buf[rx_wr].len == 0)
            pthread_cond_wait(&audio_cond, &audio_lock);

        if (!audio_running) {
            pthread_mutex_unlock(&audio_lock);
            break;
        }

        rx_rd = rx_wr;
        rx_wr ^= 1;

        size_t len = rx_buf[rx_rd].len;
        size_t frame = rx_frame_samples;
        x6200_audio_route_t route = rx_buf[rx_rd].route;

        rx_buf[rx_wr].len = 0;

        pthread_mutex_unlock(&audio_lock);

        if (!dispatched_have || dispatched_route != route) {
            dispatched_route = route;
            dispatched_have = true;

            pthread_mutex_lock(&config_lock);
            x6200_audio_event_callback_t ecb = audio_handle.event_cb;
            void *euser = audio_handle.event_user;
            pthread_mutex_unlock(&config_lock);

            if (ecb != NULL)
                ecb(route, X6200_AUDIO_EVENT_STREAM_START, euser);
        }

        pthread_mutex_lock(&config_lock);
        x6200_audio_callback_t cb = audio_cb;
        void *user = audio_user;
        pthread_mutex_unlock(&config_lock);

        for (size_t i = 0; i < len && cb != NULL; i++)
            cb(route, rx_buf[rx_rd].seq[i], rx_buf[rx_rd].samples + i * frame, frame, user);
    }

    return NULL;
}

bool x6200_flow_start(void)
{
    pthread_once(&cond_once, cond_init);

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

    pthread_mutex_lock(&audio_lock);
    audio_running = true;
    pthread_mutex_unlock(&audio_lock);

    if (pthread_create(&writer_thread, NULL, writer_main, NULL) != 0)
        goto fail;
    writer_thread_valid = true;

    if (pthread_create(&telem_thread, NULL, telemetry_main, NULL) != 0)
        goto fail;
    telem_thread_valid = true;

    if (pthread_create(&audio_thread, NULL, audio_main, NULL) != 0)
        goto fail;
    audio_thread_valid = true;

    if (pthread_create(&reader_thread, NULL, reader_main, NULL) != 0)
        goto fail;
    reader_thread_valid = true;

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

    pthread_mutex_lock(&audio_lock);
    audio_running = false;
    pthread_cond_broadcast(&audio_cond);
    pthread_mutex_unlock(&audio_lock);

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
    if (audio_thread_valid) {
        pthread_join(audio_thread, NULL);
        audio_thread_valid = false;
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

    pthread_mutex_lock(&audio_lock);
    audio_running = false;
    pthread_cond_broadcast(&audio_cond);
    pthread_mutex_unlock(&audio_lock);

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
    if (audio_thread_valid) {
        pthread_join(audio_thread, NULL);
        audio_thread_valid = false;
    }

    pthread_mutex_lock(&telem_deliver_lock);
    telem_pending = false;
    pthread_mutex_unlock(&telem_deliver_lock);

    audio_rx_reset();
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
    ext_routes = routes;
    pthread_mutex_unlock(&config_lock);
}

bool x6200_flow_is_ext(void)
{
    pthread_mutex_lock(&config_lock);
    bool ext = ext_mode;
    pthread_mutex_unlock(&config_lock);

    return ext;
}

uint32_t x6200_flow_frame_samples(void)
{
    pthread_mutex_lock(&config_lock);
    uint32_t samples = frame_samples;
    pthread_mutex_unlock(&config_lock);

    return samples;
}

bool x6200_flow_enter_ext(const x6200_ext_caps_t *caps, uint32_t routes)
{
    if (caps == NULL || buf == NULL || frame_buf == NULL)
        return false;
    if (caps->audio_frame_samples == 0 || caps->audio_frame_samples > AUDIO_MAX_FRAME_SAMPLES)
        return false;

    pthread_mutex_lock(&config_lock);
    bool running = reader_running;
    pthread_mutex_unlock(&config_lock);

    if (running)
        return false;

    size_t samples_per_frame = (size_t)caps->audio_frame_samples;
    size_t slot_size = 1u + 2u * samples_per_frame;
    uint8_t *slots = malloc(slot_size * (size_t)AUDIO_TX_QUEUE_FRAMES);

    if (slots == NULL)
        return false;

    if (!audio_rx_alloc(samples_per_frame)) {
        free(slots);
        return false;
    }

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
    audio_rate = caps->audio_sample_rate;
    ext_routes = routes;
    ext_ready = true;
    ext_mode = true;
    reset_pending = true;
    pthread_mutex_unlock(&config_lock);

    return true;
}

static bool valid_rx_route(x6200_audio_route_t route)
{
    return route == 0 || route == X6200_ROUTE_DEMOD || route == X6200_ROUTE_MIC;
}

static bool valid_tx_route(x6200_audio_route_t route)
{
    return route == 0 || route == X6200_ROUTE_PLAY || route == X6200_ROUTE_TXIN;
}

/* Queue one whole frame, waiting for space up to timeout_ms (0 = no wait,
 * < 0 = forever). Never drops a frame. */
static int tx_enqueue_wait(x6200_audio_route_t route, const int16_t *samples, size_t count,
                           int timeout_ms)
{
    if (route != X6200_ROUTE_PLAY && route != X6200_ROUTE_TXIN)
        return X6200_AUDIO_ERR_ROUTE;

    uint8_t frame_route = route == X6200_ROUTE_PLAY ? X6200_FRAME_PLAY : X6200_FRAME_TXIN;

    pthread_mutex_lock(&tx_lock);

    struct timespec deadline;
    if (timeout_ms >= 0)
        deadline_from_now(&deadline, timeout_ms);

    while (tx_count >= (size_t)AUDIO_TX_QUEUE_FRAMES) {
        if (!writer_running) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_NOT_RUNNING;
        }
        if (x6200_uart_is_suspended()) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_SUSPENDED;
        }
        if (timeout_ms == 0) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_TIMEOUT;
        }

        int rc = timeout_ms < 0 ? pthread_cond_wait(&tx_cond, &tx_lock)
                                : pthread_cond_timedwait(&tx_cond, &tx_lock, &deadline);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_TIMEOUT;
        }
    }

    if (tx_slots == NULL || tx_slot_size != 1u + 2u * count || tx_slot_samples != count) {
        pthread_mutex_unlock(&tx_lock);
        return X6200_AUDIO_ERR_ARGS;
    }

    uint8_t *slot = tx_slots + tx_head * tx_slot_size;
    slot[0] = frame_route;
    memcpy(slot + 1, samples, 2u * count);

    tx_head = (tx_head + 1u) % (size_t)AUDIO_TX_QUEUE_FRAMES;
    tx_count++;
    tx_active_route = route;

    pthread_cond_signal(&tx_cond);
    pthread_mutex_unlock(&tx_lock);

    return X6200_AUDIO_OK;
}

x6200_flow_audio_t *x6200_flow_audio_open(x6200_audio_route_t rx, x6200_audio_route_t tx)
{
    if (audio_handle.open)
        return NULL;
    if (!valid_rx_route(rx) || !valid_tx_route(tx))
        return NULL;
    if (!x6200_flow_is_ext())
        return NULL;

    pthread_mutex_lock(&config_lock);
    bool running = reader_running;
    pthread_mutex_unlock(&config_lock);

    if (running)
        return NULL;

    memset(&audio_handle, 0, sizeof(audio_handle));
    audio_handle.open = true;
    audio_handle.rx = rx;
    audio_handle.tx = tx;
    dispatched_have = false;

    x6200_flow_set_routes((uint32_t)rx | (uint32_t)tx);

    return &audio_handle;
}

void x6200_flow_audio_close(x6200_flow_audio_t *h)
{
    if (h != &audio_handle || !h->open)
        return;

    pthread_mutex_lock(&tx_lock);
    tx_active_route = 0;
    tx_head = 0;
    tx_tail = 0;
    tx_count = 0;
    pthread_cond_broadcast(&tx_cond);
    pthread_mutex_unlock(&tx_lock);

    audio_handle.open = false;
    audio_handle.acc_len = 0;
    audio_handle.event_cb = NULL;
    audio_handle.event_user = NULL;
}

void x6200_flow_audio_set_event_callback(x6200_flow_audio_t *h, x6200_audio_event_callback_t cb,
                                         void *user)
{
    if (h != &audio_handle || !h->open)
        return;

    pthread_mutex_lock(&config_lock);
    h->event_cb = cb;
    h->event_user = user;
    pthread_mutex_unlock(&config_lock);
}

uint32_t x6200_flow_audio_rate(void)
{
    pthread_mutex_lock(&config_lock);
    uint32_t rate = audio_rate;
    pthread_mutex_unlock(&config_lock);

    return rate;
}

int x6200_flow_audio_set_rx(x6200_flow_audio_t *h, x6200_audio_route_t route)
{
    if (h != &audio_handle || !h->open)
        return X6200_AUDIO_ERR_HANDLE;
    if (!valid_rx_route(route))
        return X6200_AUDIO_ERR_ROUTE;

    h->rx = route;
    dispatched_have = false;
    audio_rx_reset();
    x6200_flow_set_routes((uint32_t)h->rx | (uint32_t)h->tx);

    return X6200_AUDIO_OK;
}

int x6200_flow_audio_set_tx(x6200_flow_audio_t *h, x6200_audio_route_t route)
{
    if (h != &audio_handle || !h->open)
        return X6200_AUDIO_ERR_HANDLE;
    if (!valid_tx_route(route))
        return X6200_AUDIO_ERR_ROUTE;

    h->tx = route;
    h->acc_len = 0;

    pthread_mutex_lock(&tx_lock);
    tx_head = 0;
    tx_tail = 0;
    tx_count = 0;
    tx_active_route = route;
    if (route == X6200_ROUTE_PLAY)
        tx_seq_play = 0;
    else if (route == X6200_ROUTE_TXIN)
        tx_seq_txin = 0;
    pthread_cond_broadcast(&tx_cond);
    pthread_mutex_unlock(&tx_lock);

    x6200_flow_set_routes((uint32_t)h->rx | (uint32_t)h->tx);

    return X6200_AUDIO_OK;
}

int x6200_flow_audio_write(x6200_flow_audio_t *h, const int16_t *samples, size_t count,
                           int timeout_ms)
{
    if (h != &audio_handle || !h->open || samples == NULL)
        return X6200_AUDIO_ERR_ARGS;
    if (count == 0)
        return 0;
    if (h->tx == 0)
        return X6200_AUDIO_ERR_ROUTE;

    pthread_mutex_lock(&config_lock);
    bool ext = ext_mode && ext_ready;
    uint32_t frame = frame_samples;
    bool running = reader_running;
    pthread_mutex_unlock(&config_lock);

    if (!ext)
        return X6200_AUDIO_ERR_NOT_EXT;
    if (!running)
        return X6200_AUDIO_ERR_NOT_RUNNING;
    if (frame == 0 || frame > AUDIO_MAX_FRAME_SAMPLES)
        return X6200_AUDIO_ERR_ARGS;

    /* A frame left pending by a previous timed-out call is sent first. */
    if (h->acc_len == frame) {
        int rc = tx_enqueue_wait(h->tx, h->acc, frame, timeout_ms);
        if (rc != X6200_AUDIO_OK)
            return rc;
        h->acc_len = 0;
    }

    size_t accepted = 0;

    while (accepted < count) {
        size_t space = frame - h->acc_len;
        size_t take = count - accepted;
        if (take > space)
            take = space;

        memcpy(h->acc + h->acc_len, samples + accepted, take * sizeof(int16_t));
        h->acc_len += take;
        accepted += take;

        if (h->acc_len == frame) {
            int rc = tx_enqueue_wait(h->tx, h->acc, frame, timeout_ms);
            if (rc != X6200_AUDIO_OK)
                return (int)accepted; /* the whole frame stays pending */
            h->acc_len = 0;
        }
    }

    return (int)accepted;
}

int x6200_flow_audio_drain(x6200_flow_audio_t *h, int timeout_ms)
{
    if (h != &audio_handle || !h->open)
        return X6200_AUDIO_ERR_HANDLE;

    pthread_mutex_lock(&config_lock);
    uint32_t frame = frame_samples;
    bool running = reader_running;
    pthread_mutex_unlock(&config_lock);

    if (!running)
        return X6200_AUDIO_ERR_NOT_RUNNING;

    if (h->acc_len == frame && frame > 0) {
        int rc = tx_enqueue_wait(h->tx, h->acc, frame, timeout_ms);
        if (rc != X6200_AUDIO_OK)
            return rc;
        h->acc_len = 0;
    }

    pthread_mutex_lock(&tx_lock);

    struct timespec deadline;
    if (timeout_ms >= 0)
        deadline_from_now(&deadline, timeout_ms);

    while (tx_count > 0 || tx_inflight > 0) {
        if (!writer_running) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_NOT_RUNNING;
        }
        if (timeout_ms == 0) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_TIMEOUT;
        }

        int rc = timeout_ms < 0 ? pthread_cond_wait(&tx_cond, &tx_lock)
                                : pthread_cond_timedwait(&tx_cond, &tx_lock, &deadline);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&tx_lock);
            return X6200_AUDIO_ERR_TIMEOUT;
        }
    }

    pthread_mutex_unlock(&tx_lock);

    return X6200_AUDIO_OK;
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