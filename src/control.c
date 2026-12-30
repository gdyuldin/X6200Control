/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg aka R1CBU
 *  Copyright (c) 2022 Rui Oliveira aka CT7ALW
 */

#include <unistd.h>
#include <signal.h>
#include "aether_radio/x6200_control/control.h"
#include "aether_radio/x6200_control/low/flow.h"

static x6200_vfo_t fg_vfo;
static x6200_mode_t vfo_modes[2] = {x6200_mode_lsb, x6200_mode_lsb};

/* User units to protocol steps clamped to [0, max]. The ordered float compare
 * rejects NaN/infinity before the cast. */
static uint8_t steps_from_float(float value, float steps_per_unit, uint8_t max)
{
    if (!(value > 0.0f))
        return 0;
    if (value >= (float)max / steps_per_unit)
        return max;

    return (uint8_t)(value * steps_per_unit + 0.5f);
}

/* VFO Settings */

void x6200_control_vfo_mode_set(x6200_vfo_t vfo, x6200_mode_t mode)
{
    vfo_modes[vfo] = mode;
    x6200_control_cmd(vfo == X6200_VFO_A ? x6200_vfoa_mode : x6200_vfob_mode, mode);
}

void x6200_control_vfo_freq_set(x6200_vfo_t vfo, uint32_t freq)
{
    if (vfo == X6200_VFO_A)
    {
        x6200_control_cmd(x6200_vfoa_freq, freq);
    }
    else
    {
        x6200_control_cmd(x6200_vfob_freq, freq);
    }
}

void x6200_control_vfo_agc_set(x6200_vfo_t vfo, x6200_agc_t agc)
{
    x6200_control_cmd(vfo == X6200_VFO_A ? x6200_vfoa_agc : x6200_vfob_agc, agc);
}

void x6200_control_vfo_att_set(x6200_vfo_t vfo, x6200_att_t att)
{
    x6200_control_cmd(vfo == X6200_VFO_A ? x6200_vfoa_att : x6200_vfob_att, att);
}

void x6200_control_vfo_pre_set(x6200_vfo_t vfo, x6200_pre_t pre)
{
    x6200_control_cmd(vfo == X6200_VFO_A ? x6200_vfoa_pre : x6200_vfob_pre, pre);
}

/* Sound settings */

void x6200_control_rxvol_set(uint8_t vol)
{
    x6200_control_cmd(x6200_rxvol, vol);
}

void x6200_control_record_set(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_voice_rec;
    } else {
        next = prev & (~x6200_voice_rec);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_spmode_set(bool phone)
{
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.spmode = phone;

    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
}

/* Filters */

void x6200_control_rx_filter_set(int16_t low, int16_t high)
{
    x6200_rxfilter_t val = { .v = { .high = high, .low = low } };
    x6200_control_cmd(x6200_rxfilter, val.i);
}

void x6200_control_rx_filter_set_low(int16_t low)
{
    x6200_rxfilter_t val = { .i = x6200_control_get(x6200_rxfilter) };
    val.v.low = low;
    x6200_control_cmd(x6200_rxfilter, val.i);
}

void x6200_control_rx_filter_set_high(int16_t high)
{
    x6200_rxfilter_t val = { .i = x6200_control_get(x6200_rxfilter) };
    val.v.high = high;
    x6200_control_cmd(x6200_rxfilter, val.i);
}

/* Operation */

void x6200_control_ptt_set(bool on) {
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_iptt;
    } else {
        next = prev & (~x6200_iptt);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_atu_tune(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_atu_tune;
    } else {
        next = prev & (~x6200_atu_tune);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);

    if (on) {
        // Ask the MCU to run the ATU tuning cycle.
        x6200_control_host_cmd(X6200_HOST_CMD_START_TUNE);  // 0x8004
    } else {
        // After a tuning cycle the reference application re-reads the
        // calibration and resets AGC:
        // x6200_control_host_cmd(X6200_HOST_CMD_UPDATE_CALIB);  // 0x8003
        // x6200_control_host_cmd(X6200_HOST_CMD_RESET_AGC);     // 0x8002
    }
}

void x6200_control_poweroff()
{
    x6200_control_host_cmd(X6200_HOST_CMD_POWER_OFF);
    sleep(1);

    /* Send poweroff to init process */
    kill(1, SIGUSR2);
}

void x6200_control_split_set(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_sple;
    } else {
        next = prev & (~x6200_sple);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_atu_set(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_atue;
    } else {
        next = prev & (~x6200_atue);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_modem_set(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_modem_trx;
    } else {
        next = prev & (~x6200_modem_trx);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_swrscan_set(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_swrscan_trx;
    } else {
        next = prev & (~x6200_swrscan_trx);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_calibration_set(bool on)
{
    uint32_t prev = x6200_control_get(x6200_sple_atue_trx);
    uint32_t next;

    if (on) {
        next = prev | x6200_calibration;
    } else {
        next = prev & (~x6200_calibration);
    }

    x6200_control_cmd(x6200_sple_atue_trx, next);
}

void x6200_control_rfg_set(uint8_t rfg) {
    x6200_rfg_txpwr_t val = { .i = x6200_control_get(x6200_rfg_txpwr) };
    val.v.rfg = rfg;

    x6200_control_cmd(x6200_rfg_txpwr, val.i);
}

void x6200_control_txpwr_set(float pwr) {
    x6200_rfg_txpwr_t val = { .i = x6200_control_get(x6200_rfg_txpwr) };
    val.v.txpwr = pwr * 10.0f;

    x6200_control_cmd(x6200_rfg_txpwr, val.i);
}

void x6200_control_charger_set(bool on) {
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.charger = on;

    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
}

void x6200_control_bias_drive_set(uint16_t x) {
    x6200_biasdrive_biasfinal_t val = { .i = x6200_control_get(x6200_biasdrive_biasfinal) };
    val.v.drive = x;

    x6200_control_cmd(x6200_biasdrive_biasfinal, val.i);
}

void x6200_control_bias_final_set(uint16_t x) {
    x6200_biasdrive_biasfinal_t val = { .i = x6200_control_get(x6200_biasdrive_biasfinal) };
    val.v.final = x;

    x6200_control_cmd(x6200_biasdrive_biasfinal, val.i);
}

void x6200_control_sql_set(uint8_t sql) {
    // 0 -> 1
    // 0054 02000b01
    // 0034 00000000
    // 0054 02010b01

    // 1 > 0
    // 0054 02010b00
    // 0034 00000000
    // 0054 02000b00
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.sql = sql;
    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
    x6200_control_sql_enable_set(sql > 0);
}

void x6200_control_sql_fm_set(uint8_t sql) {
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.sql_fm = sql;

    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
    x6200_control_sql_enable_set(sql > 0);
}

void x6200_control_sql_enable_set(bool on) {
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.sql_en = on;

    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
}

void x6200_control_monitor_level_set(uint8_t level) {
    x6200_monilevel_fftdec_fftzoomcw_t val = {
        .i = x6200_control_get(x6200_monilevel_fftdec_fftzoomcw)
    };
    val.v.monilevel = level;

    x6200_control_cmd(x6200_monilevel_fftdec_fftzoomcw, val.i);
}

void x6200_control_fft_dec_set(uint8_t dec) {
    x6200_monilevel_fftdec_fftzoomcw_t val = {
        .i = x6200_control_get(x6200_monilevel_fftdec_fftzoomcw)
    };
    val.v.fft_dec = dec;

    x6200_control_cmd(x6200_monilevel_fftdec_fftzoomcw, val.i);
}

void x6200_control_fft_zoom_cw_set(uint8_t zoom) {
    x6200_monilevel_fftdec_fftzoomcw_t val = {
        .i = x6200_control_get(x6200_monilevel_fftdec_fftzoomcw)
    };
    val.v.fft_zoom_cw = zoom;

    x6200_control_cmd(x6200_monilevel_fftdec_fftzoomcw, val.i);
}


/* Keyer settings */

void x6200_control_key_speed_set(uint8_t wpm) {
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t val = {
        .i = x6200_control_get(x6200_ks_km_kimb_cwtone_cwvol_cwtrain)
    };
    val.v.speed = wpm;

    x6200_control_cmd(x6200_ks_km_kimb_cwtone_cwvol_cwtrain, val.i);
}

void x6200_control_key_mode_set(x6200_key_mode_t mode) {
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t val = {
        .i = x6200_control_get(x6200_ks_km_kimb_cwtone_cwvol_cwtrain)
    };
    val.v.key_mode = mode;

    x6200_control_cmd(x6200_ks_km_kimb_cwtone_cwvol_cwtrain, val.i);
}

void x6200_control_iambic_mode_set(x6200_iambic_mode_t mode) {
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t val = {
        .i = x6200_control_get(x6200_ks_km_kimb_cwtone_cwvol_cwtrain)
    };
    val.v.iambic = mode;

    x6200_control_cmd(x6200_ks_km_kimb_cwtone_cwvol_cwtrain, val.i);
}

void x6200_control_key_tone_set(uint16_t tone) {
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t val = {
        .i = x6200_control_get(x6200_ks_km_kimb_cwtone_cwvol_cwtrain)
    };
    val.v.cw_tone = tone;

    x6200_control_cmd(x6200_ks_km_kimb_cwtone_cwvol_cwtrain, val.i);
}

void x6200_control_key_vol_set(uint16_t vol) {
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t val = {
        .i = x6200_control_get(x6200_ks_km_kimb_cwtone_cwvol_cwtrain)
    };
    val.v.cw_vol = vol;

    x6200_control_cmd(x6200_ks_km_kimb_cwtone_cwvol_cwtrain, val.i);
}

void x6200_control_key_train_set(bool train) {
    x6200_ks_km_kimb_cwtone_cwvol_cwtrain_t val = {
        .i = x6200_control_get(x6200_ks_km_kimb_cwtone_cwvol_cwtrain)
    };
    val.v.cw_train = train;

    x6200_control_cmd(x6200_ks_km_kimb_cwtone_cwvol_cwtrain, val.i);
}

void x6200_control_qsk_time_set(uint16_t time) {
    x6200_qsktime_kr_t val = { .i = x6200_control_get(x6200_qsktime_kr) };
    val.v.qsk_time = time;

    x6200_control_cmd(x6200_qsktime_kr, val.i);
}

void x6200_control_key_ratio_set(float ratio) {
    x6200_qsktime_kr_t val = { .i = x6200_control_get(x6200_qsktime_kr) };
    val.v.key_ratio = ratio * 10.0f;

    x6200_control_cmd(x6200_qsktime_kr, val.i);
}

/* CW decoder */

void x6200_control_cw_decoder_set(bool on) {
    x6200_cw_decoder_t val = { .i = x6200_control_get(x6200_reg_32) };
    val.v.enable = on;

    x6200_control_cmd(x6200_reg_32, val.i);
}

void x6200_control_cw_decoder_threshold_set(float db) {
    x6200_cw_decoder_t val = { .i = x6200_control_get(x6200_reg_32) };
    val.v.threshold = steps_from_float(db, 2.0f, X6200_CW_DECODER_THRESHOLD_MAX);

    x6200_control_cmd(x6200_reg_32, val.i);
}

void x6200_control_linein_set(uint8_t gain) {
    x6200_ling_loutg_imicg_hmicg_t val = { .i = x6200_control_get(x6200_ling_loutg_imicg_hmicg) };
    val.v.ling = gain;

    x6200_control_cmd(x6200_ling_loutg_imicg_hmicg, val.i);
}

void x6200_control_lineout_set(uint8_t gain) {
    x6200_ling_loutg_imicg_hmicg_t val = { .i = x6200_control_get(x6200_ling_loutg_imicg_hmicg) };
    val.v.loutg = gain;

    x6200_control_cmd(x6200_ling_loutg_imicg_hmicg, val.i);
}

void x6200_control_iqout_set(bool on) {
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.aux_iq_gen = on;

    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
}

void x6200_control_imic_set(uint8_t gain) {
    x6200_ling_loutg_imicg_hmicg_t val = { .i = x6200_control_get(x6200_ling_loutg_imicg_hmicg) };
    val.v.imicg = gain;

    x6200_control_cmd(x6200_ling_loutg_imicg_hmicg, val.i);
}

void x6200_control_hmic_set(uint8_t gain) {
    x6200_ling_loutg_imicg_hmicg_t val = { .i = x6200_control_get(x6200_ling_loutg_imicg_hmicg) };
    val.v.hmicg = gain;

    x6200_control_cmd(x6200_ling_loutg_imicg_hmicg, val.i);
}

void x6200_control_mic_set(x6200_mic_sel_t mic) {
    x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr_t val = {
        .i = x6200_control_get(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr)
    };
    val.v.mic = mic;

    x6200_control_cmd(x6200_micsel_pttmode_chge_spmode_auxiqgen_sqlthr, val.i);
}

void x6200_control_vfo_set(x6200_vfo_t vfo) {
    fg_vfo = vfo;

    x6200_vi_vm_t val = { .i = x6200_control_get(x6200_vi_vm) };
    val.v.vfo = vfo;

    x6200_control_cmd(x6200_vi_vm, val.i);
}

void x6200_control_vm_set(bool on) {
    x6200_vi_vm_t val = { .i = x6200_control_get(x6200_vi_vm) };
    val.v.vm = on;

    x6200_control_cmd(x6200_vi_vm, val.i);
}

/* DSP */

void x6200_control_dnf_set(x6200_dnf_mode_t mode) {
    x6200_dnfcnt_dnfwidth_dnfmode_t val = { .i = x6200_control_get(x6200_dnfcnt_dnfwidth_dnfmode) };
    val.v.mode = mode;

    x6200_control_cmd(x6200_dnfcnt_dnfwidth_dnfmode, val.i);
}

void x6200_control_dnf_center_set(uint16_t freq) {
    x6200_dnfcnt_dnfwidth_dnfmode_t val = { .i = x6200_control_get(x6200_dnfcnt_dnfwidth_dnfmode) };
    val.v.centre = freq;

    x6200_control_cmd(x6200_dnfcnt_dnfwidth_dnfmode, val.i);
}

void x6200_control_dnf_width_set(uint16_t hz) {
    x6200_dnfcnt_dnfwidth_dnfmode_t val = { .i = x6200_control_get(x6200_dnfcnt_dnfwidth_dnfmode) };
    val.v.width = hz;

    x6200_control_cmd(x6200_dnfcnt_dnfwidth_dnfmode, val.i);
}

void x6200_control_nb_set(bool on) {
    x6200_nrthr_nbw_nbthr_nre_nbe_t val = { .i = x6200_control_get(x6200_nrthr_nbw_nbthr_nre_nbe) };
    val.v.nbe = on;

    x6200_control_cmd(x6200_nrthr_nbw_nbthr_nre_nbe, val.i);
}

void x6200_control_nb_level_set(uint8_t level) {
    x6200_nrthr_nbw_nbthr_nre_nbe_t val = { .i = x6200_control_get(x6200_nrthr_nbw_nbthr_nre_nbe) };
    val.v.nb_level = level;

    x6200_control_cmd(x6200_nrthr_nbw_nbthr_nre_nbe, val.i);
}

void x6200_control_nb_width_set(uint8_t hz) {
    x6200_nrthr_nbw_nbthr_nre_nbe_t val = { .i = x6200_control_get(x6200_nrthr_nbw_nbthr_nre_nbe) };
    val.v.nb_width = hz;

    x6200_control_cmd(x6200_nrthr_nbw_nbthr_nre_nbe, val.i);
}

void x6200_control_nr_set(bool on) {
    x6200_nrthr_nbw_nbthr_nre_nbe_t val = { .i = x6200_control_get(x6200_nrthr_nbw_nbthr_nre_nbe) };
    val.v.nre = on;

    x6200_control_cmd(x6200_nrthr_nbw_nbthr_nre_nbe, val.i);
}

void x6200_control_nr_level_set(uint8_t level) {
    x6200_nrthr_nbw_nbthr_nre_nbe_t val = { .i = x6200_control_get(x6200_nrthr_nbw_nbthr_nre_nbe) };
    val.v.nr_level = level;

    x6200_control_cmd(x6200_nrthr_nbw_nbthr_nre_nbe, val.i);
}

/* AGC */

void x6200_control_agc_hang_set(bool on) {
    x6200_agcknee_agcslope_agchang_t val = { .i = x6200_control_get(x6200_agcknee_agcslope_agchang) };
    val.v.hang = on;

    x6200_control_cmd(x6200_agcknee_agcslope_agchang, val.i);
}

void x6200_control_agc_knee_set(int8_t db) {
    x6200_agcknee_agcslope_agchang_t val = { .i = x6200_control_get(x6200_agcknee_agcslope_agchang) };
    val.v.knee = db;

    x6200_control_cmd(x6200_agcknee_agcslope_agchang, val.i);
}

void x6200_control_agc_slope_set(uint8_t db) {
    x6200_agcknee_agcslope_agchang_t val = { .i = x6200_control_get(x6200_agcknee_agcslope_agchang) };
    val.v.slope = db;

    x6200_control_cmd(x6200_agcknee_agcslope_agchang, val.i);
}

void x6200_control_agc_time_set(uint16_t ms) {
    x6200_control_cmd(x6200_agctime, ms);
}

/* VOX */

void x6200_control_vox_set(bool on) {
    x6200_vox_t val = { .i = x6200_control_get(x6200_voxg_voxag_voxdly_voxe) };
    val.v.on = on;

    x6200_control_cmd(x6200_voxg_voxag_voxdly_voxe, val.i);
}

void x6200_control_vox_ag_set(uint8_t level) {
    x6200_vox_t val = { .i = x6200_control_get(x6200_voxg_voxag_voxdly_voxe) };
    val.v.ag = level;

    x6200_control_cmd(x6200_voxg_voxag_voxdly_voxe, val.i);
}

void x6200_control_vox_delay_set(uint16_t ms) {
    x6200_vox_t val = { .i = x6200_control_get(x6200_voxg_voxag_voxdly_voxe) };
    val.v.delay = ms;

    x6200_control_cmd(x6200_voxg_voxag_voxdly_voxe, val.i);
}

void x6200_control_vox_gain_set(uint8_t level) {
    x6200_vox_t val = { .i = x6200_control_get(x6200_voxg_voxag_voxdly_voxe) };
    val.v.gain = level;

    x6200_control_cmd(x6200_voxg_voxag_voxdly_voxe, val.i);
}

/* COMP */

void x6200_control_comp_set(bool on)
{
    x6200_cmplevel_cmpe_t val = { .i = x6200_control_get(x6200_cmplevel_cmpe) };
    val.v.on = on;
    x6200_control_cmd(x6200_cmplevel_cmpe, val.i);
}

void x6200_control_comp_level_set(x6200_comp_level_t level)
{
    x6200_cmplevel_cmpe_t val = { .i = x6200_control_get(x6200_cmplevel_cmpe) };
    val.v.level = level;
    x6200_control_cmd(x6200_cmplevel_cmpe, val.i);
}

/* RX EQ */
void x6200_control_rx_eq_set(bool on) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeq) };
    val.v.on = on;

    x6200_control_cmd(x6200_rxeq, val.i);
}

void x6200_control_rx_eq_p1_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeq) };
    val.v.p1 = level;

    x6200_control_cmd(x6200_rxeq, val.i);
}

void x6200_control_rx_eq_p2_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeq) };
    val.v.p2 = level;

    x6200_control_cmd(x6200_rxeq, val.i);
}

void x6200_control_rx_eq_p3_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeq) };
    val.v.p3 = level;

    x6200_control_cmd(x6200_rxeq, val.i);
}

void x6200_control_rx_eq_p4_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeq) };
    val.v.p4 = level;

    x6200_control_cmd(x6200_rxeq, val.i);
}

void x6200_control_rx_eq_p5_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeq) };
    val.v.p5 = level;

    x6200_control_cmd(x6200_rxeq, val.i);
}

/* RX EQ WFM */
void x6200_control_rx_eq_wfm_set(bool on) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeqwfm) };
    val.v.on = on;

    x6200_control_cmd(x6200_rxeqwfm, val.i);
}

void x6200_control_rx_eq_wfm_p1_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeqwfm) };
    val.v.p1 = level;

    x6200_control_cmd(x6200_rxeqwfm, val.i);
}

void x6200_control_rx_eq_wfm_p2_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeqwfm) };
    val.v.p2 = level;

    x6200_control_cmd(x6200_rxeqwfm, val.i);
}

void x6200_control_rx_eq_wfm_p3_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeqwfm) };
    val.v.p3 = level;

    x6200_control_cmd(x6200_rxeqwfm, val.i);
}

void x6200_control_rx_eq_wfm_p4_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeqwfm) };
    val.v.p4 = level;

    x6200_control_cmd(x6200_rxeqwfm, val.i);
}

void x6200_control_rx_eq_wfm_p5_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_rxeqwfm) };
    val.v.p5 = level;

    x6200_control_cmd(x6200_rxeqwfm, val.i);
}

/* MIC EQ */
void x6200_control_mic_eq_set(bool on) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_miceq) };
    val.v.on = on;

    x6200_control_cmd(x6200_miceq, val.i);
}

void x6200_control_mic_eq_p1_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_miceq) };
    val.v.p1 = level;

    x6200_control_cmd(x6200_miceq, val.i);
}

void x6200_control_mic_eq_p2_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_miceq) };
    val.v.p2 = level;

    x6200_control_cmd(x6200_miceq, val.i);
}

void x6200_control_mic_eq_p3_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_miceq) };
    val.v.p3 = level;

    x6200_control_cmd(x6200_miceq, val.i);
}

void x6200_control_mic_eq_p4_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_miceq) };
    val.v.p4 = level;

    x6200_control_cmd(x6200_miceq, val.i);
}

void x6200_control_mic_eq_p5_set(int8_t level) {
    x6200_eq_t val = { .i = x6200_control_get(x6200_miceq) };
    val.v.p5 = level;

    x6200_control_cmd(x6200_miceq, val.i);
}

/* RIT, XIT */

void x6200_control_rit_set(int16_t val) {
    x6200_control_cmd(x6200_rit, val);
}

void x6200_control_xit_set(int16_t val) {
    x6200_control_cmd(x6200_xit, val);
}

bool x6200_control_ext_probe(x6200_ext_caps_t *caps)
{
    return x6200_control_ext_read_layout(caps) && x6200_ext_caps_valid(caps);
}

bool x6200_control_ext_enter(const x6200_ext_caps_t *caps)
{
    if (!x6200_ext_caps_valid(caps))
        return false;
    if (!x6200_control_ext_write_word(X6200_EXT_CMD_SET_STREAM, 1))
        return false;

    return x6200_flow_enter_ext(caps, 0);
}

bool x6200_control_ext_set_routes(uint32_t routes)
{
    if (routes == X6200_EXT_WORD_NOT_SENT)
        return false;
    if (!x6200_control_ext_write_word(X6200_EXT_CMD_SET_AUDIO, routes))
        return false;

    x6200_flow_set_routes(routes);
    return true;
}

bool x6200_control_ext_set_telemetry_profile(uint32_t profile)
{
    if (profile == X6200_EXT_WORD_NOT_SENT || !x6200_flow_is_ext())
        return false;

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_TELEMETRY,
                                        (profile & 0xFFu) == 1u ? 1u : 0u);
}

bool x6200_control_ext_set_demod_tap(x6200_demod_tap_t tap)
{
    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_DEMOD_TAP,
                                        tap == X6200_DEMOD_TAP_AUDIO ? 1u : 0u);
}

static uint8_t ext_tenths_from_float(float value, uint8_t max)
{
    return steps_from_float(value, 10.0f, max);
}

bool x6200_control_ext_set_tx_filter(int16_t low, int16_t high)
{
    x6200_tx_filter_t val = {.v = {.f_high = high, .f_low = low}};

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_TX_FILTER, val.i);
}

bool x6200_control_ext_set_tx_filter_low(int16_t low)
{
    x6200_tx_filter_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_TX_FILTER)};
    val.v.f_low = low;

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_TX_FILTER, val.i);
}

bool x6200_control_ext_set_tx_filter_high(int16_t high)
{
    x6200_tx_filter_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_TX_FILTER)};
    val.v.f_high = high;

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_TX_FILTER, val.i);
}

bool x6200_control_ext_set_cessb(bool on, float level_db)
{
    x6200_cessb_t val = {
        .v = {.on = on, .level = ext_tenths_from_float(level_db, X6200_CESSB_LEVEL_MAX_TENTHS)}};

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_CESSB, val.i);
}

bool x6200_control_ext_set_cessb_enable(bool on)
{
    x6200_cessb_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_CESSB)};
    val.v.on = on;

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_CESSB, val.i);
}

bool x6200_control_ext_set_cessb_level(float level_db)
{
    x6200_cessb_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_CESSB)};
    val.v.level = ext_tenths_from_float(level_db, X6200_CESSB_LEVEL_MAX_TENTHS);

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_CESSB, val.i);
}

bool x6200_control_ext_set_cw_peak(bool on, float q)
{
    x6200_cw_peak_t val = {.v = {.on = on, .q = ext_tenths_from_float(q, UINT8_MAX)}};

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_CW_PEAK, val.i);
}

bool x6200_control_ext_set_cw_peak_enable(bool on)
{
    x6200_cw_peak_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_CW_PEAK)};
    val.v.on = on;

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_CW_PEAK, val.i);
}

bool x6200_control_ext_set_cw_peak_q(float q)
{
    x6200_cw_peak_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_CW_PEAK)};
    val.v.q = ext_tenths_from_float(q, UINT8_MAX);

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_CW_PEAK, val.i);
}

bool x6200_control_ext_set_agc_threshold(uint8_t db)
{
    x6200_agc_threshold_t val = {.i = x6200_control_ext_get_word(X6200_EXT_CMD_SET_AGC)};
    val.v.delta = db > X6200_AGC_THRESHOLD_MAX ? X6200_AGC_THRESHOLD_MAX : db;

    return x6200_control_ext_write_word(X6200_EXT_CMD_SET_AGC, val.i);
}
