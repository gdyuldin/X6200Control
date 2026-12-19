/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * From the repository root:
 *   cc -std=gnu11 -Wall -Wextra -Werror -Iinclude tests/flow_test.c -o flow_test
 *   ./flow_test
 *
 * Include the reader here to use a nonblocking pipe and reset the parser
 * without opening a serial port or adding test hooks to the public API.
 */
#include "../src/low/flow.c"

#undef NDEBUG
#include <assert.h>

_Static_assert(sizeof(x6200_flow_t) == 552, "unexpected flow packet layout");

static int writer;

static void send_bytes(const uint8_t *data, size_t len)
{
    assert(write(writer, data, len) == (ssize_t)len);
}

static void expect_none(void)
{
    x6200_flow_t out, before;
    memset(&out, 0xa5, sizeof(out));
    memcpy(&before, &out, sizeof(out));
    assert(!x6200_flow_read(&out));
    assert(memcmp(&out, &before, sizeof(out)) == 0);
}

static void expect_packet(const x6200_flow_t *expected)
{
    x6200_flow_t out;
    assert(x6200_flow_read(&out));
    assert(memcmp(&out, expected, sizeof(out)) == 0);
}

/* Independent bit-at-a-time CRC over the unescaped words. */
static uint32_t reference_crc(const x6200_flow_t *packet)
{
    uint32_t crc = 0xffffffff;
    const uint8_t *bytes = (const uint8_t *)packet;
    for (size_t i = 0; i < offsetof(x6200_flow_t, crc); i += 4) {
        uint32_t word;
        memcpy(&word, bytes + i, sizeof(word));
        crc ^= word;
        for (int bit = 0; bit < 32; ++bit)
            crc = (crc << 1) ^ (crc & 0x80000000 ? 0x04c11db7 : 0);
    }
    return crc;
}

static x6200_flow_t packet(uint8_t id)
{
    x6200_flow_t p = {.magic = 0xaa5555aa};
    p.samples[0] = id;
    p.crc = reference_crc(&p);
    return p;
}

#define MAX_WIRE (2 * sizeof(x6200_flow_t) + 1)

static size_t encode(uint8_t *wire, const x6200_flow_t *p)
{
    const uint8_t *bytes = (const uint8_t *)p;
    size_t n = 0;
    for (size_t i = 0; i < sizeof(*p); ++i) {
        uint8_t b = bytes[i];
        if (b == 0xc0 || b == 0xdb) {
            wire[n++] = 0xdb;
            wire[n++] = b == 0xc0 ? 0xdc : 0xdd;
        } else {
            wire[n++] = b;
        }
    }
    wire[n++] = 0xc0;
    return n;
}

static void test_boundaries(void)
{
    x6200_flow_t a = packet(1), b = packet(2);
    uint8_t wire[2 * MAX_WIRE];
    size_t n = encode(wire, &a);
    assert(n == sizeof(a) + 1);

    /* A preceding END, then a read ending exactly at the CRC. Previously
     * that read could return the frame and leave it queued for a second time. */
    send_bytes(wire + n - 1, 1);
    expect_none();
    send_bytes(wire, n - 1);
    expect_none();
    send_bytes(wire + n - 1, 1);
    expect_packet(&a);
    expect_none();

    /* Both frames arrive together. Deliver the second without another write. */
    n += encode(wire + n, &b);
    send_bytes(wire, n);
    expect_packet(&a);
    expect_packet(&b);
    expect_none();
}

static void test_escapes(void)
{
    /* Each pair puts END and ESC in one of the four CRC byte positions. */
    const uint8_t ids[] = {237, 113, 149, 231, 165, 111, 70, 242};
    uint8_t wire[MAX_WIRE];
    for (size_t i = 0; i < sizeof(ids); ++i) {
        x6200_flow_t p = packet(ids[i]);
        assert(((p.crc >> (8 * (i / 2))) & 0xff) == (i % 2 ? 0xdb : 0xc0));
        size_t n = encode(wire, &p);
        for (size_t split = 1; split < n; ++split) {
            send_bytes(wire, split);
            expect_none();
            expect_none(); /* EAGAIN must not lose a pending escape. */
            send_bytes(wire + split, n - split);
            expect_packet(&p);
            expect_none();
        }
    }

    x6200_flow_t p = packet(3);
    for (size_t i = 0; i < sizeof(p.samples); ++i)
        p.samples[i] = i % 2 ? 0xdb : 0xc0;
    p.vswr = 0xc0;
    p.tx_power = 0xdb;
    p.crc = reference_crc(&p);
    size_t n = encode(wire, &p);
    for (size_t i = 0; i < n - 1; ++i) {
        send_bytes(wire + i, 1);
        expect_none();
    }
    send_bytes(wire + n - 1, 1);
    expect_packet(&p);
    expect_none();
}

static void test_recovery(void)
{
    x6200_flow_t good = packet(1), bad = good;
    uint8_t wire[2 * MAX_WIRE];
    const uint8_t noise[] = {0x03, 0xc0, 0xc0, 0xdb, 0xc0};
    send_bytes(noise, sizeof(noise));
    expect_none();

    bad.samples[5] ^= 1;
    send_bytes(wire, encode(wire, &bad));
    expect_none();
    bad.magic = 0;
    bad.crc = reference_crc(&bad);
    send_bytes(wire, encode(wire, &bad));
    expect_none();

    /* Delimiters belong to the frame. A valid prefix alone is insufficient. */
    size_t n = encode(wire, &good);
    wire[n - 1] = 0;
    wire[n] = 0xc0;
    send_bytes(wire, n + 1);
    expect_none();
    /* Stay out of sync across reads, even when the next bytes look valid. */
    send_bytes(wire, n); /* The extra byte is present, but END is still missing. */
    expect_none();
    n = encode(wire, &good);
    send_bytes(wire, n);
    expect_none();
    send_bytes(wire, n);
    expect_packet(&good);

    wire[6] = 0xdb;
    wire[7] = 0;
    size_t m = encode(wire + 8, &good);
    send_bytes(wire, 8 + m);
    expect_none();

    /* Reject a short frame, then find the next one in the same read. */
    wire[0] = 0xaa;
    wire[1] = 0xc0;
    m = encode(wire + 2, &good);
    send_bytes(wire, 2 + m);
    expect_packet(&good);
    expect_none();
}

static void test_key_and_restart(void)
{
    uint8_t wire[2 * MAX_WIRE];
    x6200_flow_t p = packet(1);
    p.hkey = X6200_HKEY_UP;
    p.crc = reference_crc(&p);
    send_bytes(wire, encode(wire, &p));
    expect_packet(&p);

    /* A rejected packet must not set the key for the next retry. */
    x6200_flow_t bad = p;
    bad.hkey = X6200_HKEY_F1;
    bad.crc = reference_crc(&bad);
    bad.samples[7] ^= 1;
    send_bytes(wire, encode(wire, &bad));
    expect_none();

    /* The base changed the key after computing the CRC. Return the new key. */
    p.hkey = X6200_HKEY_DOWN;
    send_bytes(wire, encode(wire, &p));
    expect_packet(&p);

    /* A restart forgets both queued input and the previous key. */
    p.crc = reference_crc(&p);
    size_t n = encode(wire, &p);
    n += encode(wire + n, &p);
    send_bytes(wire, n);
    expect_packet(&p);
    flow_reset();
    expect_none();
    p.hkey = X6200_HKEY_UP;
    send_bytes(wire, encode(wire, &p));
    expect_none();

    p.crc = reference_crc(&p);
    n = encode(wire, &p);
    send_bytes(wire, n - 1);
    expect_none();
    flow_reset();
    send_bytes(wire + n - 1, 1);
    expect_none();
    send_bytes(wire, n);
    expect_packet(&p);
    expect_none();
}

int main(void)
{
    int fds[2];
    assert(pipe(fds) == 0);
    flow_fd = fds[0];
    writer = fds[1];
    assert(fcntl(flow_fd, F_SETFL, O_NONBLOCK) == 0);
    flow_reset();

    test_boundaries();
    test_escapes();
    test_recovery();
    test_key_and_restart();

    close(writer);
    close(flow_fd);
    puts("X6200 flow tests passed");
    return 0;
}
