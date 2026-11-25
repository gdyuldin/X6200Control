/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg a.k.a. R1CBU
 *  Copyright (c) 2022 Rui Oliveira a.k.a. CT7ALW
 */

#pragma once

#include "aether_radio/x6200_control/api.h"
#include "aether_radio/x6200_control/low/custom_protocol.h"

#include <stdbool.h>
#include <stdint.h>

#define I2C_REG_T(fields) typedef union { uint32_t i; struct fields v; }

/*
 * MCU command block.
 *
 * The host writes one 32-bit argument per command at register offset
 * `cmd * 4` (0x0000 .. 0xD7) of the baseband command block. The MCU applies
 * only the words whose value changed against its own shadow, so re-sending
 * the whole block is harmless. See docs/mcu-protocol.md.
 */
typedef enum
{
    x6200_vfoa_ham_band = 0,    // VFO A amateur-band index (22 = none)
    x6200_vfoa_freq,            // VFO A frequency, Hz
    x6200_vfoa_att,             // VFO A attenuator (x6200_att_t)
    x6200_vfoa_pre,             // VFO A preamp (x6200_pre_t)
    x6200_vfoa_mode,            // VFO A mode (x6200_mode_t)
    x6200_vfoa_agc,             // VFO A AGC (x6200_agc_t)

    x6200_vfob_ham_band = 6,    // VFO B amateur-band index
    x6200_vfob_freq,            // VFO B frequency, Hz
    x6200_vfob_att,             // VFO B attenuator
    x6200_vfob_pre,             // VFO B preamp
    x6200_vfob_mode,            // VFO B mode
    x6200_vfob_agc,             // VFO B AGC

    x6200_sple_atue_trx = 12,   // split/ATU/PTT/... flags, see x6200_sple bit enum
    x6200_vi_vm,                // selected VFO (bits0..7) + VM flag (bit16)
    x6200_rxvol,                // RX audio volume
    x6200_rfg_txpwr,            // RF gain (bits0..7) | TX power in 0.1 W (bits8..15)

    x6200_atu_network = 17,     // ATU L/C network word

    x6200_ling_loutg_imicg_hmicg = 20, // line-in | line-out | int-mic | hand-mic gains (one byte each)
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, // mic sel, PTT mode, charger, sp mode, aux IQ, sqlthr, sql-fm, sql enable
    x6200_voxg_voxag_voxdly_voxe, // VOX gain (bits0..6) | ag (7..13) | delay (14..25) | enable (26)
    x6200_nrthr_nbw_nbthr_nre_nbe, // NR threshold (0..7) | NB width (8..15) | NB threshold (16..23) | NR en (24) | NB en (25)
    x6200_dnfcnt_dnfwidth_dnfmode,   // DNF centre (0..11) | DNF width (12..23) | DNF mode (24..25)
    x6200_cmplevel_cmpe,          // compressor level (bits0..3) | compressor enable (bit4)
    // 26 - 1, 0  (unused gap)
    x6200_agcknee_agcslope_agchang = 27, // AGC knee (0..7) | slope (8..11) | hang (12)
    x6200_agctime,                // AGC time constant, ms
    x6200_monilevel_fftdec_fftzoomcw, // monitor level (0..7) | FFT decimation (8..11) | FFT zoom CW (12..15)
    x6200_rxfilter,               // generic RX filter window (low<<16 | high)

    x6200_reg_32 = 32,            // misc register (CW decoder threshold/switch, ...)
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain, // keyer speed/mode/iambic/CW tone/vol/train
    x6200_qsktime_kr,             // QSK time (bits0..15) | dot-dash ratio * 10 (bits16..31)
    x6200_rxeq,                   // RX EQ: five signed 5-bit bands + enable (bit25)
    x6200_rxeqwfm,                // RX EQ for WFM
    x6200_miceq,                  // MIC EQ

    x6200_biasdrive_biasfinal = 41, // PA bias: drive (bits0..15) | final (bits16..31)
    x6200_rit,                    // RIT offset
    x6200_xit,                    // XIT offset
    x6200_filter_ssb,             // SSB filter window
    x6200_filter_ssb_2,           // second SSB filter window
    x6200_filter_cw,              // CW filter window
    x6200_filter_am,              // AM filter window
    x6200_filter_nfm,             // NFM filter window
    x6200_filter_wfm,             // WFM filter window

    // 46..52 are not used by this library; the MCU command block supports
    // slots up to x6200_last (53).
    x6200_last = 53
} x6200_cmd_enum_t;

/* Regs x6200_vfoa... x6200_vfob... */

typedef enum
{
    x6200_agc_off = 0,
    x6200_agc_slow = 1,
    x6200_agc_fast = 2,
    x6200_agc_auto = 3
} x6200_agc_t;

typedef enum
{
    x6200_att_off = 0,
    x6200_att_on = 1
} x6200_att_t;

typedef enum
{
    x6200_mode_lsb = 0,
    x6200_mode_lsb_dig = 1,
    x6200_mode_usb = 2,
    x6200_mode_usb_dig = 3,
    x6200_mode_cw = 4,
    x6200_mode_cwr = 5,
    x6200_mode_am = 6,
    x6200_mode_sam = 7,
    x6200_mode_nfm = 8,
    x6200_mode_wfm = 9,
} x6200_mode_t;

typedef enum
{
    x6200_pre_off = 0,
    x6200_pre_on = 1
} x6200_pre_t;

/* Reg x6200_sple_atue_trx */

/*
 * Bit flags packed into the x6200_sple_atue_trx command word. The MCU unpacks
 * them into its report/config state (see docs/mcu-protocol.md).
 */
enum
{
    x6200_sple = 0x00002,             // split operation
    x6200_voice_rec = 0x00008,        // voice recorder
    x6200_swrscan_trx = 0x00010,      // SWR scan
    x6200_tune_flag = 0x00020,        // ATU tune in progress
    x6200_atue = 0x01000,             // ATU enabled
    x6200_atu_tune = 0x02000,         // start ATU tuning (with host cmd 0x8004)
    x6200_modem_trx = 0x04000,        // data/modem mode
    x6200_calibration = 0x08000,      // calibration mode
    x6200_power_off = 0x10000,        // power off request
    x6200_iptt = 0x40000,             // "internal PTT"; meaning not fully confirmed
    x6200_calibration_trx = 0x100000, // calibration-transmit enable
    x6200_bias_drive_off = 0x200000,  // disable PA driver bias
    x6200_bias_final_off = 0x400000,  // disable PA final bias
};

typedef enum
{
    x6200_key_manual = 0,
    x6200_key_auto_left = 1,
    x6200_key_auto_right = 2
} x6200_key_mode_t;

typedef enum
{
    x6200_iambic_a = 0,
    x6200_iambic_b = 1
} x6200_iambic_mode_t;

typedef enum {
    x6200_mic_builtin = 0,
    x6200_mic_handle,
    x6200_mic_auto
} x6200_mic_sel_t;

typedef enum {
    x6200_comp_off = 0,
    x6200_comp_1_2,
    x6200_comp_1_4,
    x6200_comp_1_8
} x6200_comp_level_t;

typedef enum {
    x6200_dnf_off = 0,
    x6200_dnf_manual,
    x6200_dnf_auto,
} x6200_dnf_mode_t;

/* Typed views of the multi-field command words. Field order follows the
 * little-endian bit layout of the 32-bit word; see x6200_cmd_enum_t. */

I2C_REG_T({
    uint32_t vfo: 8;        // bits 0..7
    uint32_t _rsvd_8: 8;    // bits 8..15
    uint32_t vm: 1;         // bit 16
    uint32_t _rsvd_17: 15;  // bits 17..31
}) x6200_vi_vm_t;

I2C_REG_T({
    uint8_t rfg;            // bits 0..7
    uint8_t txpwr;          // bits 8..15
    uint16_t _rsvd_16;      // bits 16..31
}) x6200_rfg_txpwr_t;

I2C_REG_T({
    uint8_t ling;           // bits 0..7
    uint8_t loutg;          // bits 8..15
    uint8_t imicg;          // bits 16..23
    uint8_t hmicg;          // bits 24..31
}) x6200_ling_loutg_imicg_hmicg_t;

I2C_REG_T({
    uint32_t mic: 2;        // bits 0..1
    uint32_t ptt_mode: 2;   // bits 2..3
    uint32_t charger: 1;    // bit 4
    uint32_t spmode: 1;     // bit 5
    uint32_t aux_iq_gen: 1; // bit 6
    uint32_t _rsvd_7: 1;    // bit 7
    uint32_t sql: 8;        // bits 8..15
    uint32_t sql_fm: 8;     // bits 16..23
    uint32_t sql_en: 1;     // bit 24
    uint32_t _rsvd_25: 7;   // bits 25..31
}) x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t;

I2C_REG_T({
    uint8_t monilevel;      // bits 0..7
    uint8_t fft_dec: 4;     // bits 8..11
    uint8_t fft_zoom_cw: 4; // bits 12..15
    uint16_t _rsvd_16;      // bits 16..31
}) x6200_monilevel_fftdec_fftzoomcw_t;

I2C_REG_T({
    uint32_t speed: 8;      // bits 0..7
    uint32_t key_mode: 2;   // bits 8..9
    uint32_t iambic: 2;     // bits 10..11
    uint32_t cw_tone: 11;   // bits 12..22
    uint32_t cw_vol: 6;     // bits 23..28
    uint32_t cw_train: 1;   // bit 29
    uint32_t _rsvd_30: 2;   // bits 30..31
}) x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t;

I2C_REG_T({
    uint16_t qsk_time;      // bits 0..15
    uint16_t key_ratio;     // bits 16..31
}) x6200_qsktime_kr_t;

I2C_REG_T({
    uint32_t centre: 12;    // bits 0..11
    uint32_t width: 12;     // bits 12..23
    uint32_t mode: 2;       // bits 24..25
    uint32_t _rsvd_26: 6;   // bits 26..31
}) x6200_dnfcnt_dnfwidth_dnfmode_t;

I2C_REG_T({
    uint32_t knee: 8;       // bits 0..7
    uint32_t slope: 4;      // bits 8..11
    uint32_t hang: 1;       // bit 12
    uint32_t _rsvd_13: 19;  // bits 13..31
}) x6200_agcknee_agcslope_agchang_t;

I2C_REG_T({
    uint32_t gain: 7;       // bits 0..6
    uint32_t ag: 7;         // bits 7..13
    uint32_t delay: 12;     // bits 14..25
    uint32_t on: 1;         // bit 26
    uint32_t _rsvd_27: 5;   // bits 27..31
}) x6200_vox_t;

I2C_REG_T({
    uint32_t nr_level: 8;   // bits 0..7
    uint32_t nb_width: 8;   // bits 8..15
    uint32_t nb_level: 8;   // bits 16..23
    uint32_t nre: 1;        // bit 24
    uint32_t nbe: 1;        // bit 25
    uint32_t _rsvd_26: 6;   // bits 26..31
}) x6200_nrthr_nbw_nbthr_nre_nbe_t;

I2C_REG_T({
    uint32_t level: 4;      // bits 0..3
    uint32_t on: 1;         // bit 4
    uint32_t _rsvd_5: 27;   // bits 5..31
}) x6200_cmplevel_cmpe_t;

I2C_REG_T({
    uint32_t p1: 5;         // bits 0..4
    uint32_t p2: 5;         // bits 5..9
    uint32_t p3: 5;         // bits 10..14
    uint32_t p4: 5;         // bits 15..19
    uint32_t p5: 5;         // bits 20..24
    uint32_t on: 1;         // bit 25
    uint32_t _rsvd_26: 6;   // bits 26..31
}) x6200_eq_t;

I2C_REG_T({
    uint16_t drive;         // bits 0..15
    uint16_t final;         // bits 16..31
}) x6200_biasdrive_biasfinal_t;

I2C_REG_T({
    uint16_t high;          // bits 0..15
    uint16_t low;           // bits 16..31
}) x6200_rxfilter_t;

I2C_REG_T({
    uint16_t low;           // bits 0..15
    uint16_t high;          // bits 16..31
}) x6200_ssb_filter_t;

/* Extended-page words (custom firmware). See custom_protocol.h / X6200_EXT_CMD_*. */

I2C_REG_T({
    int16_t f_high;         // bits 0..15  LPF cutoff (upper passband edge)
    int16_t f_low;          // bits 16..31 HPF cutoff (lower passband edge)
}) x6200_tx_filter_t;

I2C_REG_T({
    uint32_t on: 1;         // bit 0
    uint32_t _rsvd_1: 7;    // bits 1..7
    uint32_t level: 8;      // bits 8..15, 0.1 dB
    uint32_t _rsvd_16: 16;  // bits 16..31
}) x6200_cessb_t;

I2C_REG_T({
    uint32_t on: 1;         // bit 0
    uint32_t _rsvd_1: 7;    // bits 1..7
    uint32_t q: 8;          // bits 8..15, 0.1
    uint32_t _rsvd_16: 16;  // bits 16..31
}) x6200_cw_peak_t;

/*
 * Host<->MCU register map (I2C slave 0x72).
 *
 * A transfer starts with a 16-bit big-endian register address, then reads or
 * writes data. See docs/mcu-protocol.md for the full protocol description.
 *
 * WRITES (host -> MCU):
 *   0x0000..0x00D7  command block, auto-increment;        offset = cmd*4
 *   0xF000..0xF1FA  calibration block;                    wrap mod 0x1FB
 *   0xFFFE          host command (16-bit, x6200_control_host_cmd)
 *
 * READS (MCU -> host):
 *   0x0000..0x0080  base/FPGA info (hw_ver@+0x01, fpga_ver@+0x21, fw_ver@+0x41, fw_date@+0x61)
 *   0x0100..0x02FA  calibration block (507 bytes)
 *   0x1000..        VFO A state (freq/mode, ...)
 *   0x1100..        VFO B state
 *   0x1200..        report state (VFO select, FFT decimation, ...)
 *   0x2000          1 = MCU/base ready
 *   0x3000..0x303F  counter table
 *   0x3040..0x3043  counter table
 */
#define X6200_REG_BASE_INFO    0x0000
#define X6200_REG_CMD_BLOCK    0x0000
#define X6200_REG_CALIB        0x0100
#define X6200_REG_VFOA_STATE   0x1000
#define X6200_REG_VFOB_STATE   0x1100
#define X6200_REG_REPORT       0x1200
#define X6200_REG_READY        0x2000
#define X6200_REG_COUNTERS     0x3000
#define X6200_REG_CALIB_WRITE  0xF000
#define X6200_REG_HOST_CMD     0xFFFE

/*
 * Host commands written to X6200_REG_HOST_CMD. The MCU dispatches them in its
 * main loop and reports each one as "[INFO] Host cmd = %04X, ...":
 *   0x8002  reset AGC
 *   0x8003  dump/update calibrate data (only reports the calibration block)
 *   0x8004  start ATU tuning
 *   0x8005  save calibrate data to EEPROM
 *   0x8009  power off
 *   0x800A  host IAP / reboot
 * (See docs/mcu-protocol.md.)
 */
#define X6200_HOST_CMD_RESET_AGC    0x8002
#define X6200_HOST_CMD_UPDATE_CALIB 0x8003
#define X6200_HOST_CMD_START_TUNE   0x8004
#define X6200_HOST_CMD_SAVE_CALIB   0x8005
#define X6200_HOST_CMD_POWER_OFF    0x8009
#define X6200_HOST_CMD_IAP_REBOOT   0x800A

/* Size of the calibration block exchanged over I2C (0x1FB). */
#define X6200_CALIBRATION_DATA_SIZE 507

/*
 * One calibrated TX band entry (20 bytes).
 *   lo / hi : band limits in Hz
 *   txe     : per-band TX enable (0 = band disabled)
 * The MCU reads these to decide whether transmission is allowed at the current
 * frequency; see docs/mcu-protocol.md.
 */
typedef struct __attribute__((__packed__))
{
    uint64_t lo;
    uint64_t hi;
    uint32_t txe;
} x6200_calib_band_t;

/*
 * Calibration block layout (507 bytes).
 *
 * Loaded from EEPROM at boot; read by the host at X6200_REG_CALIB and written
 * back at X6200_REG_CALIB_WRITE. A host-side write only changes the MCU RAM
 * copy; X6200_HOST_CMD_SAVE_CALIB stores it to EEPROM.
 *
 * Note: this is the raw little-endian image as stored on the MCU. Reserved
 * ranges are kept verbatim so the offsets and band table stay correct.
 * See docs/mcu-protocol.md.
 */
typedef struct __attribute__((__packed__))
{
    uint8_t  a_rsvd_00[0x8f];       // +0x000
    int16_t  smeter_offset_hf;      // +0x08f  S-Meter Offset (HF)
    int16_t  smeter_offset_vhf;     // +0x091  S-Meter Offset (VHF)
    uint8_t  a_rsvd_93[0x85];       // +0x093
    uint8_t  fullband_txe;          // +0x118  "Fullband Txe": 1 = allow TX outside the calibrated bands
    uint16_t bias_drive;            // +0x119  "Bias drive"  PA driver bias
    uint16_t bias_final;            // +0x11b  "Bias final"  PA final bias
    x6200_calib_band_t bands[11];   // +0x11d  160m, 80m, 60m, 40m, 30m, 20m, 17m, 15m, 12m, 10m, 6m
    uint8_t  version_marker;        // +0x1f9  'd' = valid calibration data
    uint8_t  version;               // +0x1fa
} x6200_calibration_data_t;

/* Compile-time guard: the struct must match the 507-byte MCU image. */
typedef char x6200_calibration_data_size_must_be_507[
    sizeof(x6200_calibration_data_t) == X6200_CALIBRATION_DATA_SIZE ? 1 : -1];

/*
 * Base/FPGA info block (129 bytes), read from X6200_REG_BASE_INFO.
 *
 * Raw little-endian image as returned by the MCU; every text field is
 * NUL-terminated. Offsets match the register map (see docs/mcu-protocol.md).
 */
typedef struct __attribute__((__packed__))
{
    uint8_t reserved;       // +0x00
    char    hw_ver[32];     // +0x01  base hardware version
    char    fpga_ver[32];   // +0x21  FPGA version
    char    fw_ver[32];     // +0x41  base/MCU firmware version
    char    fw_date[32];    // +0x61  base/MCU firmware build date
} x6200_base_info_t;

/* Compile-time guard: the struct must match the 129-byte MCU image. */
typedef char x6200_base_info_size_must_be_129[
    sizeof(x6200_base_info_t) == 129 ? 1 : -1];

/* Functions */

AETHER_X6200CTRL_API bool x6200_control_init();
AETHER_X6200CTRL_API bool x6200_control_cmd(x6200_cmd_enum_t cmd, uint32_t arg);
AETHER_X6200CTRL_API bool x6200_control_host_cmd(uint16_t data);
AETHER_X6200CTRL_API void x6200_control_idle();
AETHER_X6200CTRL_API bool x6200_control_set_band(uint32_t freq);
AETHER_X6200CTRL_API uint32_t x6200_control_get(x6200_cmd_enum_t cmd);

/*
 * Base/FPGA info (hw/fpga/fw versions + build date). Cache-only: the 129-byte
 * block is read from the MCU by x6200_control_init() and copied out here; the
 * data does not change while the firmware is running. Returns false if the cache
 * is empty — i.e. before x6200_control_init(), or after a firmware upgrade until
 * the next init (see x6200_control_invalidate_base_info).
 */
AETHER_X6200CTRL_API bool x6200_control_get_base_info(x6200_base_info_t *out);
AETHER_X6200CTRL_API char* x6200_control_get_fw_version();

/* Drop the cached base/FPGA info; the next getter re-reads it from the MCU.
 * Used after a base firmware upgrade. */
AETHER_X6200CTRL_NO_EXPORT void x6200_control_invalidate_base_info(void);

/*
 * Custom audio stream: layout/audio-parameter discovery and enabling over the
 * extended I2C page. Discovery reads the read-only layout word (no magic page
 * needed), never changes firmware state, and is safe on an OEM image (it then
 * reports "not supported"). Enabling is one-way per boot and also switches the
 * flow decoder to the custom COBS framing; it does not block and does not wait
 * for telemetry (start x6200_flow_start() or read explicitly to consume data).
 */
AETHER_X6200CTRL_API bool x6200_control_custom_discover(x6200_custom_caps_t *caps);
AETHER_X6200CTRL_API bool x6200_control_custom_enable(const x6200_custom_caps_t *caps,
                                                      uint32_t routes);
AETHER_X6200CTRL_API bool x6200_control_custom_set_routes(uint32_t routes);

/*
 * Select the telemetry packet profile: 0 = OEM, 1 = v1 (COBS-only). Sent as
 * custom command 6 on the extended page and only accepted while the custom
 * stream is active. The change is one-way until the base firmware is reflashed.
 */
AETHER_X6200CTRL_API bool x6200_control_custom_set_telemetry_profile(uint32_t profile);

/*
 * Extended-page TX/DSP controls (custom firmware only; no effect on an OEM
 * image). Each writes one command word on the extended page.
 *
 *   tx filter  : band-pass edges in Hz (low = lower/HPF edge, high = upper/LPF
 *                edge); negative values are allowed for SSB-style offsets.
 *   cessb      : enable + level in dB, clamped to 6.0 dB by the base.
 *   cw peak    : enable + resonator Q (0.1 steps); the SDR setter clamps.
 *   demod tap  : source of the custom stream's demod frame (only meaningful
 *                while the custom stream is active).
 */
AETHER_X6200CTRL_API bool x6200_control_custom_set_tx_filter(int16_t low, int16_t high);
AETHER_X6200CTRL_API bool x6200_control_custom_set_cessb(bool on, float level_db);
AETHER_X6200CTRL_API bool x6200_control_custom_set_cw_peak(bool on, float q);
AETHER_X6200CTRL_API bool x6200_control_custom_set_demod_tap(x6200_demod_tap_t tap);

AETHER_X6200CTRL_NO_EXPORT void i2c_lock();
AETHER_X6200CTRL_NO_EXPORT void i2c_unlock();

/* While suspended, every I2C transfer fails immediately (returns false). Used
 * to keep the host off the link during a base firmware upgrade. */
AETHER_X6200CTRL_NO_EXPORT void x6200_i2c_set_suspended(bool on);
