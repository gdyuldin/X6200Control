/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg a.k.a. R1CBU
 *  Copyright (c) 2022 Rui Oliveira a.k.a. CT7ALW
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "aether_radio/x6200_control/low/control.h"

typedef enum {
    X6200_VFO_A = 0,
    X6200_VFO_B
} x6200_vfo_t;

/* VFO Settings */

AETHER_X6200CTRL_API void x6200_control_vfo_set(x6200_vfo_t vfo);

AETHER_X6200CTRL_API void x6200_control_vfo_mode_set(x6200_vfo_t vfo, x6200_mode_t mode);
AETHER_X6200CTRL_API void x6200_control_vfo_agc_set(x6200_vfo_t vfo, x6200_agc_t agc);
AETHER_X6200CTRL_API void x6200_control_vfo_freq_set(x6200_vfo_t vfo, uint32_t freq);
AETHER_X6200CTRL_API void x6200_control_vfo_att_set(x6200_vfo_t vfo, x6200_att_t att);
AETHER_X6200CTRL_API void x6200_control_vfo_pre_set(x6200_vfo_t vfo, x6200_pre_t pre);

/* Radio */

AETHER_X6200CTRL_API void x6200_control_rfg_set(uint8_t rfg);       /* RF gain 0 - 100 */
AETHER_X6200CTRL_API void x6200_control_txpwr_set(float pwr);       /* TX power 0 - 10.0 */
AETHER_X6200CTRL_API void x6200_control_sql_set(uint8_t sql);       /* Voice SQL 0 - 100 */
AETHER_X6200CTRL_API void x6200_control_sql_fm_set(uint8_t sql);
AETHER_X6200CTRL_API void x6200_control_sql_enable_set(bool on);
AETHER_X6200CTRL_API void x6200_control_monitor_level_set(uint8_t level);
AETHER_X6200CTRL_API void x6200_control_fft_dec_set(uint8_t dec);
AETHER_X6200CTRL_API void x6200_control_fft_zoom_cw_set(uint8_t zoom);

/* Sound settings */

AETHER_X6200CTRL_API void x6200_control_rxvol_set(uint8_t vol);     /* Speaker volume */
AETHER_X6200CTRL_API void x6200_control_record_set(bool on);        /* Toggle audio stream mic/speaker or RX/TX audio */
AETHER_X6200CTRL_API void x6200_control_spmode_set(bool phone);     /* Toggle Speaker/Phone audio out */

/* Filters */
AETHER_X6200CTRL_API void x6200_control_rx_filter_set(int16_t low, int16_t high);
AETHER_X6200CTRL_API void x6200_control_rx_filter_set_low(int16_t low);
AETHER_X6200CTRL_API void x6200_control_rx_filter_set_high(int16_t high);

/* Operation */

AETHER_X6200CTRL_API void x6200_control_ptt_set(bool on);           /* Toggle PTT signal */
AETHER_X6200CTRL_API void x6200_control_atu_tune(bool on);          /* Toggle ATU tuning process */
AETHER_X6200CTRL_API void x6200_control_poweroff();                 /* Poweroff the device */
AETHER_X6200CTRL_API void x6200_control_split_set(bool on);         /* Toggle split */
AETHER_X6200CTRL_API void x6200_control_atu_set(bool on);           /* Toggle using ATU */
AETHER_X6200CTRL_API void x6200_control_modem_set(bool on);         /* Toggle modem TX (listening Linux) */
AETHER_X6200CTRL_API void x6200_control_swrscan_set(bool on);       /* Toggle SWR scan process */
AETHER_X6200CTRL_API void x6200_control_calibration_set(bool on);   /* Toggle calibration process after update STM32 firmware */
AETHER_X6200CTRL_API void x6200_control_charger_set(bool on);       /* Toggle charger */
AETHER_X6200CTRL_API void x6200_control_bias_drive_set(uint16_t x);
AETHER_X6200CTRL_API void x6200_control_bias_final_set(uint16_t x);

/* Keyer settings */

AETHER_X6200CTRL_API void x6200_control_key_speed_set(uint8_t wpm);
AETHER_X6200CTRL_API void x6200_control_key_mode_set(x6200_key_mode_t mode);
AETHER_X6200CTRL_API void x6200_control_iambic_mode_set(x6200_iambic_mode_t mode);
AETHER_X6200CTRL_API void x6200_control_key_tone_set(uint16_t tone);
AETHER_X6200CTRL_API void x6200_control_key_vol_set(uint16_t vol);
AETHER_X6200CTRL_API void x6200_control_key_train_set(bool train);
AETHER_X6200CTRL_API void x6200_control_qsk_time_set(uint16_t time);
AETHER_X6200CTRL_API void x6200_control_key_ratio_set(float ratio);

/* CW decoder */

AETHER_X6200CTRL_API void x6200_control_cw_decoder_set(bool on);
AETHER_X6200CTRL_API void x6200_control_cw_decoder_threshold_set(float db); /* 0 - 25 dB */

/* Copy the current decoded text window (NUL-terminated, truncated to `size`).
 * Returns false if the I2C read fails. The text is a rolling string: the
 * application locates the previously seen tail to extract new characters. */
AETHER_X6200CTRL_API bool x6200_control_get_cw_text(char *out, size_t size);

/* Current measured speed in WPM (IEEE-754 float32), or 0 on read failure. */
AETHER_X6200CTRL_API float x6200_control_get_cw_speed();

/* Line's settings */

AETHER_X6200CTRL_API void x6200_control_linein_set(uint8_t gain);
AETHER_X6200CTRL_API void x6200_control_lineout_set(uint8_t gain);
AETHER_X6200CTRL_API void x6200_control_iqout_set(bool on);

/* Mic settings */

AETHER_X6200CTRL_API void x6200_control_imic_set(uint8_t gain);         /* Built-in MIC gain */
AETHER_X6200CTRL_API void x6200_control_hmic_set(uint8_t gain);         /* Handle MIC gain */
AETHER_X6200CTRL_API void x6200_control_mic_set(x6200_mic_sel_t mic);   /* MIC selector */

/* DSP */

AETHER_X6200CTRL_API void x6200_control_dnf_set(x6200_dnf_mode_t mode);               /* Notch filter */
AETHER_X6200CTRL_API void x6200_control_dnf_center_set(uint16_t freq);
AETHER_X6200CTRL_API void x6200_control_dnf_width_set(uint16_t hz);

AETHER_X6200CTRL_API void x6200_control_nb_set(bool on);                /* Noise blanker */
AETHER_X6200CTRL_API void x6200_control_nb_level_set(uint8_t level);
AETHER_X6200CTRL_API void x6200_control_nb_width_set(uint8_t hz);

AETHER_X6200CTRL_API void x6200_control_nr_set(bool on);                /* Noise reduce */
AETHER_X6200CTRL_API void x6200_control_nr_level_set(uint8_t level);

/* AGC */

AETHER_X6200CTRL_API void x6200_control_agc_hang_set(bool on);
AETHER_X6200CTRL_API void x6200_control_agc_knee_set(int8_t db);
AETHER_X6200CTRL_API void x6200_control_agc_slope_set(uint8_t db);
AETHER_X6200CTRL_API void x6200_control_agc_time_set(uint16_t ms);

/* VOX */

AETHER_X6200CTRL_API void x6200_control_vox_set(bool on);
AETHER_X6200CTRL_API void x6200_control_vox_ag_set(uint8_t level);      /* 0 - 100% */
AETHER_X6200CTRL_API void x6200_control_vox_delay_set(uint16_t ms);     /* 100 - 2000 ms */
AETHER_X6200CTRL_API void x6200_control_vox_gain_set(uint8_t level);    /* 0 - 100% */


/* RIT/XIT */
AETHER_X6200CTRL_API void x6200_control_rit_set(int16_t val);
AETHER_X6200CTRL_API void x6200_control_xit_set(int16_t val);


/* COMP */

AETHER_X6200CTRL_API void x6200_control_comp_set(bool on);
AETHER_X6200CTRL_API void x6200_control_comp_level_set(x6200_comp_level_t level);


/* RX EQ */
AETHER_X6200CTRL_API void x6200_control_rx_eq_set(bool on);
AETHER_X6200CTRL_API void x6200_control_rx_eq_p1_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_p2_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_p3_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_p4_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_p5_set(int8_t level);

/* RX EQ WFM */
AETHER_X6200CTRL_API void x6200_control_rx_eq_wfm_set(bool on);
AETHER_X6200CTRL_API void x6200_control_rx_eq_wfm_p1_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_wfm_p2_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_wfm_p3_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_wfm_p4_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_rx_eq_wfm_p5_set(int8_t level);

/* MIC EQ */
AETHER_X6200CTRL_API void x6200_control_mic_eq_set(bool on);
AETHER_X6200CTRL_API void x6200_control_mic_eq_p1_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_mic_eq_p2_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_mic_eq_p3_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_mic_eq_p4_set(int8_t level);
AETHER_X6200CTRL_API void x6200_control_mic_eq_p5_set(int8_t level);

/* Extended audio stream; entering is one-way per boot. */

AETHER_X6200CTRL_API bool x6200_control_ext_probe(x6200_ext_caps_t *caps);
AETHER_X6200CTRL_API bool x6200_control_ext_enter(const x6200_ext_caps_t *caps);
AETHER_X6200CTRL_API bool x6200_control_ext_set_routes(uint32_t routes);
AETHER_X6200CTRL_API bool x6200_control_ext_set_telemetry_profile(uint32_t profile);
AETHER_X6200CTRL_API bool x6200_control_ext_set_demod_tap(x6200_demod_tap_t tap);

/* Extended firmware controls. The single-field setters merge into the last
 * word sent, so siblings keep their previous value (0 before the first
 * full-word call); use the full setters to establish a known initial state. */

AETHER_X6200CTRL_API bool x6200_control_ext_set_tx_filter(int16_t low, int16_t high);
AETHER_X6200CTRL_API bool x6200_control_ext_set_tx_filter_low(int16_t low);
AETHER_X6200CTRL_API bool x6200_control_ext_set_tx_filter_high(int16_t high);
AETHER_X6200CTRL_API bool x6200_control_ext_set_cessb(bool on, float level_db);
AETHER_X6200CTRL_API bool x6200_control_ext_set_cessb_enable(bool on);
AETHER_X6200CTRL_API bool x6200_control_ext_set_cessb_level(float level_db);
AETHER_X6200CTRL_API bool x6200_control_ext_set_cw_peak(bool on, float q);
AETHER_X6200CTRL_API bool x6200_control_ext_set_cw_peak_enable(bool on);
AETHER_X6200CTRL_API bool x6200_control_ext_set_cw_peak_q(float q);
AETHER_X6200CTRL_API bool x6200_control_ext_set_agc_threshold(uint8_t db);

/* Firmware (base/MCU) upgrade over the UART. */

typedef enum
{
    X6200_FW_UPGRADE_TRIGGER = 0,   /* 'c' -> 'y', wait for 11 'y' */
    X6200_FW_UPGRADE_CONNECT,       /* 'c' -> 'y' */
    X6200_FW_UPGRADE_ERASE,         /* 'r' -> 'g' */
    X6200_FW_UPGRADE_XMODEM_START,  /* 'p' -> 'g', then wait for 'C' */
    X6200_FW_UPGRADE_SENDING,       /* sending XMODEM blocks, progress 0..100 */
    X6200_FW_UPGRADE_REBOOT,        /* EOT -> ACK */
    X6200_FW_UPGRADE_DONE,

    X6200_FW_UPGRADE_ERR_FILE = 100,
    X6200_FW_UPGRADE_ERR_UART,
    X6200_FW_UPGRADE_ERR_TRIGGER,
    X6200_FW_UPGRADE_ERR_CONNECT,
    X6200_FW_UPGRADE_ERR_ERASE,
    X6200_FW_UPGRADE_ERR_XMODEM_START,
    X6200_FW_UPGRADE_ERR_SENDING,
    X6200_FW_UPGRADE_ERR_REBOOT,
} x6200_fw_upgrade_code_t;

typedef struct
{
    x6200_fw_upgrade_code_t code;
    int progress;                   /* 0..100, meaningful for X6200_FW_UPGRADE_SENDING */
} x6200_fw_upgrade_msg_t;

typedef void (*x6200_fw_upgrade_cb)(x6200_fw_upgrade_msg_t msg);

/*
 * Start a firmware upgrade in a background thread and return immediately.
 * `notify_cb` is invoked from that thread with stage/progress updates and with
 * the final DONE / ERR_* code. Returns false if an upgrade is already running
 * or the arguments are invalid. The UART is taken over exclusively for the
 * duration; the flow parser stops consuming bytes meanwhile.
 */
AETHER_X6200CTRL_API bool x6200_base_firmware_upgrade(const char *path,
                                                      x6200_fw_upgrade_cb notify_cb);
AETHER_X6200CTRL_API bool x6200_fw_upgrade_is_running(void);
AETHER_X6200CTRL_API void x6200_fw_upgrade_wait(void);
