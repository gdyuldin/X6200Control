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
| `0x3000..` | counter tables |

## Command block

The host keeps a shadow of every command word (`all_cmd`) and writes a word to
register `cmd * 4`. The MCU applies only the words whose value actually changed
against its own applied shadow, so re-sending the whole block is harmless and is
used to keep the link in sync. Command IDs and their bit packing are listed in
`x6200_cmd_enum_t` (`low/control.h`); `x6200_sple_atue_trx` additionally uses the
bit flags of the `x6200_sple` enum.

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
