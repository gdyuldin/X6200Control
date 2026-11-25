/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg aka R1CBU
 *  Copyright (c) 2022 Rui Oliveira aka CT7ALW
 */

#include "aether_radio/x6200_control/low/control.h"

#include "aether_radio/x6200_control/low/flow.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define REFRASH_TIMEOUT (1 * 1000)

typedef struct __attribute__((__packed__))
{
    uint16_t addr;
    uint32_t arg;
} cmd_struct_t;

typedef struct __attribute__((__packed__))
{
    uint16_t addr;
    uint32_t arg[x6200_last + 1];
} all_cmd_struct_t;

/*
 * Low-level BASE/MCU link over I2C (/dev/i2c-0, slave 0x72).
 *
 * All transfers are issued with I2C_RDWR:
 *   - write:  [16-bit big-endian reg address][data...]
 *   - read:   [16-bit big-endian reg address] then a repeated-start read
 * The register map and host-command values are documented in
 * low/control.h (X6200_REG_* / X6200_HOST_CMD_*).
 */
static int i2c_fd = -1;
static int i2c_addr = 0x72;
static all_cmd_struct_t all_cmd;
static uint8_t cur_band = 0;
static pthread_mutex_t i2c_mutex = PTHREAD_MUTEX_INITIALIZER;
static volatile bool i2c_suspended = false;

static x6200_calibration_data_t calibration_data;

static x6200_base_info_t base_info_cache;
static bool base_info_valid = false;
static pthread_mutex_t base_info_mutex = PTHREAD_MUTEX_INITIALIZER;

static bool i2c_open()
{
    i2c_fd = open("/dev/i2c-0", O_RDWR);
    if (i2c_fd < 0) {
        perror("Can't open i2c");
        return false;
    }
    return true;
}

static void i2c_close()
{
    if (i2c_fd < 0) {
        printf("Can't close i2c, not opened\n");
        return;
    }
    if (close(i2c_fd) < 0) {
        perror("Can't close i2c");
    }
    i2c_fd = -1;
}

static bool i2c_comm(struct i2c_rdwr_ioctl_data *packets)
{
    if (i2c_suspended)
        return false;

    bool success = false;
    pthread_mutex_lock(&i2c_mutex);
    for (size_t attempt = 0; attempt < 3; attempt++) {
        if (ioctl(i2c_fd, I2C_RDWR, packets) >= 0) {
            success = true;
            break;
        }
        if (errno == ENXIO || errno == EREMOTEIO) {
            usleep(300);
            continue;
        }
        perror("Can't communicate with i2c");
        break;
    }
    pthread_mutex_unlock(&i2c_mutex);

    if (!success) {
        printf("I2C communicate exceed attempts\n");
    }
    return success;
}

/* Write `size` bytes to the MCU. The first two bytes of `regs` are the
 * big-endian register address (e.g. {0xf0,0x00} = 0xf000 calibration block). */
static bool send_regs(void *regs, size_t size)
{
    if (i2c_fd < 0) {
        printf("Can't write to i2c, not opened\n");
        return false;
    }
    struct i2c_msg messages[] = {{
        .addr = i2c_addr,
        .flags = 0,
        .buf = regs,
        .len = size,
    }};
    struct i2c_rdwr_ioctl_data packets = {
        .msgs = messages,
        .nmsgs = 1,
    };

    return i2c_comm(&packets);
}

/* Read `cnt` bytes starting at register `reg` (write address, then repeated-start read). */
static bool get_regs(uint16_t reg, void *buf, uint16_t cnt)
{
    if (i2c_fd < 0) {
        printf("Can't read from i2c, not opened");
        return false;
    }
    reg = (reg & 0xFF) << 8 | (reg >> 8);
    struct i2c_msg messages[] = {{
                                     .addr = i2c_addr,
                                     .flags = 0,
                                     .len = 2,
                                     .buf = (char *)&reg,
                                 },
                                 {
                                     .addr = i2c_addr,
                                     .flags = I2C_M_RD,
                                     .len = cnt,
                                     .buf = buf,
                                 }};

    struct i2c_rdwr_ioctl_data packets = {
        .msgs = messages,
        .nmsgs = 2,
    };

    return i2c_comm(&packets);
}

void i2c_lock()
{
    pthread_mutex_lock(&i2c_mutex);
}

void i2c_unlock()
{
    pthread_mutex_unlock(&i2c_mutex);
}

void x6200_i2c_set_suspended(bool on)
{
    i2c_suspended = on;
}

/* Read base/FPGA info from the MCU into the cache. */
static bool base_info_read(void)
{
    pthread_mutex_lock(&base_info_mutex);
    base_info_valid = false;
    bool ok = get_regs(X6200_REG_BASE_INFO, &base_info_cache, sizeof(base_info_cache));
    if (ok)
        base_info_valid = true;
    pthread_mutex_unlock(&base_info_mutex);
    return ok;
}

bool x6200_control_init()
{
    if (!i2c_open()) {
        return false;
    }
    memset(&all_cmd, 0, sizeof(all_cmd));

    // Wait for the MCU/baseband to signal "ready" (register 0x2000).
    uint8_t val;
    bool success = false;
    for (size_t attempts = 0; attempts < 5; attempts++) {
        if (!get_regs(X6200_REG_READY, &val, 1)) {
            printf("Can't connect BASE, retry after 1s\n");
            i2c_close();
            usleep(1000000);
            if (!i2c_open()) {
                return false;
            }
            continue;
        }
        if (val == 0) {
            printf("BASE is not ready, retry after 1s\n");
            usleep(1000000);
            continue;
        }
        success = true;
        break;
    }

    if (!success) {
        return false;
    }

    // BASE/FPGA info: 129 bytes, hw_ver@+0x01, fpga_ver@+0x21, fw_ver@+0x41, fw_date@+0x61.
    if (!base_info_read()) {
        printf("Can't read BASE info\n");
        return false;
    }

    printf("BASE hw version: %s\n", base_info_cache.hw_ver);
    printf("BASE fpga version: %s\n", base_info_cache.fpga_ver);
    printf("BASE fw version: %s\n", base_info_cache.fw_ver);
    printf("BASE fw date: %s\n", base_info_cache.fw_date);

    // Calibration block (507 bytes): loaded from EEPROM by the MCU at boot.
    if (!get_regs(X6200_REG_CALIB, &calibration_data, sizeof(calibration_data))) {
        printf("Can't read BASE calibration data\n");
        return false;
    }

    // Write calib data back to the MCU RAM copy (register 0xf000). This does
    // NOT persist: send X6200_HOST_CMD_SAVE_CALIB (0x8005) to store to EEPROM.
    // iicWrite(0xf000,1,(char *)&this->calibration_data_maybe,0x1fb);

    // Enable "Fullband Txe": a legitimate configuration option provided by the
    // hardware design. When 1, the MCU stops restricting transmit to the
    // calibrated per-band ranges (bands[] below); see docs/mcu-protocol.md.
    if ((calibration_data.fullband_txe == 0) || (calibration_data.fullband_txe == 1)) {
        calibration_data.fullband_txe = 1;
    } else {
        printf("Wrong calibration data for open TX: %x\n", calibration_data.fullband_txe);
    }
    char calib_data_req[sizeof(calibration_data) + 2];
    calib_data_req[0] = (X6200_REG_CALIB_WRITE >> 8) & 0xFF; // 0xf0
    calib_data_req[1] = (X6200_REG_CALIB_WRITE >> 0) & 0xFF; // 0x00
    memcpy(calib_data_req + 2, &calibration_data, sizeof(calibration_data));
    send_regs(calib_data_req, sizeof(calib_data_req));

    // Send host_cmd:
    //   0x8003 dumps/updates calibrate data (MCU only logs it),
    //   0x8002 resets the AGC.
    if (!x6200_control_host_cmd(X6200_HOST_CMD_UPDATE_CALIB)) {
        printf("Can't send host_cmd 0x8003\n");
        return false;
    }
    if (!x6200_control_host_cmd(X6200_HOST_CMD_RESET_AGC)) {
        printf("Can't send host_cmd 0x8002\n");
        return false;
    }

    all_cmd.arg[x6200_vfoa_freq] = 14100000;
    all_cmd.arg[x6200_vfoa_mode] = x6200_mode_usb;
    all_cmd.arg[x6200_vfoa_agc] = x6200_agc_auto;

    all_cmd.arg[x6200_vfob_freq] = 14200000;
    all_cmd.arg[x6200_vfob_mode] = x6200_mode_lsb;
    all_cmd.arg[x6200_vfob_agc] = x6200_agc_auto;

    all_cmd.arg[x6200_vi_vm] = (x6200_vi_vm_t){.v = {.vfo = 0}}.i;
    all_cmd.arg[x6200_rxfilter] = (x6200_rxfilter_t){.v = {.low = 150, .high = 2900}}.i;
    all_cmd.arg[x6200_rxvol] = 5;
    all_cmd.arg[x6200_rfg_txpwr] = (x6200_rfg_txpwr_t){.v = {.rfg = 100, .txpwr = 5}}.i;

    if (!send_regs(&all_cmd, sizeof(all_cmd))) {
        printf("Can't write data to BASE\n");
        return false;
    };

    return true;
}

/*
 * Send a 16-bit host command to the MCU (register 0xfffe).
 * Known commands: see X6200_HOST_CMD_* in low/control.h. The MCU handles
 * 0x8002 reset AGC, 0x8003 update/dump calibration, 0x8004 start ATU tune,
 * 0x8005 save calibration to EEPROM, 0x8009 power off, 0x800A IAP/reboot.
 */
bool x6200_control_host_cmd(uint16_t data)
{
    uint16_t command[2];
    uint16_t addr = X6200_REG_HOST_CMD;

    command[0] = (addr & 0xFF) << 8 | (addr >> 8);
    command[1] = data;

    return send_regs(&command, sizeof(command));
}

/*
 * Update one command word in the MCU command block. The word is written to
 * register `cmd * 4` (0x0000..0x00d7); the MCU diffs the block and applies the
 * change (see x6200_cmd_enum_t for the command meanings).
 */
bool x6200_control_cmd(x6200_cmd_enum_t cmd, uint32_t arg)
{
    all_cmd.arg[cmd] = arg;

    cmd_struct_t command;
    uint16_t addr = cmd * 4;

    command.addr = (addr & 0xFF) << 8 | (addr >> 8);
    command.arg = arg;

    return send_regs(&command, sizeof(command));
}

uint32_t x6200_control_get(x6200_cmd_enum_t cmd)
{
    return all_cmd.arg[cmd];
}

void x6200_control_invalidate_base_info(void)
{
    pthread_mutex_lock(&base_info_mutex);
    base_info_valid = false;
    pthread_mutex_unlock(&base_info_mutex);
}

/* Copy the cached base/FPGA info (129 bytes, register 0x0000). The cache is
 * filled by x6200_control_init() and dropped by x6200_control_invalidate_base_info()
 * after a firmware upgrade, so this returns false until the next init. */
bool x6200_control_get_base_info(x6200_base_info_t *out)
{
    if (out == NULL)
        return false;

    pthread_mutex_lock(&base_info_mutex);
    if (!base_info_valid) {
        pthread_mutex_unlock(&base_info_mutex);
        return false;
    }

    *out = base_info_cache;
    pthread_mutex_unlock(&base_info_mutex);
    return true;
}

char *x6200_control_get_fw_version()
{
    x6200_base_info_t info;
    if (!x6200_control_get_base_info(&info))
        return NULL;
    return base_info_cache.fw_ver;
}

/* Re-send the whole command block (register 0x0000, 0xd8 bytes); used to keep
 * the MCU shadow in sync / recover the I2C link. */
void x6200_control_idle()
{
    if (!send_regs(&all_cmd, sizeof(all_cmd))) {
        i2c_close();
        usleep(1000);
        i2c_open();
        send_regs(&all_cmd, sizeof(all_cmd));
    }
}

static uint8_t band_index(int freq)
{
    if (freq < 1800000) {
        return 0;
    } else if (freq <= 2000000) {
        return 1;
    } else if (freq < 3500000) {
        return 2;
    } else if (freq <= 4000000) {
        return 3;
    } else if (freq < 5330500) {
        return 4;
    } else if (freq <= 5405000) {
        return 5;
    } else if (freq < 7000000) {
        return 6;
    } else if (freq <= 7300000) {
        return 7;
    } else if (freq < 10100000) {
        return 8;
    } else if (freq <= 10150000) {
        return 9;
    } else if (freq < 14000000) {
        return 10;
    } else if (freq <= 14350000) {
        return 11;
    } else if (freq < 18068000) {
        return 12;
    } else if (freq <= 18168000) {
        return 13;
    } else if (freq < 21000000) {
        return 14;
    } else if (freq <= 21450000) {
        return 15;
    } else if (freq < 24890000) {
        return 16;
    } else if (freq <= 24990000) {
        return 17;
    } else if (freq < 28000000) {
        return 18;
    } else if (freq <= 29700000) {
        return 19;
    } else if (freq < 50000000) {
        return 20;
    } else if (freq <= 54000000) {
        return 21;
    } else {
        return 22;
    }
}

bool x6200_control_set_band(uint32_t freq)
{
    uint8_t band = band_index(freq);

    if (band != cur_band) {
        cur_band = band;

        // x6200_control_cmd(x6200_vi_vm, cur_band << 8);
        return true;
    }
    return false;
}

/* Extended I2C page: the custom audio stream capabilities and commands. */

static bool write_reg_block(uint16_t reg, const void *data, uint16_t len)
{
    uint8_t buf[2 + X6200_EXT_MAGIC_LEN];

    if (len > X6200_EXT_MAGIC_LEN)
        return false;

    buf[0] = (uint8_t)(reg >> 8);
    buf[1] = (uint8_t)(reg & 0xFF);
    memcpy(buf + 2, data, len);

    return send_regs(buf, (size_t)len + 2);
}

static bool ext_open_page(void)
{
    return write_reg_block(X6200_EXT_MAGIC_ADDR, X6200_EXT_MAGIC, X6200_EXT_MAGIC_LEN);
}

static bool ext_write_word(uint16_t reg, uint32_t value)
{
    return write_reg_block(reg, &value, sizeof(value));
}

bool x6200_control_custom_discover(x6200_custom_caps_t *caps)
{
    if (caps == NULL)
        return false;

    uint32_t raw[3];

    if (!get_regs(X6200_EXT_LAYOUT_ADDR, raw, sizeof(raw))) {
        printf("error getting X6200_EXT_LAYOUT_ADDR\n");
        return false;
    }

    caps->layout_version = raw[0];
    caps->audio_sample_rate = raw[1];
    caps->audio_frame_samples = raw[2];

    printf("layout_version: %u, audio_sample_rate: %u, audio_frame_samples: %u\n",
           caps->layout_version, caps->audio_sample_rate, caps->audio_frame_samples);

    if (caps->layout_version != X6200_CUSTOM_LAYOUT_VERSION)
        return false;
    if (caps->audio_sample_rate == 0 || caps->audio_frame_samples == 0)
        return false;

    return true;
}

bool x6200_control_custom_set_routes(uint32_t routes)
{
    if (routes == X6200_EXT_WORD_NOT_SENT)
        return false;

    if (!ext_open_page())
        return false;
    if (!ext_write_word(X6200_EXT_CMD_SET_AUDIO, routes))
        return false;

    x6200_flow_set_routes(routes);

    return true;
}

bool x6200_control_custom_set_telemetry_profile(uint32_t profile)
{
    if (profile == X6200_EXT_WORD_NOT_SENT)
        return false;
    if (!x6200_flow_is_custom())
        return false;

    if (!ext_open_page())
        return false;

    return ext_write_word(X6200_EXT_CMD_SET_TELEMETRY, (profile & 0xFFu) == 1u ? 1u : 0u);
}

bool x6200_control_custom_enable(const x6200_custom_caps_t *caps, uint32_t routes)
{
    if (caps == NULL)
        return false;

    if (!ext_open_page())
        return false;
    if (!ext_write_word(X6200_EXT_CMD_SET_STREAM, 1))
        return false;

    if (!x6200_flow_enter_custom(caps, routes))
        return false;

    return x6200_control_custom_set_routes(routes);
}

bool x6200_control_custom_set_tx_filter(int16_t low, int16_t high)
{
    x6200_tx_filter_t val = {.v = {.f_high = high, .f_low = low}};

    if (!ext_open_page())
        return false;

    return ext_write_word(X6200_EXT_CMD_SET_TX_FILTER, val.i);
}

bool x6200_control_custom_set_cessb(bool on, float level_db)
{
    int32_t tenths = (int32_t)(level_db * 10.0f + 0.5f);

    if (tenths < 0)
        tenths = 0;
    else if (tenths > (int32_t)X6200_CESSB_LEVEL_MAX_TENTHS)
        tenths = (int32_t)X6200_CESSB_LEVEL_MAX_TENTHS;

    x6200_cessb_t val = {.v = {.on = on, .level = (uint8_t)tenths}};

    if (!ext_open_page())
        return false;

    return ext_write_word(X6200_EXT_CMD_SET_CESSB, val.i);
}

bool x6200_control_custom_set_cw_peak(bool on, float q)
{
    int32_t tenths = (int32_t)(q * 10.0f + 0.5f);

    if (tenths < 0)
        tenths = 0;
    else if (tenths > 0xFF)
        tenths = 0xFF;

    x6200_cw_peak_t val = {.v = {.on = on, .q = (uint8_t)tenths}};

    if (!ext_open_page())
        return false;

    return ext_write_word(X6200_EXT_CMD_SET_CW_PEAK, val.i);
}

bool x6200_control_custom_set_demod_tap(x6200_demod_tap_t tap)
{
    if (!ext_open_page())
        return false;

    return ext_write_word(X6200_EXT_CMD_SET_DEMOD_TAP, tap == X6200_DEMOD_TAP_AUDIO ? 1u : 0u);
}
