/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2025 Georgy Dyuldin aka R2RFE
 */

#include "aether_radio/x6200_control/low/uart.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <termios.h>
#include <time.h>

#include <linux/serial.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int uart_fd = -1;
static int epoll_fd = -1;
static pthread_mutex_t fd_mutex = PTHREAD_MUTEX_INITIALIZER;
static volatile bool is_suspended = false;

bool x6200_uart_open_fd()
{
    if (uart_fd >= 0) {
        printf("UART already opened\n");
        return true;
    }
    uart_fd = open("/dev/ttyS1", O_RDWR | O_NONBLOCK | O_NOCTTY);

    if (uart_fd < 0)
        return false;

    struct termios attr;

    tcgetattr(uart_fd, &attr);

    cfsetispeed(&attr, B1500000);
    cfsetospeed(&attr, B1500000);

    cfmakeraw(&attr);

    if (tcsetattr(uart_fd, 0, &attr) < 0) {
        x6200_uart_close_fd();
        return false;
    }

    epoll_fd = epoll_create1(0);
    if (epoll_fd < 0) {
        x6200_uart_close_fd();
        return false;
    }

    struct epoll_event ev = {.events = EPOLLIN, .data.fd = uart_fd};
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, uart_fd, &ev) < 0) {
        x6200_uart_close_fd();
        return false;
    }

    return true;
}

bool x6200_uart_close_fd()
{
    if (epoll_fd >= 0) {
        close(epoll_fd);
        epoll_fd = -1;
    }
    if (uart_fd >= 0) {
        close(uart_fd);
        uart_fd = -1;
    } else {
        printf("UART already closed\n");
    }
    return true;
}

void x6200_uart_lock()
{
    pthread_mutex_lock(&fd_mutex);
}

void x6200_uart_unlock()
{
    pthread_mutex_unlock(&fd_mutex);
}

void x6200_uart_set_suspended(bool on)
{
    is_suspended = on;
}

ssize_t x6200_uart_read(void *buf, size_t nbytes)
{
    if (is_suspended)
        return 0;

    x6200_uart_lock();
    ssize_t res = read(uart_fd, buf, nbytes);
    x6200_uart_unlock();
    return res;
}

ssize_t x6200_uart_read_wait(void *buf, size_t nbytes, int timeout_ms)
{
    if (nbytes == 0 || timeout_ms <= 0 || is_suspended)
        return 0;

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    size_t total_read = 0;
    char *out = (char *)buf;

    while (total_read < nbytes) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed_ms =
            (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
        int remaining = timeout_ms - (int)elapsed_ms;
        if (remaining <= 0)
            break;

        struct epoll_event event;
        int n = epoll_wait(epoll_fd, &event, 1, remaining);
        if (n <= 0)
            break;

        x6200_uart_lock();
        ssize_t res = read(uart_fd, out + total_read, nbytes - total_read);
        x6200_uart_unlock();

        if (res < 0) {
            if (errno == EAGAIN || errno == EINTR)
                continue;
            return -1;
        }
        if (res == 0)
            break;

        total_read += res;
    }

    return (ssize_t)total_read;
}

ssize_t x6200_uart_read_some(void *buf, size_t nbytes, int timeout_ms)
{
    if (nbytes == 0 || is_suspended)
        return 0;

    struct epoll_event event;
    int n = epoll_wait(epoll_fd, &event, 1, timeout_ms);
    if (n <= 0)
        return 0;

    uint8_t *out = buf;
    size_t total = 0;

    /* Drain everything already queued so the RX buffer does not fill between
     * wakeups; the port is O_NONBLOCK, so the loop ends on EAGAIN. */
    while (total < nbytes) {
        x6200_uart_lock();
        ssize_t res = read(uart_fd, out + total, nbytes - total);
        x6200_uart_unlock();

        if (res < 0) {
            if (errno == EAGAIN || errno == EINTR)
                break;
            return total > 0 ? (ssize_t)total : -1;
        }
        if (res == 0)
            break;

        total += (size_t)res;
    }

    return (ssize_t)total;
}

bool x6200_uart_write_all(const void *buf, size_t nbytes)
{
    if (uart_fd < 0)
        return false;

    const uint8_t *p = buf;
    int stalls = 0;

    while (nbytes > 0) {
        x6200_uart_lock();
        ssize_t res = write(uart_fd, p, nbytes);
        x6200_uart_unlock();

        if (res < 0) {
            if (errno == EAGAIN || errno == EINTR) {
                /* Bound the wait so a dead link does not block the audio path forever. */
                if (++stalls > 2000)
                    return false;
                usleep(50);
                continue;
            }
            return false;
        }

        stalls = 0;
        p += res;
        nbytes -= (size_t)res;
    }

    return true;
}

void x6200_uart_flush()
{
    int res = tcflush(uart_fd, TCIOFLUSH);
    if (res != 0) {
        perror("Can't flush UART");
    }
}

bool x6200_uart_set_flow_control(bool on)
{
    if (uart_fd < 0)
        return false;

    struct termios attr;
    if (tcgetattr(uart_fd, &attr) < 0)
        return false;

    if (on)
        attr.c_cflag |= CRTSCTS;
    else
        attr.c_cflag &= ~CRTSCTS;

    return tcsetattr(uart_fd, TCSANOW, &attr) == 0;
}

bool x6200_uart_get_errors(x6200_uart_errors_t *out)
{
    if (out == NULL || uart_fd < 0)
        return false;

    struct serial_icounter_struct ic;
    if (ioctl(uart_fd, TIOCGICOUNT, &ic) < 0)
        return false;

    out->rx = (uint32_t)ic.rx;
    out->overrun = (uint32_t)ic.overrun;
    out->frame = (uint32_t)ic.frame;
    out->parity = (uint32_t)ic.parity;
    out->brk = (uint32_t)ic.brk;
    out->buf_overrun = (uint32_t)ic.buf_overrun;

    return true;
}

bool x6200_uart_communicate(char *data, size_t data_len, char *answer, size_t answer_len,
                            size_t wait_for_ms)
{
    if (uart_fd < 0) {
        printf("Flow fd is not opened\n");
        return false;
    }

    while (data_len) {
        ssize_t size = write(uart_fd, data, data_len);
        if (size < 0) {
            if (errno == EAGAIN) {
                usleep(1000);
                continue;
            }
            perror("Error during send data");
            return false;
        }
        data_len -= size;
        data += size;
    }

    char *buf = answer;
    for (size_t i = 0; i < wait_for_ms; i++) {
        ssize_t size = read(uart_fd, buf, answer_len);
        if (size < 0) {
            if (errno == EAGAIN) {
                usleep(1000);
                continue;
            }
            perror("Error during receiving data");
            return false;
        }

        answer_len -= size;
        buf += size;
        if (answer_len == 0) {
            break;
        } else {
            usleep(1000);
        }
    }
    if (answer_len > 0) {
        printf("Waiting answer timeout\n");
        return false;
    }
    return true;
}
