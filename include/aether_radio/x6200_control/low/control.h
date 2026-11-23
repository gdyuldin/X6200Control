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

#include <stdbool.h>
#include <stdint.h>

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
 *   0x0000..0x007F  base/FPGA info (ver1@+1, ver2@+0x21, fw_ver@+0x41, fw_date@+0x61)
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

/* Functions */

AETHER_X6200CTRL_API bool x6200_control_init();
AETHER_X6200CTRL_API bool x6200_control_cmd(x6200_cmd_enum_t cmd, uint32_t arg);
AETHER_X6200CTRL_API bool x6200_control_host_cmd(uint16_t data);
AETHER_X6200CTRL_API void x6200_control_idle();
AETHER_X6200CTRL_API bool x6200_control_set_band(uint32_t freq);
AETHER_X6200CTRL_API uint32_t x6200_control_get(x6200_cmd_enum_t cmd);
AETHER_X6200CTRL_API char* x6200_control_get_fw_version();
