# X6200 host <-> MCU control protocol

This document describes the control interface between the host (this library,
running on the radio's Linux side) and the baseband/MCU. It contains only the
interface contract (registers, encoding, semantics) — no firmware-image
specifics such as code addresses or internal symbol names.

## Transport

* I2C bus `/dev/i2c-0`, 7-bit slave address `0x72`.
* Every transfer starts with a 16-bit **big-endian** register address.
  * write: `[addr_hi addr_lo][data...]`, data auto-increments through the
    register space;
  * read:  `[addr_hi addr_lo]` followed by a repeated-start read of N bytes.
* Implemented with `I2C_RDWR` (`send_regs()` / `get_regs()` in
  `src/low/control.c`).

## Register map

Constants are `X6200_REG_*` in `include/aether_radio/x6200_control/low/control.h`.

WRITES (host -> MCU):

| Range | Meaning |
|---|---|
| `0x0000..0x00D7` | command block: one 32-bit word per command, word offset = `cmd * 4` |
| `0xF000..0xF1FA` | calibration block (MCU RAM copy), 507 bytes; the write address wraps modulo 507 |
| `0xFFFE` | 16-bit host command |

READS (MCU -> host):

| Range | Meaning |
|---|---|
| `0x0000..0x0080` | base/FPGA info (129 bytes): hw version @ +0x01, fpga version @ +0x21, fw version @ +0x41, fw date @ +0x61 |
| `0x0100..0x02FA` | calibration block (507 bytes) |
| `0x1000..` | VFO A state |
| `0x1100..` | VFO B state |
| `0x1200..` | report state (selected VFO, FFT decimation, ...) |
| `0x2000` | `1` = base/MCU ready |
| `0x3000..0x303F` | CW decoder text: 64-byte NUL-terminated rolling string |
| `0x3040..0x3043` | CW decoder speed in WPM, IEEE-754 `float32`, little-endian |

## Command block

The host keeps a shadow of every command word (`all_cmd`) and writes a word to
register `cmd * 4`. The MCU applies only the words whose value actually changed
against its own applied shadow, so re-sending the whole block is harmless and is
used to keep the link in sync. Command IDs and their bit packing are listed in
`x6200_cmd_enum_t` (`low/control.h`); `x6200_sple_atue_trx` additionally uses the
bit flags of the `x6200_sple` enum.

### CW decoder command word

Index `32` (`0x0080`) configures the CW decoder:

| Bits | Field |
|---|---|
| `0..7` | detection threshold in 0.5 dB steps (clamped to 0..25 dB) |
| `8` | enable |
| `9..31` | reserved |

The decoder is disabled by default with threshold `0x23` (17.5 dB). The decoded
text and measured speed are read from the base read windows at `0x3000` and
`0x3040` (see the register map above).

## Host commands (`0xFFFE`)

Constants are `X6200_HOST_CMD_*` in `low/control.h`.

| Value | Meaning |
|---|---|
| `0x8002` | reset AGC |
| `0x8003` | update/dump calibration (the MCU reports the calibration block) |
| `0x8004` | start ATU tuning |
| `0x8005` | save calibration to EEPROM |
| `0x8009` | power off |
| `0x800A` | host IAP / reboot |

## Calibration block

507 bytes (`X6200_CALIBRATION_DATA_SIZE`), read at `0x0100` and written back at
`0xF000`. A write only updates the MCU RAM copy; send `X6200_HOST_CMD_SAVE_CALIB`
(`0x8005`) to persist it to EEPROM. The raw image is little-endian; reserved
ranges are kept verbatim so the offsets stay correct.

Layout (`x6200_calibration_data_t`):

| Offset | Size | Field |
|---|---|---|
| +0x000 | 0x8f | reserved |
| +0x08f | 2 | S-meter offset, HF |
| +0x091 | 2 | S-meter offset, VHF |
| +0x093 | 0x85 | reserved |
| +0x118 | 1 | `fullband_txe`: `1` = allow TX outside the calibrated bands |
| +0x119 | 2 | `bias_drive` (PA driver bias) |
| +0x11b | 2 | `bias_final` (PA final bias) |
| +0x11d | 11 x 20 | per-band entries (`x6200_calib_band_t`) |
| +0x1f9 | 1 | `'d'` = valid-calibration marker |
| +0x1fa | 1 | version |

Each band entry (`x6200_calib_band_t`, 20 bytes):

| Offset | Size | Field |
|---|---|---|
| +0x00 | 8 | `lo`, band lower limit in Hz |
| +0x08 | 8 | `hi`, band upper limit in Hz |
| +0x10 | 4 | `txe`, per-band TX enable (`0` = band disabled) |

Band order: 160m, 80m, 60m, 40m, 30m, 20m, 17m, 15m, 12m, 10m, 6m.

### Fullband TX

`fullband_txe` is a legitimate configuration option provided by the hardware
design. When set to `1` the MCU does not restrict transmission to the per-band
calibrated ranges above. `x6200_control_init()` enables it on startup.

## Telemetry flow (UART)

The base/MCU streams telemetry packets to the host over the flow UART
(`/dev/ttyS1`) together with hardware-key reports and, optionally, the extended
COBS audio stream. Every packet starts with a 4-byte magic sent as the bytes
`AA 55 55 <ver>`; the last byte selects the packet version. As a little-endian
word that is `0x005555AA | (ver << 24)`, so the host accepts a packet when
`(magic & 0x00FFFFFF) == 0x005555AA` and reads the version as `magic >> 24`.

| `ver` | Packet | Framing |
|---|---|---|
| `0xAA` | OEM (`x6200_flow_t`) | SLIP (default), or COBS chunks in the extended stream |
| `0x00` | v1 (`x6200_telemetry_flow_v1_t`) | COBS chunks only |

Both packets end with a 32-bit `crc` computed over the preceding words with
`calc_crc32` (every 32-bit word except the last). The OEM packet (552 bytes) and
the v1 packet (1064 bytes) are both a multiple of 4 bytes.

### Framing

* Default stream: SLIP, terminator `0xC0`, `0xC0 -> DB DC`, `0xDB -> DB DD`.
* Extended stream: COBS frames terminated by `0x00`. Telemetry is carried in
  chunks of frame type `0x10`: payload `[type][id][off_lo][off_hi][data...]`,
  where `id` identifies the packet and `off` is the byte offset of `data` within
  the whole packet. Chunking bounds worst-case latency so audio frames are not
  delayed behind a full telemetry packet. A chunk with `off == 0` starts a new
  packet; the first four data bytes determine the version hence the expected
  size.

### Audio frames (extended stream)

An audio frame is `[type][seq][samples...]`; `samples` are little-endian
`int16_t` mono PCM, and their count is the `audio_frame_samples` word read from
`0x4010`. `seq` is an 8-bit per-route counter that wraps at 255.

| Type | Direction | Route |
|---|---|---|
| `0x01` | MCU -> host | demodulated RX audio |
| `0x02` | host -> MCU | speaker playback |
| `0x03` | MCU -> host | microphone audio |
| `0x04` | host -> MCU | TX audio injection |

Only one route is active per direction at a time (`seq` is therefore tracked
once). The host inserts silent frames for a transport sequence break (missing
frames on the link, at most 32 per break), so consumers see a continuous
timeline; duplicate sequence numbers are not expected. Frames the consumer is
too slow to drain from the delivery buffers are dropped instead (not repaired),
reported as `rx_dropped`. TX sequence numbers are assigned by the host at send
time. Audio frames interleave with telemetry chunks on the same COBS stream and
are delivered on a dedicated thread, independently of the telemetry cadence.

### OEM (legacy) packet layout (552 bytes)

| Offset | Size | Field |
|---|---|---|
| +0x000 | 4 | magic `AA 55 55 AA` |
| +0x004 | 512 | `samples` |
| +0x204 | 4 | `flag` |
| +0x208 | 1 | `dbm` (signed) |
| +0x209 | 1 | `tx_power` |
| +0x20a | 1 | `vswr` |
| +0x20b | 1 | `alc_level` |
| +0x20c | 1 | `vext` (0.1 V) |
| +0x20d | 1 | `vbat` (0.1 V) |
| +0x20e | 1 | `batcap` (%, signed) |
| +0x20f | 1 | `bat_temp` (degC, signed) |
| +0x210 | 4 | `atu_params` (packed L/C/switch) |
| +0x214 | 2 | `shutdown_count` (seconds to auto-off) |
| +0x216 | 1 | `tx_audio_level` (0.2 dB, signed; `-128` = invalid) |
| +0x217 | 9 | `reserved_3` |
| +0x220 | 4 | `hkey` |
| +0x224 | 4 | `crc` |

### v1 packet layout (1064 bytes)

| Offset | Size | Field |
|---|---|---|
| +0x000 | 4 | magic `AA 55 55 00` |
| +0x004 | 1024 | `samples` (FFT bins) |
| +0x404 | 4 | `flag`, same bit layout as the OEM flow flags |
| +0x408 | 1 | `dbm` (signed) |
| +0x409 | 1 | `tx_power` |
| +0x40a | 1 | `vswr` |
| +0x40b | 1 | `alc_level` |
| +0x40c | 1 | `vext` (0.1 V) |
| +0x40d | 1 | `vbat` (0.1 V) |
| +0x40e | 1 | `batcap` (%) |
| +0x40f | 1 | `bat_temp` (degC, signed) |
| +0x410 | 4 | `atu_params` (packed L/C/switch) |
| +0x414 | 2 | `shutdown_count` (seconds to auto-off) |
| +0x416 | 4 | `freq` (RX, or TX while transmitting, Hz) |
| +0x41a | 1 | `bw_exp` (display bandwidth exponent) |
| +0x41b | 1 | `noise_dbm` (demod passband noise, signed) |
| +0x41c | 4 | `hkey` |
| +0x420 | 1 | `tx_audio_level` (0.2 dB, signed; `-128` = invalid) |
| +0x421 | 3 | `reserved` |
| +0x424 | 4 | `crc` |

## Extended I2C page (extended firmware)

An extended base firmware exposes an extended register page. It carries one
read-only block of three 32-bit little-endian words:

| Address | Word |
|---|---|
| `0x4008` | layout version |
| `0x400C` | host audio sample rate, Hz |
| `0x4010` | host audio samples per frame |

The host reads the layout word at `0x4008` before opening the page (no magic
needed). `0` means there is no extended page (OEM or an older build) and the
host stays on the default stream; the value the host was built for (currently
`1`) means every feature below is available; any other value means the page
must not be used. There is no separate capabilities word and no stream protocol
version — the layout word is the only gate. The version is never written; the
host hardcodes the feature set of its own version.

Commands are one 32-bit word per command at `X6200_EXT_CMD_BLOCK_ADDR + cmd * 4`
(`0x4100 + cmd * 4`), and are only applied while the page is opened by writing
the magic `R2RFE_FW` (8 bytes) at `X6200_EXT_MAGIC_ADDR` (`0x4000`). A word
equal to the MCU's shadow is not reprocessed, so re-sending is harmless;
`0xFFFFFFFF` means "not sent/skip". On an OEM image the page is absent and these
writes are ignored.

| cmd | Word | Address | Encoding |
|---|---|---|---|
| 0 | TX filter | `0x4100` | `f_low` (HPF/lower edge) in bits16..31, `f_high` (LPF/upper edge) in bits0..15, each `int16` Hz; passed to `Sdr_Tx_SetFilterFreq` |
| 1 | CESSB | `0x4104` | bit0 = enable, bits8..15 = level in 0.1 dB, clamped to 60 (6.0 dB) |
| 2 | CW peak | `0x4108` | bit0 = enable, bits8..15 = Q in 0.1; the SDR setter clamps |
| 3 | stream mode | `0x410C` | bits0..7: `1` = extended COBS framing, otherwise default (SLIP) |
| 4 | host-audio routes | `0x4110` | bits0..3 = mask: DEMOD, PLAY, MIC, TXIN |
| 5 | demod tap | `0x4114` | bits0..7: `1` = processed audio, otherwise raw demodulator output |
| 6 | telemetry profile | `0x4118` | bits0..7: `1` = v1 packet, otherwise OEM (see below) |
| 7 | AGC threshold | `0x411C` | bits0..7 = noise threshold delta in dB (0..50, clamped); other bits reserved |

### Telemetry profile (extended command 6)

Written on the extended page at `X6200_EXT_CMD_SET_TELEMETRY` (`0x4118`); the low
byte selects the profile: `0` = OEM packet, `1` = v1 packet. Selecting `1`
requires the extended COBS framing (the base switches the stream mode itself) and
is one-way until the base firmware is reflashed. The host sends it only once the
extended stream is active.
