/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg aka R1CBU
 *  Copyright (c) 2022 Rui Oliveira aka CT7ALW
 */

#pragma once

#include "aether_radio/x6200_control/api.h"
#include "aether_radio/x6200_control/low/ext_protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define X6200_HKEY_SPCH 0xC1
#define X6200_HKEY_TUNER 0xC2
#define X6200_HKEY_XFC 0xC4
#define X6200_HKEY_UP 0x84
#define X6200_HKEY_DOWN 0x04
#define X6200_HKEY_VM 0x81
#define X6200_HKEY_NW 0x82
#define X6200_HKEY_F1 0x48
#define X6200_HKEY_F2 0x44
#define X6200_HKEY_1 0xE1
#define X6200_HKEY_2 0xE2
#define X6200_HKEY_3 0xE4
#define X6200_HKEY_4 0x61
#define X6200_HKEY_5 0x62
#define X6200_HKEY_6 0x64
#define X6200_HKEY_7 0xA1
#define X6200_HKEY_8 0xA2
#define X6200_HKEY_9 0xA4
#define X6200_HKEY_DOT 0x21
#define X6200_HKEY_0 0x22
#define X6200_HKEY_CE 0x24
#define X6200_HKEY_MODE 0xE8
#define X6200_HKEY_FIL 0x68
#define X6200_HKEY_GENE 0xA8
#define X6200_HKEY_FINP 0x28

typedef struct
{
    bool resync : 1;
    bool tx : 1;
    bool atu_status : 1;
    bool vext : 1;

    bool charging : 1;
    bool battery_not_found : 1;
    bool battery_high_temp : 1;
    bool pa_high_temp : 1;

    bool adc_overload: 1;
    bool : 1;
    bool : 1;
    bool power_key : 1;

    bool sql_mute : 1; // Flags 12 and 13 controls visibility of widget. 13 used if mode perhaps
                       // below 10.
    bool sql_fm_mute : 1;
    bool dc_in_too_low : 1;
    bool flag15 : 1;

    bool battery_low_temp : 1;
    uint32_t : 15;
} x6200_flow_flags_t;

typedef struct __attribute__((__packed__))
{
    uint32_t magic;
    uint8_t samples[512];

    x6200_flow_flags_t flag;
    int8_t dbm;
    uint8_t tx_power;
    uint8_t vswr;
    uint8_t alc_level;
    uint8_t vext; /* 0.1 V */
    uint8_t vbat; /* 0.1 V */
    int8_t batcap; /* % */
    int8_t bat_temp; /* degC */
    uint32_t atu_params; /* packed L/C/switch */
    uint16_t shutdown_count; /* seconds to auto-off */
    int8_t tx_audio_level; /* 0.2 dB; -128 = invalid */
    uint8_t reserved_3[9];
    uint32_t hkey;

    uint32_t crc;
} x6200_flow_t;

/* Compile-time guard: the on-wire OEM packet is exactly 552 bytes. */
typedef char x6200_flow_size_must_be_552[sizeof(x6200_flow_t) == 552 ? 1 : -1];

/*
 * Telemetry packet magic: the wire bytes are `AA 55 55 <ver>`, the last (most
 * significant) byte carries the packet version. As a little-endian word that is
 * `0x005555AA | (ver << 24)`; the OEM packet above is the `ver == 0xAA` case.
 */
#define X6200_TELEMETRY_MAGIC_MASK 0x00FFFFFFu
#define X6200_TELEMETRY_MAGIC 0x005555AAu
#define X6200_TELEMETRY_VERSION_OEM 0xAAu
#define X6200_TELEMETRY_VERSION_V1 0x00u
#define X6200_TELEMETRY_FLOW_V1_FFT_BINS 1024u

/* Telemetry v1 packet (version 0). Sent only over the extended COBS stream when
 * telemetry profile 1 is selected; see docs/mcu-protocol.md. */
typedef struct __attribute__((__packed__))
{
    uint32_t magic; /* AA 55 55 00 */
    uint8_t samples[X6200_TELEMETRY_FLOW_V1_FFT_BINS];

    x6200_flow_flags_t flag;
    int8_t dbm;
    uint8_t tx_power;
    uint8_t vswr;
    uint8_t alc_level;
    uint8_t vext; /* 0.1 V */
    uint8_t vbat; /* 0.1 V */
    int8_t batcap; /* % */
    int8_t bat_temp; /* degC */
    uint32_t atu_params; /* packed L/C/switch */
    uint16_t shutdown_count; /* seconds to auto-off */
    uint32_t freq; /* RX (TX while transmitting), Hz */
    uint8_t bw_exp; /* display bandwidth exponent */
    int8_t noise_dbm; /* demod passband noise */
    uint32_t hkey;
    int8_t tx_audio_level; /* 0.2 dB; -128 = invalid */
    uint8_t reserved[3];

    uint32_t crc;
} x6200_telemetry_flow_v1_t;

/* Compile-time guard: the on-wire v1 packet is exactly 1064 bytes. */
typedef char
    x6200_telemetry_flow_v1_size_must_be_1064[sizeof(x6200_telemetry_flow_v1_t) == 1064 ? 1 : -1];

typedef enum
{
    X6200_TELEMETRY_OEM = 0,
    X6200_TELEMETRY_V1 = 1,
} x6200_telemetry_format_t;

/* Version-tagged telemetry packet returned by x6200_flow_read_telemetry(). New
 * formats add a member to the union and a value to the enum. */
typedef struct
{
    x6200_telemetry_format_t format;
    union
    {
        x6200_flow_t oem;
        x6200_telemetry_flow_v1_t v1;
    } pack;
} x6200_telemetry_t;

/* Maximum number of silent frames inserted for one RX sequence break. */
#define X6200_AUDIO_MAX_GAP_FRAMES 32u

/* Stream statistics. All counters are cumulative until
 * x6200_flow_reset_audio_stats(). `rx_gaps` counts transport sequence
 * discontinuities and `rx_silence_frames` the silent frames synthesized for
 * them (bounded per gap); `rx_dropped` counts frames lost locally because a
 * consumer did not keep up with the delivery buffers. `drift_ppm` is the
 * estimated host/MCU audio clock delta in parts per million (positive = MCU
 * faster); it is 0 until enough RX audio has been observed and is frozen while
 * the radio transmits. */
typedef struct
{
    uint32_t rx_frames;
    uint32_t rx_silence_frames;
    uint32_t rx_gaps;
    uint32_t rx_dropped;
    uint32_t tx_frames;
    uint32_t tx_dropped;
    int32_t drift_ppm;
} x6200_audio_stats_t;

/* Functions */

AETHER_X6200CTRL_API bool x6200_flow_init();

/* Usually a packet arrives every 35ms, sometimes the serial port dies. And then you have to reset
 * it. */

AETHER_X6200CTRL_API bool x6200_flow_restart();

/*
 * Blocking reads. They are only valid while the stream threads are stopped;
 * after x6200_flow_start() they return false and the library reads the port.
 */
AETHER_X6200CTRL_API bool x6200_flow_read(x6200_flow_t *pack);
AETHER_X6200CTRL_API bool x6200_flow_read_telemetry(x6200_telemetry_t *pack);

/*
 * Library-owned stream threads. After a successful x6200_flow_start() the
 * library reads the UART continuously and keeps consuming telemetry, keys and
 * audio even when the application does not poll. Telemetry callbacks are
 * dispatched on their own thread so a slow telemetry consumer cannot delay
 * audio. Audio frames are handed to a dedicated dispatcher thread through a
 * pair of delivery buffers: the reader never calls the audio callback itself,
 * so a slow consumer cannot stall UART parsing. If the consumer falls behind,
 * new frames are dropped (counted in rx_dropped) rather than the reader
 * blocking, so the delivered stream stays linear.
 *
 * Callbacks must not call the blocking flow_read*() functions or
 * x6200_flow_start()/x6200_flow_stop()/x6200_flow_restart(). Sample pointers
 * are valid only for the call.
 */
AETHER_X6200CTRL_API bool x6200_flow_start(void);
AETHER_X6200CTRL_API void x6200_flow_stop(void);
AETHER_X6200CTRL_API bool x6200_flow_is_running(void);

/*
 * Extended audio stream (COBS framing). Entering is one-way per firmware boot.
 * x6200_flow_enter_ext() only configures the decoder; it does not read the
 * port or wait for a packet. Call it before x6200_flow_start(): the delivery
 * buffers are sized from the negotiated frame length.
 *
 * Only one route is active per direction at a time. RX frames are checked
 * against the per-route 8-bit sequence; a transport gap (missing frames on the
 * link) is repaired with silent frames (at most X6200_AUDIO_MAX_GAP_FRAMES, 32)
 * before the new frame is delivered, so consumers see a continuous timeline.
 * Frames lost to a slow consumer (rx_dropped) are not repaired.
 */
typedef void (*x6200_audio_callback_t)(x6200_audio_route_t route, uint8_t seq,
                                       const int16_t *samples, size_t count, void *user);

typedef void (*x6200_telemetry_callback_t)(const x6200_telemetry_t *pack, void *user);

AETHER_X6200CTRL_API void x6200_flow_set_audio_callback(x6200_audio_callback_t cb, void *user);
AETHER_X6200CTRL_API void x6200_flow_set_telemetry_callback(x6200_telemetry_callback_t cb,
                                                            void *user);
AETHER_X6200CTRL_API bool x6200_flow_enter_ext(const x6200_ext_caps_t *caps, uint32_t routes);
AETHER_X6200CTRL_API void x6200_flow_set_routes(uint32_t routes);
AETHER_X6200CTRL_API bool x6200_flow_is_ext(void);
AETHER_X6200CTRL_API uint32_t x6200_flow_frame_samples(void);

/*
 * Audio handle: one object for the whole stream. A route is a direction's mode
 * (RX: DEMOD or MIC, TX: PLAY or TXIN), so open() takes one route per direction
 * (0 means "off"); PLAY and TXIN cannot be active together. The library owns
 * UART timing: set_tx() selects the TX route and the library paces the frames
 * to the negotiated rate (sending silence on underrun), so the caller only
 * feeds PCM. The caller resamples to x6200_flow_audio_rate() itself.
 *
 * x6200_flow_audio_open() requires the extended stream to be enabled and the flow
 * not started yet. Only one handle may be open at a time.
 */
typedef struct x6200_flow_audio x6200_flow_audio_t;

typedef enum
{
    X6200_AUDIO_OK = 0,
    X6200_AUDIO_ERR_ARGS = -1,
    X6200_AUDIO_ERR_HANDLE = -2,
    X6200_AUDIO_ERR_ROUTE = -3,
    X6200_AUDIO_ERR_NOT_EXT = -4,
    X6200_AUDIO_ERR_NOT_RUNNING = -5,
    X6200_AUDIO_ERR_TIMEOUT = -6,
    X6200_AUDIO_ERR_SUSPENDED = -7,
    X6200_AUDIO_ERR_UART = -8,
} x6200_audio_error_t;

/* Event delivered on the audio dispatcher thread. STREAM_START fires on the
 * first frame of a new RX stream (open or after set_rx), so the caller can
 * reset its resampler / DSP state. */
#define X6200_AUDIO_EVENT_STREAM_START 0x1u
typedef void (*x6200_audio_event_callback_t)(x6200_audio_route_t route, uint32_t events,
                                             void *user);

AETHER_X6200CTRL_API x6200_flow_audio_t *x6200_flow_audio_open(x6200_audio_route_t rx,
                                                               x6200_audio_route_t tx);
AETHER_X6200CTRL_API void x6200_flow_audio_close(x6200_flow_audio_t *h);
AETHER_X6200CTRL_API void x6200_flow_audio_set_event_callback(x6200_flow_audio_t *h,
                                                              x6200_audio_event_callback_t cb,
                                                              void *user);
AETHER_X6200CTRL_API uint32_t x6200_flow_audio_rate(void);

/* Switch a direction's route: the queue/buffers for that direction are cleared
 * and the next RX frame raises STREAM_START again. */
AETHER_X6200CTRL_API int x6200_flow_audio_set_rx(x6200_flow_audio_t *h, x6200_audio_route_t route);
AETHER_X6200CTRL_API int x6200_flow_audio_set_tx(x6200_flow_audio_t *h, x6200_audio_route_t route);

/*
 * Feed TX PCM at x6200_flow_audio_rate(), any count: the library buffers the
 * partial frame and sends whole frames. Returns the number of samples accepted
 * (>= 0, may be short of `count`) or a negative x6200_audio_error_t. A full
 * queue is waited on for timeout_ms (0 = no wait, < 0 = forever) and the call
 * returns X6200_AUDIO_ERR_TIMEOUT; the caller retries with the remaining
 * samples. Draining blocks for timeout_ms until the queue and the in-flight
 * frame are sent.
 */
AETHER_X6200CTRL_API int x6200_flow_audio_write(x6200_flow_audio_t *h, const int16_t *samples,
                                                size_t count, int timeout_ms);
AETHER_X6200CTRL_API int x6200_flow_audio_drain(x6200_flow_audio_t *h, int timeout_ms);

AETHER_X6200CTRL_API void x6200_flow_get_audio_stats(x6200_audio_stats_t *out);
AETHER_X6200CTRL_API void x6200_flow_reset_audio_stats(void);
