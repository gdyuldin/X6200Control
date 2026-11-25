/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2025 Georgy Dyuldin aka R2RFE
 */

#include "aether_radio/x6200_control/control.h"
#include "aether_radio/x6200_control/low/control.h"
#include "aether_radio/x6200_control/low/uart.h"
#include "aether_radio/x6200_control/low/crc16.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHUNK_SIZE 1024

/* Trigger phase: poke 'c' and count 'y' replies. */
#define TRIGGER_TIMEOUT_MS 100000
#define TRIGGER_READ_MS 100
#define BOOTLOADER_YES_COUNT 11

/* Single-byte command phase. */
#define CMD_TIMEOUT_MS 5000
#define CMD_TRIES 10

/* XMODEM data phase. */
#define XMODEM_TIMEOUT_MS 10000
#define XMODEM_TRIES 10

typedef struct
{
    char *path;
    x6200_fw_upgrade_cb cb;
} upgrade_args_t;

static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t state_cond = PTHREAD_COND_INITIALIZER;
static bool running = false;

static void notify(x6200_fw_upgrade_cb cb, x6200_fw_upgrade_code_t code, int progress)
{
    if (cb) {
        x6200_fw_upgrade_msg_t msg;
        msg.code = code;
        msg.progress = progress;
        cb(msg);
    }
}

static int elapsed_ms(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int)((now.tv_sec - start->tv_sec) * 1000 +
                 (now.tv_nsec - start->tv_nsec) / 1000000);
}

static bool read_byte(char *b, int timeout_ms)
{
    if (timeout_ms <= 0)
        return false;
    return x6200_uart_communicate(NULL, 0, b, 1, (size_t)timeout_ms);
}

/* Send one command byte and wait for the expected reply (case-insensitive),
 * skipping any diagnostic text in between. */
static bool send_cmd(char cmd, char expected, int per_try_ms, int tries)
{
    char b;

    for (int t = 0; t < tries; t++) {
        if (!x6200_uart_communicate(&cmd, 1, NULL, 0, 0))
            return false;

        struct timespec start;
        clock_gettime(CLOCK_MONOTONIC, &start);
        for (;;) {
            int rem = per_try_ms - elapsed_ms(&start);
            if (rem <= 0)
                break;
            if (!read_byte(&b, rem))
                break;
            if ((b & 0xDF) == (expected & 0xDF))
                return true;
        }
    }
    return false;
}

/* Trigger the bootloader: keep poking 'c' until BOOTLOADER_YES_COUNT 'y'. */
static bool wait_for_bootloader(void)
{
    char b;
    int yes = 0;

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (elapsed_ms(&start) < TRIGGER_TIMEOUT_MS) {
        char c = 'c';
        if (x6200_uart_communicate(&c, 1, &b, 1, TRIGGER_READ_MS)) {
            if ((b & 0xDF) == 0x59) {
                if (++yes >= BOOTLOADER_YES_COUNT)
                    return true;
            }
        }
    }
    return false;
}

/* After 'p' the bootloader emits diagnostic bytes and then 'C'. */
static bool wait_for_xmodem(void)
{
    char b;

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (elapsed_ms(&start) < CMD_TIMEOUT_MS) {
        int rem = CMD_TIMEOUT_MS - elapsed_ms(&start);
        if (!read_byte(&b, rem))
            break;
        if (b == 0x43)
            return true;
    }
    return false;
}

/* XMODEM-1K block; ACK=0x06, NAK=0x15 (resend), CAN=0x18 (canceled). */
static bool send_block(const uint8_t *data, uint8_t pkt)
{
    struct __attribute__((__packed__))
    {
        uint8_t start;
        uint8_t n;
        uint8_t n_inv;
        uint8_t data[CHUNK_SIZE];
        uint8_t crc_hi;
        uint8_t crc_lo;
    } frame;

    frame.start = 0x02;
    frame.n = pkt;
    frame.n_inv = (uint8_t)~pkt;
    memcpy(frame.data, data, CHUNK_SIZE);

    uint16_t crc = crc16(data, CHUNK_SIZE);
    frame.crc_hi = (uint8_t)(crc >> 8);
    frame.crc_lo = (uint8_t)(crc & 0xFF);

    char resp;
    for (int t = 0; t < XMODEM_TRIES; t++) {
        if (!x6200_uart_communicate((char *)&frame, sizeof(frame), &resp, 1,
                                    XMODEM_TIMEOUT_MS))
            continue; /* timeout: resend the same block */
        if (resp == 0x06)
            return true;
        if (resp == 0x18)
            return false; /* canceled */
        /* 0x15 or anything else: resend */
    }
    return false;
}

static void upgrade_run(const char *path, x6200_fw_upgrade_cb cb)
{
    uint8_t *data = NULL;
    bool ok = true;

    FILE *f = fopen(path, "rb");
    if (!f) {
        perror("Can't open firmware file");
        notify(cb, X6200_FW_UPGRADE_ERR_FILE, 0);
        return;
    }

    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsize <= 0) {
        printf("Empty firmware file\n");
        fclose(f);
        notify(cb, X6200_FW_UPGRADE_ERR_FILE, 0);
        return;
    }

    size_t size = (size_t)fsize;
    size_t pad = (CHUNK_SIZE - (size % CHUNK_SIZE)) % CHUNK_SIZE;
    size_t total = size + pad;

    data = malloc(total);
    if (!data) {
        fclose(f);
        notify(cb, X6200_FW_UPGRADE_ERR_FILE, 0);
        return;
    }
    if (fread(data, 1, size, f) != size) {
        printf("Error reading firmware file\n");
        fclose(f);
        free(data);
        notify(cb, X6200_FW_UPGRADE_ERR_FILE, 0);
        return;
    }
    fclose(f);
    memset(data + size, 0xFF, pad); /* pad the last block */

    size_t n_chunks = total / CHUNK_SIZE;

    if (!x6200_uart_open_fd()) {
        notify(cb, X6200_FW_UPGRADE_ERR_UART, 0);
        free(data);
        return;
    }

    x6200_uart_set_suspended(true);
    x6200_uart_lock();
    x6200_uart_flush();

    /* Duplicate reboot trigger over the I2C command channel (best effort). */
    x6200_control_host_cmd(X6200_HOST_CMD_IAP_REBOOT);

    /* Keep the host off the I2C link until the upgrade finishes. */
    x6200_i2c_set_suspended(true);

    notify(cb, X6200_FW_UPGRADE_TRIGGER, 0);
    if (!wait_for_bootloader()) {
        notify(cb, X6200_FW_UPGRADE_ERR_TRIGGER, 0);
        ok = false;
        goto done;
    }
    x6200_uart_flush();

    notify(cb, X6200_FW_UPGRADE_CONNECT, 0);
    if (!send_cmd('c', 'y', CMD_TIMEOUT_MS, CMD_TRIES)) {
        notify(cb, X6200_FW_UPGRADE_ERR_CONNECT, 0);
        ok = false;
        goto done;
    }

    notify(cb, X6200_FW_UPGRADE_ERASE, 0);
    if (!send_cmd('r', 'g', CMD_TIMEOUT_MS, CMD_TRIES)) {
        notify(cb, X6200_FW_UPGRADE_ERR_ERASE, 0);
        ok = false;
        goto done;
    }

    notify(cb, X6200_FW_UPGRADE_XMODEM_START, 0);
    if (!send_cmd('p', 'g', CMD_TIMEOUT_MS, CMD_TRIES) || !wait_for_xmodem()) {
        notify(cb, X6200_FW_UPGRADE_ERR_XMODEM_START, 0);
        ok = false;
        goto done;
    }

    for (size_t i = 0; i < n_chunks; i++) {
        if (!send_block(data + i * CHUNK_SIZE, (uint8_t)(i + 1))) {
            notify(cb, X6200_FW_UPGRADE_ERR_SENDING, 0);
            ok = false;
            goto done;
        }
        notify(cb, X6200_FW_UPGRADE_SENDING, (int)((i + 1) * 100 / n_chunks));
    }

    notify(cb, X6200_FW_UPGRADE_REBOOT, 100);
    {
        char eot = 0x04;
        char resp;
        if (!x6200_uart_communicate(&eot, 1, &resp, 1, XMODEM_TIMEOUT_MS) ||
            resp != 0x06) {
            notify(cb, X6200_FW_UPGRADE_ERR_REBOOT, 0);
            ok = false;
            goto done;
        }
    }

    usleep(3000000); /* let the bootloader hand over to the application */

    // Wait for marker byte
    x6200_uart_flush();
    while (true) {
        char b;
        if (!read_byte(&b, 10000)) {
            usleep(100000);
            continue;
        }
        if (b == 0xAA) {
            break;
        }
    }
    notify(cb, X6200_FW_UPGRADE_DONE, 100);

done:
    (void)ok;
    x6200_i2c_set_suspended(false);
    x6200_control_invalidate_base_info();
    x6200_uart_unlock();
    x6200_uart_set_suspended(false);
    free(data);
}

static void *upgrade_thread(void *arg)
{
    upgrade_args_t *a = (upgrade_args_t *)arg;

    upgrade_run(a->path, a->cb);
    free(a->path);
    free(a);

    pthread_mutex_lock(&state_lock);
    running = false;
    pthread_cond_broadcast(&state_cond);
    pthread_mutex_unlock(&state_lock);

    return NULL;
}

bool x6200_base_firmware_upgrade(const char *path, x6200_fw_upgrade_cb notify_cb)
{
    if (!path || !notify_cb)
        return false;
    if (access(path, F_OK) != 0) {
        perror("Firmware file is not accessible");
        return false;
    }

    pthread_mutex_lock(&state_lock);
    if (running) {
        pthread_mutex_unlock(&state_lock);
        return false;
    }
    running = true;
    pthread_mutex_unlock(&state_lock);

    upgrade_args_t *args = malloc(sizeof(*args));
    if (!args) {
        pthread_mutex_lock(&state_lock);
        running = false;
        pthread_mutex_unlock(&state_lock);
        return false;
    }
    args->path = strdup(path);
    args->cb = notify_cb;
    if (!args->path) {
        free(args);
        pthread_mutex_lock(&state_lock);
        running = false;
        pthread_mutex_unlock(&state_lock);
        return false;
    }

    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    int res = pthread_create(&thread, &attr, upgrade_thread, args);
    pthread_attr_destroy(&attr);

    if (res != 0) {
        free(args->path);
        free(args);
        pthread_mutex_lock(&state_lock);
        running = false;
        pthread_mutex_unlock(&state_lock);
        return false;
    }

    return true;
}

bool x6200_fw_upgrade_is_running(void)
{
    pthread_mutex_lock(&state_lock);
    bool res = running;
    pthread_mutex_unlock(&state_lock);
    return res;
}

void x6200_fw_upgrade_wait(void)
{
    pthread_mutex_lock(&state_lock);
    while (running)
        pthread_cond_wait(&state_cond, &state_lock);
    pthread_mutex_unlock(&state_lock);
}
