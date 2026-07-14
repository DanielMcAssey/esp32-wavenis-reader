# ESP32 + CC1101 Wavenis 868 Discovery Reader

Firmware that drives an **ESP32 + CC1101** as a **Wavenis 868 MHz discovery
instrument**, aimed at reverse-engineering (and eventually reading) a
**Honeywell/Elster TPR11/7-class Wavenis** water meter.

> **Status: discovery tool, not a finished meter reader.** Wavenis is a
> *proprietary FHSS baseband* (15 channels, 868 MHz, GFSK ~9.6 ksym/s) whose
> channel plan, wake-up pattern, sync word, line coding, whitening, interleaver,
> FEC, radio frame and integrity check are all **unknown**. A wM-Bus-style packet
> stack cannot decode it, so this firmware drives the CC1101 directly and lets you
> *observe* the RF — RSSI scanning and raw symbol capture — to gather the evidence
> needed to crack it. See
> [`wavenis_868_technical_reference.md`](wavenis_868_technical_reference.md) for
> the full analysis of what is known vs. missing.

## Staged plan

- **Phase A (current) — Discovery instrument.** Serial console: RSSI band
  scanning + raw async edge capture.
- **Phase B (future) — Baseband.** Software symbol-sync → dewhiten → deinterleave
  → FEC → MAC parsing, derived from the captures.
- **Phase C (future) — Reader.** Wavenis application parser (`0x01→0x81` current
  value, 6-byte address) → publish readings to Home Assistant over MQTT.

## Hardware

| ESP32 (DOIT DevKit v1) | CC1101 | Notes |
|---|---|---|
| GPIO23 | MOSI (SI) | |
| GPIO19 | MISO (SO) | |
| GPIO18 | SCK (CLK) | |
| GPIO5  | CS (CSN) | |
| GPIO16 | GDO0 | async raw data out (edge capture) |
| GPIO17 | GDO2 | |
| 3V3 | VCC | **3.3 V only — 5 V will destroy the CC1101** |
| GND | GND | |

Add an **868 MHz antenna** (~8.6 cm wire on the ANT pad works). Pins are in
[`include/config.h`](include/config.h).

> **Hardware caveat:** the CC1101 is a narrowband, single-channel radio. The
> Wavenis target uses 15-channel FHSS, so the scanner watches one channel at a
> time and steps across the grid — catching a burst is partly a matter of dwell
> luck. For the hardest baseband work the reference doc recommends a wideband SDR
> as a companion; this firmware is the embedded/on-site capture half.

## Libraries

Declared in [`platformio.ini`](platformio.ini), installed automatically:

- `lsatan/SmartRC-CC1101-Driver-Lib` — CC1101 SPI driver, **driven directly** (raw
  GFSK / async modes). There is intentionally no wM-Bus packet library.
- `knolleary/PubSubClient` — MQTT (diagnostics for now).
- `bblanchon/ArduinoJson` — JSON payloads (HA discovery / diagnostics).

## Setup

Copy [`include/secrets.h.example`](include/secrets.h.example) → `include/secrets.h`
and fill in WiFi, MQTT and OTA credentials. `include/secrets.h` is gitignored.
`WAVENIS_ADDRESS` is reserved for a later active-reading phase and is unused now.

```bash
pio run -t upload && pio device monitor   # build, flash, open serial @115200
```

## Serial console

Type `help` on the serial monitor. Commands:

| Command | Purpose |
|---|---|
| `scan [fStart fEnd step]` | RSSI-sweep a band (MHz MHz kHz); no args = config grid. Reports per-channel noise floor and RSSI **bursts**. |
| `listen <freqMHz>` | Park on one channel; stream a burst's RSSI envelope. |
| `capture <freqMHz>` | Async raw mode; dump GDO0 edges as `E <dt_us> <level>` for offline analysis. |
| `stop` | Stop the active mode (radio idle). |
| `status` | Chip presence, current mode, radio config. |
| `regs` | Dump CC1101 registers (confirms SPI wiring via PARTNUM/VERSION). |
| `set dev\|bw\|rate\|mod <val>` | Live-tune the GFSK hypotheses. |

### Typical discovery session

1. `regs` — confirm the CC1101 answers (non-zero VERSION) → wiring is good.
2. `scan` — watch the per-channel noise floor; with the meter transmitting, look
   for a sustained RSSI **burst** (~1.1 s wake-up) on one or more channels. That
   is the first real evidence and narrows the FHSS channel plan.
3. `listen <freq>` on a channel that showed a burst — see the burst envelope/timing.
4. `capture <freq>` — record the raw GDO0 edge stream during a burst; save the
   serial log and analyse it offline (deviation, symbol rate, wake-up/sync,
   whitening, FEC). Adjust `set dev/bw/rate/mod` and repeat.

The radio parameters in `config.h` are **hypotheses** (data rate ~9.6 ksps,
deviation ~±15 kHz, wide RX BW for acquisition) — measure and refine them.

## Home Assistant / MQTT (diagnostics only)

There are no meter readings yet, so MQTT is optional and carries diagnostics. On
connect the firmware publishes a single retained
[MQTT device-discovery](https://www.home-assistant.io/integrations/mqtt/#device-based-discovery)
config exposing diagnostic sensors (reader mode, last burst frequency, last burst
RSSI).

| Topic | Payload |
|---|---|
| `wavenis/reader/diag` | JSON: `mode`, `last_burst_freq`, `last_burst_rssi` |
| `wavenis/reader/status` | `online` / `offline` (retained availability / LWT) |
| `homeassistant/device/wavenis_reader/config` | HA device discovery (retained) |

## Over-the-air (OTA) updates

Once on WiFi the device advertises itself for OTA (hostname `OTA_HOSTNAME`,
password `OTA_PASSWORD` in `secrets.h`):

```bash
export WAVENIS_OTA_PASSWORD=your-password     # macOS/Linux
$env:WAVENIS_OTA_PASSWORD = "your-password"   # Windows PowerShell
pio run -e ota -t upload
```

Target host/IP is `upload_port` in `platformio.ini` (default
`wavenis-reader.local`); override per-run with `--upload-port 192.168.1.42`.
Networking is non-blocking and self-healing (WiFi auto-reconnect, bounded MQTT
backoff). While `capture` is active, `loop()` skips all networking to protect
GDO0 edge timing.

## Project layout

```
platformio.ini                 PlatformIO config + library deps + cppcheck
include/config.h               Pins, Wavenis radio hypotheses, scan grid, topics
include/secrets.h.example      Template: WiFi/MQTT/OTA credentials + WAVENIS_ADDRESS
include/secrets.h              Your real credentials (gitignored)
src/main.cpp                   Serial console, WiFi/MQTT/OTA, HA discovery
src/wavenis_radio.{h,cpp}      Direct CC1101 control: scan / listen / capture
src/wavenis_decoder.{h,cpp}    Placeholder application decoder (Phase B/C)
REVERSE_ENGINEERING.md         Phase-by-phase how-to: what to do, and labelled assumptions
wavenis_868_technical_reference.md   Source of truth: known vs. missing protocol facts
```

## Troubleshooting

- **`[cc1101] init FAILED`** — check CS/GDO0/GDO2 wiring and 3.3 V power; a wrong
  CS pin is the usual culprit. `regs` should show a non-zero VERSION.
- **`scan` shows a flat floor, no bursts** — the meter may transmit only rarely
  (when polled / on alarm / periodically), you may be on the wrong channels, or
  the antenna/proximity is poor. Widen the grid and be patient.
- **`capture` prints `OVERFLOW`** — edges arrived faster than the serial drain;
  the buffer captured a burst but dropped the tail. Expected for long/dense bursts.
- **Watchdog resets** — usually blocking in `loop()`; keep it non-blocking, no
  long `delay()`.
