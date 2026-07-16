# Wavenis IQ analysis

Offline Python tools that pick up where the firmware's Phase A discovery
instrument leaves off. Nothing here talks to the ESP32 or CC1101 - it works
on recorded IQ captures (`.cu8` files, the raw 8-bit unsigned interleaved I/Q
format `rtl_433 -S all` writes - see
[`../REVERSE_ENGINEERING.md`](../REVERSE_ENGINEERING.md) SS SDR quick-start).

This automates the analysis steps in `REVERSE_ENGINEERING.md` Phase B instead
of eyeballing captures by hand:

| Blocker | Module | CLI subcommand |
|---|---|---|
| 1 - FHSS hop order/timing | `wavenis_analysis.channelize` + `hop_timing` | `hopmap` |
| B1 - real GFSK parameters | `wavenis_analysis.phy_measure` | `measure` |
| B2 - line coding / bit slicing | `wavenis_analysis.fm_demod` | `demod` |
| 2 - wake-up pattern + sync word | `wavenis_analysis.wakeup_sync` | `wakeup` |

**No `.cu8` captures exist yet** at the time this was written, so there is
nothing to run these against for real. Everything below has instead been
verified against `wavenis_analysis/synth.py`, a synthetic GFSK+FHSS generator
that stands in for a real capture using this project's own `config.h`
hypotheses (9.6 ksym/s, ~15 kHz deviation, a `10` repeating wake-up). See
[Self-test / validation](#self-test--validation) - passing those tests
proves the *pipeline* runs correctly, not that any of it will decode a real
meter's actual (currently unknown) baseband.

## Setup

```bash
cd analysis
python -m venv .venv
.venv/Scripts/pip install -r requirements.txt   # .venv/bin/pip on Linux/macOS
```

## Usage

### `hopmap` - infer FHSS hop order/timing (Blocker 1)

Needs **one long wideband capture** spanning the whole candidate 15-channel
grid (867.569-868.969 MHz) - a stock RTL-SDR's ~2 MHz usable bandwidth easily
covers that 1.4 MHz span in one recording, so this works from a single file
rather than 15 separate per-channel ones. It channelizes the capture into 15
narrowband streams (`channelize.py`), runs burst detection on each
(`burst_detect.py`), then cross-correlates burst timing across channels
(`hop_timing.py`) to report a chronological hop order and dwell-time
statistics - the two things still unknown even with the channel *frequencies*
now candidate-known (`wavenis_868_technical_reference.md` §42).

```bash
.venv/Scripts/python cli.py hopmap capture.cu8 --fs 2400000 --center-freq-hz 868269000
```

### `measure` - real GFSK parameters (B1)

Needs a capture of a single burst, roughly tuned to its own channel (residual
carrier offset is fine - it's reported separately). Estimates deviation,
symbol rate, and occupied bandwidth to replace the `config.h`
`WAVENIS_DEVIATION_KHZ`/`WAVENIS_DATARATE_KSPS`/`WAVENIS_RXBW_KHZ` hypotheses
with measured values.

```bash
.venv/Scripts/python cli.py measure burst.cu8 --fs 2400000
```

The symbol-rate estimator is a fast clock-tone FFT approximation and can lock
onto a harmonic (2x/0.5x) on real signals - cross-check against a spectrogram
(inspectrum/GNU Radio) before trusting it, per `REVERSE_ENGINEERING.md` B1.

### `demod` - FM-discriminate + hard-slice to bytes (B2)

```bash
.venv/Scripts/python cli.py demod burst.cu8 --fs 2400000 --symbol-rate-sps 9600
```

Sweep `--invert` and `--bit-order {msb,lsb}` per B2's "try both polarities and
both bit orders" guidance - none of these are known yet.

### `wakeup` - wake-up period + candidate sync word (Blocker 2)

Best given a capture trimmed to roughly the wake-up region (or at least where
the wake-up dominates the sample count) - diluting it with a lot of payload
data will wash out the repeating-period signal. Finds the strongest
repeating bit period (`wakeup_sync.find_repeating_period`), the point where
that pattern breaks down into framed data
(`wakeup_sync.find_wakeup_end`), and frequent length-N patterns just after it
(`wakeup_sync.search_sync_word`).

```bash
.venv/Scripts/python cli.py wakeup wakeup_capture.cu8 --fs 2400000
```

A sync word only becomes credible once the *same* pattern recurs across
several **different** captures (B3's "Done when" criterion) - run this
per-capture and compare `pattern` fields by hand; one capture alone cannot
tell a real fixed sync word from coincidental payload bits.

## Self-test / validation

```bash
.venv/Scripts/python -m pytest tests -q
```

`tests/test_pipeline.py` builds a synthetic burst with `synth.py`, runs it
through channelization, burst detection, hop-order inference, FM
discrimination, and wake-up-period detection, and asserts each stage
recovers what was actually embedded. This is what stands in for validation
against a real capture until one exists.

## Format notes

- `.cu8`: raw 8-bit unsigned interleaved I/Q, `rtl_433 -S all`'s default
  auto-record format (`iq_io.load_cu8`/`save_cu8`).
- `iq_io.parse_rtl433_filename` best-effort parses rtl_433's
  `gYYYYMMDD_HHMMSS-f<hz>.cu8` naming to recover a capture's start time and
  centre frequency, for lining up separately-recorded files on one timeline.
- `channelize.CHANNEL_FREQS_HZ`/`CHANNEL_FSTART_HZ`/`CHANNEL_STEP_HZ` mirror
  `include/config.h`'s `WAVENIS_SCAN_F*`/`STEP` - if that candidate grid is
  revised on the firmware side, update it here too.
