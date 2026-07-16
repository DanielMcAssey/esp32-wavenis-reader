# Wavenis 868 Reverse-Engineering Guide

A phase-by-phase playbook for going from "we have an ESP32 + CC1101 and a Wavenis
water meter" to "we can decode its telegrams." It says, for each phase, **what you
need**, **what to do**, **how to know you're done**, and **what we're assuming**.

This is the *how-to* companion to
[`wavenis_868_technical_reference.md`](wavenis_868_technical_reference.md) (the
*what-is-known* reference). Section numbers like `§45` point into that document.

## How to read this guide

- **Assumptions are allowed but must be labelled.** Anything not confirmed by a
  primary source is written as **[ASSUMPTION]** with the reasoning, so it can be
  tested and thrown away if wrong. A running list is in
  [§ Assumptions register](#assumptions-register) at the end.
- Confidence markers mirror the reference doc: **Confirmed**, **Strong inference**,
  **Profile-specific**, **Secondary claim**, **Unknown**.
- The three phases match the firmware's staged plan: **A) Discovery →
  B) Baseband → C) Reader.** Do not skip ahead — each phase produces the evidence
  the next one consumes.

## The one-paragraph situation

The meter application layer (commands, addressing, counter format) is *substantially
known* (reference §26–§37). The **proprietary radio baseband is not**: the 868 MHz
FHSS channel plan, wake-up pattern, sync word, line coding, whitening, interleaver,
FEC, radio-frame layout and integrity check are all unknown (reference §42–§56). A
WavePort/WaveCard hides all of that. So reverse-engineering here is **90% a radio/DSP
problem, 10% a protocol problem.** This guide is mostly about recovering the baseband.

## Equipment

| Item | Role | Priority |
|---|---|---|
| ESP32 + CC1101 (this firmware) | On-site narrowband scan + raw capture | Have it |
| **Wideband SDR** (RTL-SDR, HackRF, etc.) | See all 15 FHSS channels at once; measure deviation/rate; record IQ | **Strongly recommended** (reference §58) |
| A real 868 MHz **WaveCard/WavePort** | Generate *known-plaintext* transmissions; test mode as a reference tone source | Highest-value artefact (reference §59, §66) |
| The meter itself, accessible | Trigger/observe transmissions; correlate readings with real water usage | Required |

> **[ASSUMPTION]** The CC1101 alone can carry the project. In reality its
> single-channel narrowband nature makes catching FHSS bursts a matter of dwell
> luck; the reference (§58, §65 Blocker 1) recommends an SDR for the hard parts.
> Treat the CC1101 as the *on-site capture* half and an SDR as the *analysis* half.

## SDR quick-start: rtl_433

[`rtl_433`](https://github.com/merbanan/rtl_433) is the fastest path to the SDR
half of this project if you have an RTL-SDR (or another SDR it supports). Wavenis
is **not** one of its built-in decoders — it's a GFSK meter protocol, not one of
the OOK sensor protocols in its decode table — so the useful pieces here are its
**generic pulse analyzer** and **raw IQ auto-recorder**, not its decoded output.
Install: `apt install rtl-433` (Debian/Ubuntu), `brew install rtl_433` (macOS), or
build from source per the project README (Windows).

**See what's actually on the band, no decoder needed:**

```bash
rtl_433 -f 868.3M -s 1024k -R 0 -A
```

- `-f 868.3M` centres on the candidate 15-channel grid (§42, 867.569–868.969 MHz).
  A stock RTL-SDR's ~2 MHz of usable bandwidth easily covers that whole 1.4 MHz
  span in **one** capture — the "see all 15 channels at once" advantage the CC1101
  can't match (§58).
- `-R 0` disables every built-in protocol decoder (none apply to Wavenis) so
  rtl_433 only does pulse detection/analysis — quieter output, less wasted CPU.
- `-A` is the pulse analyzer: for every detected burst it prints a modulation
  guess (OOK vs FSK), pulse/gap widths, and an FSK deviation estimate — a fast
  sanity check against the `config.h` deviation/rate hypotheses (§39–§40) without
  writing any decode code yet.

**Auto-record every burst as raw IQ (feeds A1/A3's capture library):**

```bash
rtl_433 -f 868.3M -s 1024k -R 0 -S all -M time:iso -M level
```

- `-S all` saves a timestamped `.cu8` IQ file every time a pulse train crosses
  squelch — a hands-off way to build the "library of raw captures, ideally
  *repeated identical transmissions*" the Phase A exit criteria wants (§59.4),
  without babysitting a terminal for hours.
- `-M time:iso -M level` timestamps and RSSI-tags each detection in the console
  log. Run this **at the same time** as the ESP32's `hunt` (or wire a shared
  trigger to `WAVENIS_TRIGGER_PIN`, see A3) so a burst appearing in both logs at
  the same wall-clock time can be matched up and cross-checked.

**Replay a saved capture offline** (no hardware needed, e.g. to re-check after
tuning analysis settings):

```bash
rtl_433 -r gYYYYMMDD_HHMMSS-f868300000.CS16.cu8 -R 0 -A
```

**Feeding IQ into Phase B:** `.cu8` files are raw 8-bit unsigned I/Q pairs — load
them into GNU Radio, Python (`numpy.fromfile(path, dtype=np.uint8)`, then subtract
127.5 and pair into complex samples), or a spectrogram viewer like `inspectrum` to
do the actual deviation/symbol-rate/BT measurement B1 needs. `rtl_433 -A`'s
printed estimates are a fast sanity check, not a substitute for that offline
measurement.

---

# Phase A — Passive discovery

**Goal:** find out *whether, where, when and how* the meter transmits, and record
raw symbols. No decoding yet. Output: burst maps, timing measurements, and raw
edge/IQ captures for Phase B.

Everything in Phase A is **passive receive only** — no transmission, no risk to the
meter or the band.

### A0. Bench bring-up

**Need:** firmware flashed, `pio device monitor` open, 868 MHz antenna on the CC1101.

**Do:**
1. `regs` — confirm the CC1101 answers (non-zero `VERSION`, typically `0x14`). A
   zero/`0xFF` version means SPI wiring is wrong (usually CS/GDO pins).
2. `status` — confirm the starting radio hypotheses loaded from `config.h`.

**Done when:** the chip is present and the console responds.

### A1. Find the channels (attacks Blocker 1: the FHSS plan)

**Need:** the meter powered and, ideally, something that makes it transmit (see
[§ Making the meter talk](#making-the-meter-talk)).

**Do:**
1. `scan` — sweeps the `config.h` grid, prints a per-channel noise floor every 5 s
   and flags `[burst]` events when a channel rises `BURST_MARGIN_DB` above its floor.
2. Prefer `hunt` over plain `scan` once you're past the very first "is anything here
   at all" check: it sweeps the same grid but freezes and starts a raw capture the
   instant a burst is detected (see A3), so one session gets you the channel *and*
   the raw symbols in one pass instead of two.
3. Widen if nothing appears: `scan 868.0 870.0 50` (the whole SRD band incl. the
   869.4–869.65 MHz 500 mW sub-band). Run for hours; `log flash` survives a reboot,
   so an unattended multi-hour `hunt`/`scan` session isn't wasted if you're not
   watching.
4. With an **SDR** in parallel, record IQ across the band — one capture shows *all*
   channels a burst hops across, which the CC1101 cannot. `rtl_433 -A` (see
   [§ SDR quick-start: rtl_433](#sdr-quick-start-rtl_433)) is the fastest way to
   confirm energy in the band without writing any capture code first.

**Measure / record:** which centre frequencies show bursts, and roughly how many
distinct channels appear.

> **[ASSUMPTION]** There are 15 channels (Confirmed for the product family, §4).
> **Candidate table found** (own bench measurement, reference §42): a uniform
> 100 kHz grid, 867.569–868.969 MHz — this is now the `config.h` default `scan`/
> `hunt` grid, but it's still Secondary-claim confidence (not cross-checked against
> a reference WavePort). If bursts start landing consistently at the edges of a
> channel rather than centred on it, check the `freqErr` value printed at burst end
> (`wavenis_radio.cpp`, FREQEST-based) before assuming the table itself is wrong.

**Done when:** you have a list of frequencies where the meter reliably shows RF
energy — done for the candidate table above; the remaining gap here is *hop order/
timing*, not the frequencies themselves.

### A2. Characterise burst timing and shape

**Need:** at least one channel from A1.

**Do:**
1. `listen <freqMHz>` on a hot channel — streams the RSSI envelope (`R <t_ms> <rssi>`
   lines) and brackets each burst with start/end + duration.
2. Look for the signatures the host protocol predicts (§10, §11, §58.2):
   - a ~**1.1 s** repetitive **long wake-up** region;
   - a shorter data burst right after;
   - possibly a short (~**50 ms**) wake-up before a response;
   - a response within ~2 s of a request.

**Measure:** burst durations, gaps, repetition period, and whether energy jumps
between channels (needs the SDR, or several CC1101 runs on different channels).

`hunt` also records duration/edge-count per burst in its log (see A3/`log`), so if
you ran `hunt` for A1 you may already have enough timing data here without a
separate `listen` pass — treat `listen` as the tool for eyeballing envelope *shape*
live, and `log`/`log flash` as the tool for reviewing timing across many bursts
after the fact.

> **[ASSUMPTION]** The 1.1 s long / 50 ms short wake-up durations (Confirmed for the
> WavePort host, §10) apply to *this* endpoint's over-the-air behaviour. Likely, but
> the meter's autonomous transmissions may differ from host-initiated exchanges.

**Done when:** you can predict when a burst will occur and describe its envelope.

### A3. Capture raw symbols

**Need:** a channel + a rough idea of when bursts happen.

**Do:**
1. `capture <freqMHz> [maxBursts]` — puts the CC1101 in async raw mode and dumps
   GDO0 edge timings as `E <dt_us> <level>` lines (microseconds since the previous
   edge + the new pin level), plus `P ..` lines replaying the pre-trigger ring (the
   edges just before detection latency caught the burst — recovers the true onset,
   which is exactly where a wake-up pattern needs to be found). `maxBursts>0`
   auto-stops the session after that many bursts instead of running forever.
2. Or use `hunt [fStart fEnd step] [maxBursts]` to fold A1+A3 into one session: it
   sweeps like `scan` but freezes and captures like `capture` the instant a burst
   is detected on *any* channel, then resumes sweeping — the only way to reliably
   catch a burst without already knowing which of the 15 channels it lands on
   (the FHSS hop plan is still unknown, §43).
3. Live bit-slicer: both modes also print `H <hex...>` lines — bytes reconstructed
   at the current rate/line-code/bit-order hypothesis. Sweep hypotheses **live**
   without recapturing: `set dev <kHz>`, `set bw <kHz>`, `set rate <ksps>`,
   `set mod <0..4>` (2-FSK vs GFSK), `set code <nrz|manchester|diffmanchester>`,
   `set invert <on|off>`, `set order <msb|lsb>`. Widen `bw` first for acquisition —
   do **not** narrow the receiver from guesses (§40, §44). `set margin <dB>` tunes
   how far above the noise floor counts as a burst if detection is too eager/lazy;
   `set cs <on|off>` toggles the CC1101's hardware carrier-sense (GDO2) as a
   lower-latency extra trigger alongside the RSSI gate.
4. `log` (RAM, this session) / `log flash` (LittleFS, survives reboot) print every
   captured burst's freq/RSSI/duration/edge-count **and its full bit-sliced byte
   stream** — not just a live-scroll preview, so a long unattended `hunt` still
   leaves evidence behind even if nobody was watching. `log clear` erases the
   flash copy. `set edges <on|off>` cuts live `E`/`P` serial volume if you only
   need the `log` summary, not the raw stream, for a given run.
5. If you have a companion SDR/logic analyzer, wire it to `WAVENIS_TRIGGER_PIN`
   (`config.h`) — it's pulsed high for the exact duration of every detected burst
   in `capture`/`hunt`, so the two captures can be time-aligned after the fact.
6. Best case: capture the **same** event with the **SDR** as IQ, which preserves
   soft information (deviation, exact timing) the CC1101's hard slicer throws away.
   `rtl_433 -S all` ([§ SDR quick-start: rtl_433](#sdr-quick-start-rtl_433)) auto-saves
   a `.cu8` file per burst, unattended.

> **[ASSUMPTION]** The CC1101's async slicer recovers usable symbols without knowing
> the true deviation/rate. It may not — the discriminator polarity, AFC and slicing
> threshold are Unknown (§44). If edges look like noise, trust the SDR IQ over the
> CC1101 slice and come back to the CC1101 once parameters are measured.

**Done when:** you have repeatable raw captures (edge streams and/or IQ) of the same
burst type, ideally across channels and repeated identical events.

**Phase A exit criteria:** a documented channel list, burst timing, and a library of
raw captures — including, ideally, *repeated identical transmissions* (§59.4) which
are gold for isolating fixed vs varying fields. The `log flash` burst log is a
ready-made copy of this library (freq/RSSI/duration/edges + full byte stream per
burst) — pull it (`log flash`) before moving to Phase B so nothing is lost when the
board resets.

---

# Phase B — Baseband reconstruction (offline)

**Goal:** turn raw symbols into validated application payload bytes. This is done
**offline** (Python/GNU Radio on the captures), not on the ESP32 — iteration speed
matters and you need to try many orderings. Port to firmware only after it works
(§62).

Work the pipeline in order, but expect to loop back. The true order of
dewhiten/deinterleave/FEC is Unknown (§60), so **preserve every intermediate
bitstream** so all orderings can be tested.

### B1. Measure the real GFSK parameters

**Need:** IQ captures (SDR) from A3 — `.cu8` files from `rtl_433 -S all`
([§ SDR quick-start: rtl_433](#sdr-quick-start-rtl_433)) or equivalent; CC1101 edge
streams as a cross-check.

**Do:** from IQ, measure carrier offset, **FSK deviation** (tone separation / 2),
**symbol rate** (shortest consistent symbol period), occupied bandwidth, and BT if
resolvable. Replace the `config.h` hypotheses with measured values.

> **[ASSUMPTION]** ≈9.6 ksym/s, ≈±15 kHz deviation, ≈50 kHz occupied BW (§39–§40,
> §64). "9600 baud" may be the coded or uncoded rate (§5.1) — measure, don't assume.

**Done when:** a demodulator with the measured settings produces a clean, stable
symbol stream.

### B2. Line coding and bit slicing

**Do:** decide NRZ vs Manchester/differential; check for data inversion; fix bit
order within bytes; find the symbol→tone mapping. Produce a clean hard-bit stream
(and keep soft bits from IQ for FEC later).

> **[ASSUMPTION]** Application values being MSB-first (§30) does **not** imply the
> radio emits bits MSB-first (§47). Try both polarities and both bit orders.

**Done when:** repeated identical transmissions yield *identical* bit streams after
this stage (a strong correctness signal).

### B3. Wake-up + sync detection (attacks Blocker 2)

**Do:** in the long-burst region, identify the repeating **wake-up** symbol pattern
(the ~1.1 s preamble, §45) and the fixed **sync word** that follows it and marks the
start of framed data (§46). Use the wake-up→data transition seen in A2.

> **[ASSUMPTION]** The wake-up is a simple repeating pattern (e.g. `1010…` or a
> repeated byte) and is followed by a single fixed sync word shared by request/
> response (§45–§46). All Unknown — long vs short wake-up may differ only in
> duration, and sync may depend on PHY config.

**Done when:** you can reliably find packet boundaries by correlating on a candidate
sync word across many captures.

### B4. Dewhitening

**Do:** if payloads look high-entropy with no visible structure, suspect an LFSR
whitener. Search common polynomials/seeds; test whether XOR-ing a candidate PN
sequence makes known bytes (address, command) appear (§48).

> **[ASSUMPTION]** Whitening, if present, is a standard LFSR with a fixed or
> address/channel/frame-seeded init (§48). Also possible: no whitening at all. A
> whitened frame will *not* show the meter address in the clear (§48) — so absence of
> the known address is evidence *for* whitening, not against the capture.

**Done when:** dewhitened frames begin to show recognisable, stable structure.

### B5. Deinterleaving

**Do:** if FEC syndromes (B6) fail everywhere, suspect an interleaver ahead of it.
Try block/matrix permutations; header and payload may interleave differently (§49).

> **[ASSUMPTION]** Interleaving exists (Confirmed at feature level, §6/§49) and is a
> block interleaver applied before FEC. Dimensions and permutation are Unknown.

**Done when:** deinterleaved blocks produce a sharp rise in valid FEC syndromes.

### B6. FEC decoding

**Do:** test the secondary **BCH(31,21)** claim (§39): try both bit polarities, all
31-bit alignments, bit reversal, candidate generator polynomials; watch for a sharp
increase in valid syndromes at one alignment (§39.1). Use soft bits from IQ if hard
decoding stalls.

> **[ASSUMPTION]** FEC is **BCH(31,21)** (Secondary claim only, §39/§50). FEC of
> *some* kind is Confirmed (§6). Generator polynomial, systematic vs not,
> shortening/puncturing, and whether header/payload use different codes are all
> Unknown — BCH(31,21) is a *high-value hypothesis to test first*, not a fact.

**Done when:** a consistent code + alignment corrects errors and yields repeatable
information bits.

### B7. Radio MAC frame + integrity

**Do:** parse the now-clean frame into fields — frame/exchange type, source/dest
address, length, sequence, relay info, payload, integrity (§51). Find the integrity
rule: test the known host CRC (reflected, poly `0x8408`, init 0, §20) and other
CRC-8/16/32 variants over candidate field ranges (§52).

> **[ASSUMPTION]** The 6-byte address (§7–§8) appears in the radio frame in a
> recognisable position, and the radio integrity check is a CRC-16 — plausibly the
> same `0x8408` CRC as the host link (§20), but this is **explicitly not** stated to
> be the radio check (§52). Could equally be a different CRC or a FEC-parity + CRC
> combination.

**Done when:** frames validate against a *repeatable* integrity rule and carry the
correct 6-byte meter address — i.e. no per-packet manual fudging (§61 criterion 11).

**Phase B exit criteria:** raw symbols → validated application payload bytes,
satisfying the multi-check validation list in §61 (repeatable sync, stable length
rule, valid integrity, valid FEC, correct address, known app command byte). Only then
is the payload trustworthy.

> **On AES (§38):** do **not** assume encryption. First attempt decode without a key.
> Only entertain AES if, after *correct* demod + sync + FEC + integrity, payloads are
> still high-entropy (§38). **[ASSUMPTION]** the target does not encrypt normal
> readings — supported by the absence of any Wavenis key in configuration docs, but
> not proven.

---

# Phase C — Application layer + reader firmware

**Goal:** interpret the validated payload as a meter reading and publish it. The
application layer is the *known* part, so this phase is comparatively quick once
Phase B lands.

### C1. Parse the application payload

**Need:** validated payloads from Phase B; ideally a reading you can cross-check
against the mechanical meter.

**Do:** identify the profile and the current-reading layout. The response command
`0x81` for request `0x01` is strongly supported across profiles (§27–§29, §56), but
where the 4-byte counter sits differs:
- Legacy WaveFlow: `0x81` + 2 status bytes + 4-byte counter, MSB-first (§30).
- Elster AMCO RTM: `0x81` + 23-byte generic header + 4-byte reading(s) (§31).

Correlate the raw counter with the real meter and the configured pulse value before
trusting units (§30, §56). Preserve unknown status/alarm bytes rather than dropping
them (§37).

> **[ASSUMPTION]** The TPR11/7 uses `0x01→0x81` with a 4-byte MSB-first counter and
> *some* header. Which header (WaveFlow 2-byte vs RTM 23-byte), the scaling/pulse
> factor, sentinel values (e.g. `0x7FFFFFFF`, §31) and exact alarm-bit layout are
> Unknown for this exact endpoint (§56) — resolve them against a real capture +
> mechanical reading.

**Do (implement):** fill in `src/wavenis_decoder.{h,cpp}` — `wavenisDecode()` and the
`WavenisReading` type are already stubbed for exactly this.

### C2. Port the baseband to the ESP32

**Do:** move the *validated* Phase B pipeline into firmware (§62): configure the
CC1101 with measured GFSK settings, receive in raw/async mode, and do sync /
deinterleave / FEC / MAC / integrity in software on the MCU — reusing
`src/wavenis_radio.{h,cpp}`'s capture path as the front end. Keep it off the blocking
path (the `loop()` non-blocking rule still applies).

> **[ASSUMPTION]** The ESP32 has the headroom to do sync + FEC in software at the
> real symbol rate. Likely at ~9.6 ksym/s, but if FEC is heavy, buffer bursts (as the
> capture ring buffer already does) and decode between bursts rather than in real time.

### C3. Publish readings

**Do:** feed decoded `WavenisReading`s into the existing MQTT/HA path. The device
discovery + diagnostics plumbing in `src/main.cpp` (`addSensor`, `publishDiscovery`,
`publishDiag`) is reusable — swap the diagnostic sensors for real meter entities
(total volume, alarms, battery) and add a `publishReading()` alongside `publishDiag()`.

**Phase C exit criteria:** a decoded reading that is monotonic/physically plausible,
tracks real water usage, decodes consistently across channels, and needs no manual
per-packet tweaking (§61) — published to Home Assistant.

---

# Cross-cutting topics

## Making the meter talk

A passive receiver only works if something transmits (§57). Possible triggers, in
rough order of "no extra kit needed" (§16.1, §57):
- **Periodic autonomous transmission** ("pseudo bubble-up", §16) — just wait and
  watch; may be minutes to a day apart, or not enabled at all.
- **Alarms** (low battery, tamper, backflow, §15/§37) — hard to induce safely.
- **An official utility reader / gateway** passing by and polling — opportunistic.
- **Your own WavePort** issuing a `0x01` read (§59.1) — the controllable, repeatable
  option, and the source of *known plaintext*.

> **[ASSUMPTION]** The meter transmits *something* observable without active polling.
> If hours of `scan` show nothing, the deployment may be poll-only (§16.1), and a
> reference WavePort becomes necessary rather than optional.

## Known-plaintext leverage (§26, §59)

The most powerful shortcut is a transmission whose bytes you already know:
- Current-value exchange: request `0x01` → response `0x81 …` (§59.1).
- Webdyn parameter read: request `10 01 20 01` → response `90 01 20 01 06` (§26, §59.2).
- Type/firmware: `20→A0`, `28→A8` (§59.3).

Capture these (via a WavePort) *and* the RF simultaneously, then work backwards: the
known bytes let you distinguish payload from whitening/FEC/framing and find where
fields land (§59.4). Repeated identical requests reveal which bits are fixed vs
sequence counters vs channel-dependent whitening.

## Validation discipline (§61)

Never declare success on a plausible-looking counter alone. Require multiple
independent checks: repeatable sync, stable length rule, valid integrity, valid FEC
syndromes, correct 6-byte address, known command byte (`0x81`/`0x83`), a
monotonic/physically-plausible index, consistency across channels and repeats, and
**no dependence on hand-picked per-packet offsets.**

## Active transmission safety (§63)

Only relevant if/when you move beyond passive receive (e.g. to poll the meter). Then:
read-only application commands only, low duty cycle, controlled RF power, strict retry
limits, and ideally a reference WavePort before any self-generated frames. Malformed
wake-ups/polling can drain the meter battery, interfere with authorised collection, or
(if a write command is accidentally accepted) change endpoint state. **Do not attempt
active TX until passive decode is stable** (§62 step 7).

## Legal / regulatory

868 MHz is a licence-exempt SRD band with **duty-cycle and power limits** that vary by
sub-band and region. Passive receive is unrestricted; any transmission (Phase C active
reading) must respect local limits. Confirm the rules for your region before
transmitting.

---

# Assumptions register

Consolidated for quick review — each is a hypothesis to confirm or discard, not a
fact. Full context is at the inline **[ASSUMPTION]** tags above.

| # | Phase | Assumption | If wrong… |
|---|---|---|---|
| 1 | A | CC1101 alone suffices; SDR is optional | Catching/decoding FHSS needs an SDR (§58) |
| 2 | A1 | 15 channels, 867.569–868.969 MHz, 100 kHz spacing (candidate table, §42) | Widen/shift the scan band; check `freqErr` for a systematic offset |
| 3 | A1 | Hop order/dwell timing unknown even though centre frequencies are candidate-known | `hunt` catches bursts without needing this; still blocks reconstructing one exchange across hops |
| 4 | A2 | 1.1 s / 50 ms wake-up applies over-the-air | Re-measure autonomous burst timing |
| 5 | A3 | CC1101 async slicer recovers usable symbols | Rely on SDR IQ instead |
| 6 | B1 | ≈9.6 ksym/s, ±15 kHz dev, 50 kHz BW | Use measured values |
| 7 | B2 | Radio bit order/polarity ≠ known app MSB-first | Try all combinations |
| 8 | B3 | Simple repeating wake-up + single fixed sync word | Search richer patterns / per-mode sync |
| 9 | B4 | Standard LFSR whitening (or none) | Try other seeds / no-whitening path |
| 10 | B5 | Block interleaver before FEC | Try other dimensions / no interleave |
| 11 | B6 | FEC = BCH(31,21) | Test other codes; FEC itself is confirmed |
| 12 | B7 | 6-byte address visible; integrity = CRC-16 (maybe `0x8408`) | Test other CRCs / FEC-parity schemes |
| 13 | B | No AES on normal readings | Introduce AES only after clean demod still looks random (§38) |
| 14 | C1 | `0x01→0x81`, 4-byte MSB-first counter, some header | Resolve profile vs real meter reading |
| 15 | C2 | ESP32 can run sync+FEC at symbol rate | Buffer bursts and decode between them |
| 16 | Cross | Meter transmits something observable passively | A reference WavePort becomes required |

---

## Quick reference — firmware commands used here

| Command | Phase | Use |
|---|---|---|
| `regs` / `status` | A0 | Confirm chip + config |
| `scan [fStart fEnd step]` | A1 | Find channels / bursts |
| `hunt [fStart fEnd step] [maxBursts]` | A1/A3 | Scan + capture fused — catches a burst without knowing which channel it's on |
| `listen <freqMHz>` | A2 | Burst timing / envelope |
| `capture <freqMHz> [maxBursts]` | A3 | Raw GDO0 edge capture (`E`/`P` lines) + live bit-sliced hex (`H` lines) |
| `log` / `log flash` / `log clear` | A3 | Review/persist per-burst freq/RSSI/duration/edges + full byte stream |
| `set dev\|bw\|rate\|mod <val>` | A3/B1 | Sweep GFSK demod hypotheses |
| `set code <nrz\|manchester\|diffmanchester>` / `set invert` / `set order <msb\|lsb>` | A3/B2 | Sweep line-coding hypotheses live |
| `set margin <dB>` / `set cs <on\|off>` | A3 | Tune burst detection sensitivity/latency |
| `set edges <on\|off>` / `set verbose <on\|off>` | A3 | Cut serial volume on long/unattended runs |
| `stop` | any | Return radio to idle |

See [`README.md`](README.md) for the full console and wiring, and
[`wavenis_868_technical_reference.md`](wavenis_868_technical_reference.md) for the
underlying evidence.
