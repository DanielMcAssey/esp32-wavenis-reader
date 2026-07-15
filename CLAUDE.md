# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

Firmware (PlatformIO / Arduino / ESP32) that drives a **CC1101** transceiver as a
**Wavenis 868 MHz discovery instrument**, aimed at reverse-engineering and eventually
reading a **Honeywell/Elster TPR11/7-class Wavenis** water meter. It began as a Diehl
IZAR RC 868 wM-Bus reader and has been retargeted.

**Why it looks so different from a normal meter reader:** Wavenis is a *proprietary FHSS
baseband* (15 channels, 868 MHz, GFSK ~9.6 ksym/s). Its channel plan, hopping sequence,
wake-up pattern, sync word, line coding, whitening, interleaver, FEC, radio-frame layout
and integrity check are all **unknown** — see `wavenis_868_technical_reference.md` (the
source of truth for what is known vs. missing). A wM-Bus-style packet stack is useless
here, so there is **no `wMbus-lib`**: the CC1101 is driven register-by-register and we
observe energy / raw symbols ourselves.

This is therefore currently a **passive-discovery tool**, not a finished reader.

## Staged plan

- **Phase A (current) — Discovery instrument.** Serial console driving the CC1101 in raw
  modes: RSSI band scanning + raw async edge capture. Produces the evidence needed to
  crack the baseband.
- **Phase B (future) — Baseband.** Once captures reveal the parameters, implement software
  symbol-sync → dewhiten → deinterleave → FEC → MAC parsing on-device.
- **Phase C (future) — Reader.** Wavenis application parser (`0x01→0x81` current value,
  6-byte address, etc.) → publish readings over the existing MQTT/HA path.

## Commands

```bash
pio run                      # build (default env: usb)
pio run -t upload            # build + flash over USB
pio device monitor           # serial @115200 (esp32_exception_decoder + timestamps)
pio run -e ota -t upload     # flash wirelessly (needs WAVENIS_OTA_PASSWORD env var)
pio check                    # cppcheck static analysis
clang-format -i src/*.cpp src/*.h include/*.h   # format to .clang-format
```

There is **no test suite** — verification is on-device via the serial console. Flash, open
`pio device monitor`, and drive it with the serial commands below.

OTA target host is `upload_port` in `platformio.ini` (default `wavenis-reader.local`);
override per-run with `--upload-port <ip>`. `WAVENIS_OTA_PASSWORD` must match `OTA_PASSWORD`
in `include/secrets.h`.

## Serial console

Type `help` on the serial monitor. Commands:

- `scan [fStart fEnd step]` — RSSI-sweep a band (MHz MHz kHz); no args uses the config grid.
  Reports per-channel noise floor and RSSI **bursts** (finds *where/when* the meter
  transmits and the ~1.1 s long / 50 ms short wake-up signatures).
- `listen <freqMHz>` — park on one channel and stream the RSSI envelope of a burst.
- `capture <freqMHz> [maxBursts]` — async raw mode; dumps GDO0 edge timings as
  `E <dt_us> <level>` lines and live bit-sliced hex as `H ..` lines for offline
  wake-up/sync/whitening/FEC analysis. `maxBursts` (optional) auto-stops after that
  many bursts; 0/omitted is unbounded.
- `hunt [fStart fEnd step] [maxBursts]` — scan + capture fused: sweeps the grid like
  `scan`, freezes and captures edges like `capture` the instant a burst is detected on
  any channel, then resumes sweeping once the burst ends. Since the FHSS hop plan is
  unknown, this is what actually catches a burst without knowing which of the 15
  channels it lands on.
- `log` — print the in-RAM burst log (this session, per-burst freq/RSSI/duration/edges
  + first bytes). `log flash` prints the LittleFS-persisted log (survives reboot,
  for unattended multi-hour monitoring). `log clear` erases the LittleFS log.
- `stop`, `status`, `regs`, `help`.
- `set dev|bw|rate|mod <value>` — live-tune the GFSK hypotheses.
- `set margin <dB>` — RSSI margin above the tracked noise floor that counts as a burst.
- `set invert <on|off>` — flip GDO0 polarity before bit-slicing.
- `set code <nrz|manchester>` — line-coding hypothesis used by the bit-slicer.
- `set verbose <on|off>` — toggle heartbeat/floor-table chatter (burst markers, edge/hex
  data, histograms, and log output are always printed regardless of this setting).

## Setup prerequisite

`include/secrets.h` is gitignored and required to build. Copy `include/secrets.h.example`
→ `include/secrets.h` and set WiFi, MQTT, and OTA credentials. `WAVENIS_ADDRESS` is
reserved for a later (active-reading) phase and is unused now.

## Architecture

- **`include/config.h`** — CC1101 pins, the **Wavenis radio hypotheses** (data rate,
  deviation, RX bandwidth, modulation) and the **scan grid** (the search space for the
  unknown 15-channel plan), plus MQTT/HA topics and resilience constants. The radio values
  are explicitly *starting hypotheses to be measured*, not confirmed facts.

- **`src/wavenis_radio.{h,cpp}`** — direct CC1101 control (no packet engine). One GFSK
  front-end config shared by three modes: `SCAN` (sweep + per-channel noise floor + burst
  detection), `LISTEN` (single-channel RSSI envelope), `CAPTURE` (async raw GDO0 edge
  timestamping via a GPIO ISR ring buffer). All timing-sensitive work lives here; `loop()`
  just calls `radio.poll()`.

- **`src/wavenis_decoder.{h,cpp}`** — **placeholder** for Phase B/C. Documents the target
  decode pipeline and the `WavenisReading` type; `wavenisDecode()` returns `valid=false`
  until the baseband is cracked.

- **`src/main.cpp`** — the serial command console plus WiFi/MQTT/OTA. Networking is
  non-blocking and self-healing; MQTT is optional and carries only diagnostics (mode, last
  burst freq/RSSI) for now.

### Networking is deliberately non-blocking (do not break this)

`maintainWifi()` / `maintainMqtt()` run on a periodic non-blocking cadence
(`NET_CHECK_INTERVAL_MS`) with bounded MQTT backoff and a short socket timeout. **Never add
`delay()` or blocking calls to `loop()`.** No WiFi simply skips MQTT (discovery still works
over serial). While `CAPTURE` is active, `loop()` skips *all* networking so it cannot
disturb GDO0 edge timing.

## Conventions

- Pins, topics, radio hypotheses and tuning constants are `#define`s in `config.h` — reuse
  them rather than hard-coding.
- The CC1101 is driven via `lsatan/SmartRC-CC1101-Driver-Lib` directly (`setModulation`,
  `setDeviation`, `setRxBW`, `setDRate`, `setMHZ`, `getRssi`, raw `SpiWriteReg`/`SpiReadReg`).
- Libraries are pinned in `platformio.ini` (`platform = espressif32@7.0.1`). Bump deliberately.
- Treat `wavenis_868_technical_reference.md` as authoritative for protocol facts and unknowns.
