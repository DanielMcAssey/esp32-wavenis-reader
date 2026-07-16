#pragma once

// ---------------------------------------------------------------------------
//  Hardware + radio configuration - ESP32 + CC1101 Wavenis 868 discovery reader
// ---------------------------------------------------------------------------
//  Credentials (WiFi / MQTT / OTA) and the meter address live in secrets.h so
//  they are kept out of version control. Copy secrets.h.example to secrets.h and
//  fill in your values.
//
//  This is a DISCOVERY-phase firmware. Wavenis (Honeywell/Elster TPR11/7 class)
//  is a proprietary FHSS baseband whose channel plan, wake-up pattern, sync
//  word, line coding, whitening, interleaver, FEC and integrity check are all
//  unknown. See wavenis_868_technical_reference.md for the full analysis. The
//  radio parameters below are STARTING HYPOTHESES to be measured on the bench,
//  not confirmed facts.
// ---------------------------------------------------------------------------

#include "secrets.h"

// --- CC1101 wiring (unchanged from the original ESP32 pinout) ---
//  CC1101 is a 3.3V device - do NOT power it from 5V.
#define CC1101_MOSI 23
#define CC1101_MISO 19
#define CC1101_SCK  18
#define CC1101_CS   5
#define CC1101_GDO0 16
#define CC1101_GDO2 17

// --- External trigger output (Phase A instrumentation) ---
//  Pulsed high for the duration of a detected burst (CAPTURE/HUNT only) so an
//  external SDR/logic analyzer can be triggered/time-aligned with this
//  receiver's own capture (reference doc S58/S66: correlated captures are the
//  highest-value evidence). Pick a free GPIO for your board; default below
//  avoids the CC1101 SPI/GDO pins above.
#define WAVENIS_TRIGGER_PIN 4

// --- Persistent burst log rotation ---
//  /wavenis_log.txt now carries the full per-burst byte stream (see
//  wavenis_radio.cpp), so an unattended multi-hour `hunt` session can grow it
//  without bound. Once it reaches this size the current file is rotated to
//  /wavenis_log.txt.1 (overwriting any older backup) and a fresh log is
//  started, so LittleFS never fills up and the write path never starts
//  failing silently mid-session. `log flash` prints both generations;
//  `log clear` removes both.
#define WAVENIS_LOG_MAX_BYTES 131072UL  // 128KB per generation

// ---------------------------------------------------------------------------
//  Wavenis radio hypotheses (reference §39-§40, §44, §64)
// ---------------------------------------------------------------------------
//  868 MHz FHSS, GFSK, "9600 baud". Deviation/bandwidth are engineering
//  estimates from a secondary "50 kHz bandwidth" claim + Carson's rule. Use a
//  WIDE receive bandwidth for acquisition (do NOT narrow the receiver from
//  these guesses - measure real deviation/occupied BW first).
#define WAVENIS_DATARATE_KSPS 9.6f    // symbol rate hypothesis (ksym/s)
#define WAVENIS_DEVIATION_KHZ 15.0f   // FSK deviation hypothesis (+/- kHz)
#define WAVENIS_RXBW_KHZ      203.0f  // wide RX filter for acquisition (kHz)
//  Modulation passed to CC1101 setModulation(): 0=2-FSK, 1=GFSK, 2=ASK/OOK,
//  3=4-FSK, 4=MSK. Wavenis is GFSK; 2-FSK is a useful fallback for raw slicing.
#define WAVENIS_MODULATION 1          // GFSK
//  RSSI margin (dB) above the tracked noise floor that counts as a burst.
//  Tunable at runtime with `set margin <dB>`; this is just the boot default.
#define WAVENIS_BURST_MARGIN_DB 8
//  CC1101 crystal frequency, used only to convert the FREQEST status register
//  into an approximate Hz offset at burst end (channel-centring aid). Most
//  868 MHz CC1101 breakout boards use a 26 MHz TCXO - verify against your
//  specific module if the printed offsets look implausible.
#define WAVENIS_XTAL_HZ 26000000UL

// ---------------------------------------------------------------------------
//  Scan grid - the search space for the unknown 15-channel FHSS plan (Blocker 1)
// ---------------------------------------------------------------------------
//  Candidate 15-channel table (bench-observed burst frequencies, evenly spaced
//  100 kHz apart 867.569-868.969 MHz) - NOT independently confirmed against a
//  reference WavePort, so treat these bounds as the current best hypothesis,
//  not fact. Widen/narrow/shift FSTART..FEND and STEP from the serial console
//  (`scan <fStart> <fEnd> <step>` / `hunt <fStart> <fEnd> <step>`) if evidence
//  later suggests this grid is wrong (e.g. bursts consistently land at its
//  edges rather than centred on a channel).
//    ch 0: 867.569  ch 1: 867.669  ch 2: 867.769  ch 3: 867.869  ch 4: 867.969
//    ch 5: 868.069  ch 6: 868.169  ch 7: 868.269  ch 8: 868.369  ch 9: 868.469
//    ch10: 868.569  ch11: 868.669  ch12: 868.769  ch13: 868.869  ch14: 868.969
#define WAVENIS_SCAN_FSTART_MHZ 867.569f
#define WAVENIS_SCAN_FEND_MHZ   868.969f
#define WAVENIS_SCAN_STEP_KHZ   100.0f
//  Default "park" frequency for listen/capture: the middle candidate channel
//  (ch7) until a specific channel is confirmed to carry traffic.
#define WAVENIS_DEFAULT_FREQ_MHZ 868.269f

// ---------------------------------------------------------------------------
//  Six-byte Wavenis radio address layout (reference §7-§8) - for Phase B/C
// ---------------------------------------------------------------------------
//  48-bit address, e.g. hex 41 16 06 60 00 01:
//      bits 47..40  test-bench identifier    (8 bits)
//      bits 39..32  product identifier       (8 bits)
//      bits 31..24  year of production        (8 bits)
//      bits 23..20  Wavenis physical layer    (4 bits)
//      bits 19..0   product serial number    (20 bits)
//  Passive discovery (Phase A) does not filter on address; WAVENIS_ADDRESS in
//  secrets.h is reserved for active polling / filtering in a later phase.

// --- MQTT topics (diagnostics only in this phase) ---
#define MQTT_CLIENT_ID   "wavenis-reader"
#define MQTT_DIAG_TOPIC  "wavenis/reader/diag"    // scan/burst summaries (JSON)
#define MQTT_AVAIL_TOPIC "wavenis/reader/status"  // online/offline (retained/LWT)

// --- Home Assistant device (groups diagnostic entities under one device) ---
#define HA_DEVICE_ID    "wavenis_reader"
#define HA_DEVICE_NAME  "Wavenis Reader"
#define HA_MANUFACTURER "Honeywell/Elster"
#define HA_MODEL        "TPR11/7 (Wavenis 868)"

// --- OTA (over-the-air firmware updates) ---
//  Hostname the device advertises for OTA / mDNS. OTA_PASSWORD lives in
//  secrets.h. Flash wirelessly with:  pio run -e ota -t upload --upload-port <ip|host>
#define OTA_HOSTNAME "wavenis-reader"

// --- Resilience / reconnection (kept off the timing-sensitive radio path) ---
//  How often (ms) to run the connectivity maintenance check.
#define NET_CHECK_INTERVAL_MS 2000UL
//  If WiFi has been down this long (ms), force a fresh WiFi.begin() in case the
//  core's auto-reconnect gave up (e.g. AP was offline for a while).
#define WIFI_REBEGIN_MS 20000UL
//  Minimum gap (ms) between MQTT (re)connection attempts, so a down broker
//  doesn't get hammered and the radio loop isn't stalled every iteration.
#define MQTT_RETRY_INTERVAL_MS 10000UL
//  Max seconds a single MQTT socket operation may block. Kept short so the
//  radio loop is never stalled for long when the broker is unreachable.
#define MQTT_SOCKET_TIMEOUT_S 2
//  MQTT keepalive (seconds).
#define MQTT_KEEPALIVE_S 15
