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

## Connecting to the serial console

The entire discovery instrument is driven over one USB serial connection at
**115200 baud, 8N1, newline (`\n` or `\r\n`) line ending**. `pio device monitor`
(below) is the easiest option and is what this project's `monitor_filters` are
tuned for (crash-backtrace decoding + per-line timestamps), but any serial
terminal works if PlatformIO isn't available — e.g. flashing was done from
somewhere else, or you just want a lighter-weight terminal for a long unattended
`hunt` session.

### Option 1 — PlatformIO (recommended, identical on every OS)

```bash
pio device monitor                 # auto-detects the port
pio device monitor -p COM5         # or force a specific port (Windows)
pio device monitor -p /dev/ttyUSB0 # or force a specific port (Linux)
pio device monitor -p /dev/cu.usbserial-0001   # or (macOS)
```

`pio device list` prints every serial port PlatformIO can see, which is the
fastest way to find the right one on any platform. Exit with `Ctrl+C`.

### Option 2 — PuTTY (Windows)

1. Find the COM port: Device Manager → **Ports (COM & LPT)** while the board is
   plugged in (usually `Silicon Labs CP210x` or `CH340`), or run
   `pio device list` in PowerShell.
2. Open PuTTY → Connection type **Serial** → **Serial line** = `COMx` →
   **Speed** = `115200` → **Open**.
3. Under *Terminal*, set **Implicit CR in every LF** (or just press Enter after
   each command — the firmware only needs a newline) so command echo looks
   right.
4. Type `help` and press Enter to confirm the console responds.

`plink` (PuTTY's CLI companion, included in the PuTTY install) also works
non-interactively if you want to script something: `plink -serial COM5 -sercfg 115200,8,1,n,N`.

### Option 3 — macOS / Linux terminal (`screen` or `minicom`)

```bash
ls /dev/tty.usb*      # macOS — find the port
ls /dev/ttyUSB*       # Linux — find the port
screen /dev/tty.usbserial-0001 115200   # macOS example
screen /dev/ttyUSB0 115200              # Linux example
```

Exit `screen` with `Ctrl+A` then `K` (confirm with `y`), or `Ctrl+A` `\`.
`minicom -D /dev/ttyUSB0 -b 115200` is an alternative if `screen` isn't
installed. On Linux you may need to be in the `dialout` group (or use `sudo`)
to open the port.

### Option 4 — Arduino IDE Serial Monitor

Tools → Port → select the board's port, then Tools → Serial Monitor. Set the
baud rate dropdown (bottom-right of the monitor window) to `115200` and the
line-ending dropdown to `Newline` or `Both NL & CR`.

> Whichever tool you use, only one program can hold the serial port open at a
> time — close the monitor before `pio run -t upload` (PlatformIO's `upload`
> target does this automatically when it owns the port, but a separate PuTTY/
> screen session will need to be closed manually first).

## Serial console

Type `help` on the serial monitor. Commands:

| Command | Purpose |
|---|---|
| `scan [fStart fEnd step]` | RSSI-sweep a band (MHz MHz kHz); no args = config grid. Reports per-channel noise floor and RSSI **bursts**. |
| `listen <freqMHz>` | Park on one channel; stream a burst's RSSI envelope. |
| `capture <freqMHz> [maxBursts]` | Async raw mode; dump GDO0 edges as `E <dt_us> <level>` and live bit-sliced hex as `H ..` for offline analysis. `maxBursts` auto-stops after that many bursts. |
| `hunt [fStart fEnd step] [maxBursts]` | Scan + capture fused: sweeps the grid, freezes and captures the instant a burst is detected on any channel, then resumes — catches a burst without knowing which of the 15 channels it lands on. |
| `log` / `log flash` / `log clear` | Print the in-RAM (this session) or LittleFS-persisted (survives reboot) burst log — freq/RSSI/duration/edges + full captured byte stream; `clear` erases the flash copy. |
| `stop` | Stop the active mode (radio idle). |
| `status` | Chip presence, current mode, radio config. |
| `regs` | Dump CC1101 registers (confirms SPI wiring via PARTNUM/VERSION). |
| `set dev\|bw\|rate\|mod <val>` | Live-tune the GFSK hypotheses (deviation kHz / RX bandwidth kHz / rate ksps / modulation 0-4). |
| `set margin <dB>` | RSSI margin above the tracked noise floor that counts as a burst. |
| `set invert <on\|off>` / `set code <nrz\|manchester\|diffmanchester>` / `set order <msb\|lsb>` | Line-coding hypotheses for the live bit-slicer. |
| `set cs <on\|off>` | Hardware carrier-sense (GDO2) as an extra, lower-latency burst trigger. |
| `set edges <on\|off>` / `set verbose <on\|off>` | Cut serial volume (raw `E`/`P` lines / heartbeat chatter) on long or unattended runs. |

### Typical discovery session

1. `regs` — confirm the CC1101 answers (non-zero VERSION) → wiring is good.
2. `hunt` — sweeps the config grid and, the instant a burst shows up on any
   channel, freezes there and captures it (raw edges + bit-sliced hex) — this is
   usually the fastest way to get first evidence in one pass instead of doing
   `scan` then `listen` then `capture` separately. `maxBursts 5` limits an
   unattended run.
3. `log` (or `log flash` after a reboot) — review what got captured: per-burst
   freq/RSSI/duration/edge-count and the full byte stream, for offline analysis
   (deviation, symbol rate, wake-up/sync, whitening, FEC).
4. Sweep hypotheses without recapturing: `set dev/bw/rate/mod`, `set code`,
   `set invert`, `set order`, then re-`hunt`/`capture` and compare the `H ..`
   output.

The radio parameters in `config.h` are **hypotheses** (data rate ~9.6 ksps,
deviation ~±15 kHz, wide RX BW for acquisition) — measure and refine them. See
[`REVERSE_ENGINEERING.md`](REVERSE_ENGINEERING.md) for the full phase-by-phase
playbook.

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
