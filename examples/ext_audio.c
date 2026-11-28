/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2026 Georgy Dyuldin aka R2RFE
 */

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <aether_radio/x6200_control/control.h>
#include <aether_radio/x6200_control/low/flow.h>
#include <unistd.h>

static FILE *wav;
static uint32_t wav_rate;
static uint64_t wav_data_bytes;
static volatile sig_atomic_t stop_requested;

#define WAV_CHANNELS 1
#define WAV_BITS 16

static void put_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void wav_write_header(FILE *f, uint32_t rate, uint32_t data_bytes)
{
    uint8_t h[44];
    const uint16_t block_align = WAV_CHANNELS * (WAV_BITS / 8);
    const uint32_t byte_rate = rate * block_align;

    memcpy(h + 0, "RIFF", 4);
    put_u32_le(h + 4, 36 + data_bytes);
    memcpy(h + 8, "WAVE", 4);

    memcpy(h + 12, "fmt ", 4);
    put_u32_le(h + 16, 16);
    put_u16_le(h + 20, 1);
    put_u16_le(h + 22, WAV_CHANNELS);
    put_u32_le(h + 24, rate);
    put_u32_le(h + 28, byte_rate);
    put_u16_le(h + 32, block_align);
    put_u16_le(h + 34, WAV_BITS);

    memcpy(h + 36, "data", 4);
    put_u32_le(h + 40, data_bytes);

    fwrite(h, 1, sizeof(h), f);
}

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void on_audio(x6200_audio_route_t route, uint8_t seq, const int16_t *samples, size_t count,
                     void *user)
{
    (void)seq;
    (void)user;

    if (route == X6200_ROUTE_DEMOD && wav != NULL) {
        fwrite(samples, sizeof(*samples), count, wav);
        wav_data_bytes += count * sizeof(*samples);
    }

    int32_t peak = 0;
    for (size_t i = 0; i < count; i++) {
        int32_t v = samples[i] < 0 ? -samples[i] : samples[i];
        if (v > peak)
            peak = v;
    }

    static unsigned frames = 0;
    if ((frames++ % 100) == 0)
        printf("%s: %zu samples, peak %d\n", route == X6200_ROUTE_DEMOD ? "DEMOD" : "MIC", count,
               (int)peak);
}

static void on_telemetry(const x6200_telemetry_t *pack, void *user)
{
    (void)user;

    static uint32_t cnt = 0;
    if (++cnt <= 40)
        return;

    cnt = 0;

    if (pack->format == X6200_TELEMETRY_V1)
        printf("v1 dbm=%d txpwr=%u vswr=%u freq=%u noise=%d\n", pack->pack.v1.dbm,
               pack->pack.v1.tx_power, pack->pack.v1.vswr, pack->pack.v1.freq,
               pack->pack.v1.noise_dbm);
    else
        printf("oem dbm=%u txpwr=%u vswr=%u\n", pack->pack.oem.dbm, pack->pack.oem.tx_power,
               pack->pack.oem.vswr);
}

static void wav_finalize(void)
{
    uint32_t data_bytes;

    if (wav == NULL)
        return;

    if (wav_data_bytes > 0xFFFFFFFFu) {
        printf("Recording exceeds the 4 GiB WAV limit, header truncated\n");
        data_bytes = 0xFFFFFFFFu;
    } else {
        data_bytes = (uint32_t)wav_data_bytes;
    }

    rewind(wav);
    wav_write_header(wav, wav_rate, data_bytes);
    fclose(wav);
    wav = NULL;

    printf("Wrote %u bytes (%llu samples)\n", data_bytes,
           (unsigned long long)(wav_data_bytes / (WAV_BITS / 8)));
}

int main(int argc, char **argv)
{
    bool profile_v1 = false;
    bool tap_audio = false;
    bool set_tx_filter = false;
    float cessb_db = -1.0f;
    float cw_peak_q = -1.0f;
    int16_t tx_filter_low = 0;
    int16_t tx_filter_high = 0;
    const char *wav_path = "ext_audio.wav";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--v1") == 0) {
            profile_v1 = true;
        } else if (strcmp(argv[i], "--tap-audio") == 0) {
            tap_audio = true;
        } else if (strncmp(argv[i], "--cessb=", 8) == 0) {
            cessb_db = strtof(argv[i] + 8, NULL);
        } else if (strncmp(argv[i], "--cw-peak=", 10) == 0) {
            cw_peak_q = strtof(argv[i] + 10, NULL);
        } else if (strncmp(argv[i], "--tx-filter=", 12) == 0) {
            int low, high;
            if (sscanf(argv[i] + 12, "%d,%d", &low, &high) == 2) {
                tx_filter_low = (int16_t)low;
                tx_filter_high = (int16_t)high;
                set_tx_filter = true;
            }
        } else {
            wav_path = argv[i];
        }
    }

    if (!x6200_control_init()) {
        return 1;
    }

    if (!x6200_flow_init()) {
        return 1;
    }

    x6200_ext_caps_t caps;
    if (!x6200_control_ext_probe(&caps)) {
        printf("Extended stream not supported, staying on the default stream\n");
        return 0;
    }

    printf("Extended stream: layout %u, %u Hz, %u samples/frame\n", caps.layout_version,
           caps.audio_sample_rate, caps.audio_frame_samples);

    wav = fopen(wav_path, "wb");
    if (wav == NULL) {
        perror(wav_path);
        return 1;
    }

    wav_rate = caps.audio_sample_rate;
    wav_write_header(wav, wav_rate, 0);
    printf("Recording %s to %s (%u Hz, %u-bit, mono)\n", "DEMOD", wav_path, wav_rate, WAV_BITS);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    x6200_flow_set_audio_callback(on_audio, NULL);

    if (!x6200_control_ext_enter(&caps)) {
        printf("Failed to enter the extended stream\n");
        wav_finalize();
        return 1;
    }
    if (!x6200_control_ext_set_routes(X6200_ROUTE_DEMOD)) {
        printf("Failed to set the DEMOD route\n");
        wav_finalize();
        return 1;
    }

    if (profile_v1) {
        if (!x6200_control_ext_set_telemetry_profile(1)) {
            printf("Failed to select telemetry profile 1\n");
            wav_finalize();
            return 1;
        }
        printf("Telemetry profile 1 (v1 packet) selected\n");
    }

    if (set_tx_filter) {
        if (!x6200_control_ext_set_tx_filter(tx_filter_low, tx_filter_high))
            printf("Failed to set the TX filter\n");
        else
            printf("TX filter %d..%d Hz\n", tx_filter_low, tx_filter_high);
    }

    if (cessb_db >= 0.0f) {
        if (!x6200_control_ext_set_cessb(true, cessb_db))
            printf("Failed to set CESSB\n");
        else
            printf("CESSB enabled at %.1f dB\n", cessb_db);
    }

    if (cw_peak_q >= 0.0f) {
        if (!x6200_control_ext_set_cw_peak(true, cw_peak_q))
            printf("Failed to set the CW peak filter\n");
        else
            printf("CW peak filter enabled, Q %.1f\n", cw_peak_q);
    }

    if (tap_audio) {
        if (!x6200_control_ext_set_demod_tap(X6200_DEMOD_TAP_AUDIO))
            printf("Failed to select the audio demod tap\n");
        else
            printf("Demod tap: processed audio\n");
    }

    x6200_flow_set_telemetry_callback(on_telemetry, NULL);

    if (!x6200_flow_start()) {
        printf("Failed to start the stream threads\n");
        wav_finalize();
        return 1;
    }

    while (!stop_requested)
        pause();

    x6200_flow_stop();

    x6200_audio_stats_t stats;
    x6200_flow_get_audio_stats(&stats);
    printf("audio: rx %u frames, %u gaps (%u silent), %u dropped, drift %d ppm\n", stats.rx_frames,
           stats.rx_gaps, stats.rx_silence_frames, stats.rx_dropped, stats.drift_ppm);

    wav_finalize();
    return 0;
}
