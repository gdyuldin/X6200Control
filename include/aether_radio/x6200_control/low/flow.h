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
#include "aether_radio/x6200_control/low/custom_protocol.h"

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

    bool : 1;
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
    uint8_t dbm;
    uint8_t tx_power;
    uint8_t vswr;
    uint8_t alc_level;
    uint8_t vext;
    uint8_t vbat;
    uint8_t batcap;
    uint8_t reserved_2;
    uint32_t atu_params;
    uint32_t reserved_3[3];
    uint32_t hkey;

    uint32_t crc;
} x6200_flow_t;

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

/* Telemetry v1 packet (version 0). Sent only over the custom COBS stream when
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

    uint32_t crc;
} x6200_telemetry_flow_v1_t;

/* Compile-time guard: the on-wire v1 packet is exactly 1060 bytes. */
typedef char
    x6200_telemetry_flow_v1_size_must_be_1060[sizeof(x6200_telemetry_flow_v1_t) == 1060 ? 1 : -1];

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
 * x6200_flow_reset_audio_stats(). `rx_gaps` counts sequence discontinuities;
 * `rx_silence_frames` counts the silent frames synthesized for them (bounded
 * per gap). */
typedef struct
{
    uint32_t rx_frames;
    uint32_t rx_silence_frames;
    uint32_t rx_gaps;
    uint32_t rx_duplicates;
    uint32_t tx_frames;
    uint32_t tx_dropped;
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
 * audio even when the application does not poll. Audio callbacks are invoked
 * as frames arrive (no telemetry-dependent pacing); telemetry callbacks are
 * dispatched on a separate thread so a slow telemetry consumer cannot delay
 * audio.
 *
 * Callbacks must not call the blocking flow_read*() functions or
 * x6200_flow_start()/x6200_flow_stop()/x6200_flow_restart(). Sample pointers
 * are valid only for the call.
 */
AETHER_X6200CTRL_API bool x6200_flow_start(void);
AETHER_X6200CTRL_API void x6200_flow_stop(void);
AETHER_X6200CTRL_API bool x6200_flow_is_running(void);

/*
 * Custom audio stream (COBS framing). Entering is one-way per firmware boot.
 * x6200_flow_enter_custom() only configures the decoder; it does not read the
 * port or wait for a packet.
 *
 * RX frames are checked against the per-route 8-bit sequence. A gap is filled
 * with silent frames (at most X6200_AUDIO_MAX_GAP_FRAMES, 32) before the new
 * frame is delivered; a duplicate is dropped.
 */
typedef void (*x6200_audio_callback_t)(x6200_audio_route_t route, uint8_t seq,
                                       const int16_t *samples, size_t count, void *user);

typedef void (*x6200_telemetry_callback_t)(const x6200_telemetry_t *pack, void *user);

AETHER_X6200CTRL_API void x6200_flow_set_audio_callback(x6200_audio_callback_t cb, void *user);
AETHER_X6200CTRL_API void x6200_flow_set_telemetry_callback(x6200_telemetry_callback_t cb,
                                                            void *user);
AETHER_X6200CTRL_API bool x6200_flow_enter_custom(const x6200_custom_caps_t *caps, uint32_t routes);
AETHER_X6200CTRL_API void x6200_flow_set_routes(uint32_t routes);
AETHER_X6200CTRL_API bool x6200_flow_is_custom(void);
AETHER_X6200CTRL_API uint32_t x6200_flow_frame_samples(void);

/*
 * Queue one TX frame for a custom route. While the stream is started the
 * library-owned writer thread sends it (sequence assigned at send time); with
 * the stream stopped the call writes synchronously. `count` must equal
 * x6200_flow_frame_samples(). The route must be enabled in the mask. A full
 * queue drops its oldest frame.
 */
AETHER_X6200CTRL_API bool x6200_flow_send_audio(x6200_audio_route_t route, const int16_t *samples,
                                                size_t count);

AETHER_X6200CTRL_API void x6200_flow_get_audio_stats(x6200_audio_stats_t *out);
AETHER_X6200CTRL_API void x6200_flow_reset_audio_stats(void);
