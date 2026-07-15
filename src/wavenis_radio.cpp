#include "wavenis_radio.h"

#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <LittleFS.h>

#include "config.h"

// ---------------------------------------------------------------------------
//  Tuning constants for the discovery modes.
// ---------------------------------------------------------------------------
static constexpr uint32_t SCAN_DWELL_US     = 4000;   // per-channel AGC settle + read
static constexpr uint32_t SCAN_REPORT_MS    = 5000;   // noise-floor table cadence
static constexpr uint32_t LISTEN_SAMPLE_US  = 2000;   // RSSI sampling period (listen)
static constexpr uint32_t CAPTURE_RSSI_US   = 1000;   // RSSI sampling period (capture/hunt gate)
static constexpr uint32_t HEARTBEAT_MS      = 3000;   // idle heartbeat (listen/capture)
static constexpr int      FLOOR_INIT_DBM    = 10;     // impossibly high; first read sets it

// ---------------------------------------------------------------------------
//  Async raw-capture edge buffer (filled by GPIO ISR, drained in poll()).
//
//  Portability note: the ESP32 RMT peripheral would give hardware-timed pulse
//  widths, but its Arduino API differs across core versions. A GPIO-interrupt
//  timestamp ring buffer is portable and more than adequate at ~9.6 kbaud;
//  moving to RMT is a later hardware-timing upgrade.
//
//  Shared between CAPTURE and HUNT, both attached for the whole mode (not
//  just while frozen on a burst) via attachEdgeIsr()/detachEdgeIsr(), so the
//  pre-trigger ring below is actually stocked before a burst is detected.
// ---------------------------------------------------------------------------
static constexpr size_t CAP_N = 4096;      // ~0.4 s of continuous toggling
static volatile uint32_t capTs_[CAP_N];    // micros() at each edge
static volatile uint8_t  capLv_[CAP_N];    // pin level after the edge
static volatile size_t   capHead_ = 0;     // written by ISR
static size_t            capTail_ = 0;     // read by poll()
static volatile bool     capOverflow_ = false;

static void IRAM_ATTR captureIsr() {
  size_t next = (capHead_ + 1) % CAP_N;
  if (next == capTail_) {
    capOverflow_ = true;
    return;                                // buffer full; drop until drained
  }
  capTs_[capHead_] = micros();
  capLv_[capHead_] = (uint8_t)digitalRead(CC1101_GDO0);
  capHead_ = next;
}

// ---------------------------------------------------------------------------
//  Hardware carrier-sense (GDO2). CC1101 IOCFG2=0x0E drives GDO2 high while
//  its internal AGC-based carrier-sense condition holds - lower latency and
//  jitter than polling RSSI over SPI on a timer. Used as an extra (OR'd)
//  burst-start trigger by pollCapture()/pollHunt(); the RSSI+margin check
//  remains authoritative for burst END (hysteresis already tuned there).
// ---------------------------------------------------------------------------
static volatile bool csAsserted_ = false;

static void IRAM_ATTR carrierSenseIsr() {
  csAsserted_ = true;
}

WavenisRadio radio;

// ---------------------------------------------------------------------------

bool WavenisRadio::begin() {
  deviationKHz_  = WAVENIS_DEVIATION_KHZ;
  rxBwKHz_       = WAVENIS_RXBW_KHZ;
  dataRateKsps_  = WAVENIS_DATARATE_KSPS;
  modulation_    = WAVENIS_MODULATION;
  burstMarginDb_ = WAVENIS_BURST_MARGIN_DB;

  ELECHOUSE_cc1101.setSpiPin(CC1101_SCK, CC1101_MISO, CC1101_MOSI, CC1101_CS);
  ELECHOUSE_cc1101.setGDO(CC1101_GDO0, CC1101_GDO2);
  ELECHOUSE_cc1101.Init();

  present_ = ELECHOUSE_cc1101.getCC1101();
  pinMode(CC1101_GDO0, INPUT);
  pinMode(CC1101_GDO2, INPUT);
  pinMode(WAVENIS_TRIGGER_PIN, OUTPUT);
  digitalWrite(WAVENIS_TRIGGER_PIN, LOW);
  applyBaseConfig();
  ELECHOUSE_cc1101.setSidle();
  attachCarrierSenseIsr();

  flashLogEnabled_ = LittleFS.begin(true);
  if (!flashLogEnabled_) {
    Serial.println("[flash] LittleFS mount failed - persistent burst log disabled");
  }

  return present_;
}

void WavenisRadio::applyBaseConfig() {
  // Raw GFSK front-end: no packet handling, no sync/preamble gating, GDO0 emits
  // the async sliced data stream. RSSI is readable in RX for scan/listen.
  ELECHOUSE_cc1101.setCCMode(0);                 // async serial-friendly GDO config
  ELECHOUSE_cc1101.setModulation(modulation_);
  ELECHOUSE_cc1101.setDeviation(deviationKHz_);
  ELECHOUSE_cc1101.setRxBW(rxBwKHz_);
  ELECHOUSE_cc1101.setDRate(dataRateKsps_);
  ELECHOUSE_cc1101.setSyncMode(0);               // accept anything (no sync word)
  ELECHOUSE_cc1101.SpiWriteReg(CC1101_IOCFG0, 0x0D);   // GDO0 = async serial data out
  ELECHOUSE_cc1101.SpiWriteReg(CC1101_IOCFG2, 0x0E);   // GDO2 = carrier sense (burst-onset accelerant)
  ELECHOUSE_cc1101.SpiWriteReg(CC1101_PKTCTRL0, 0x30); // async serial, no CRC/whitening
}

void WavenisRadio::tune(float freqMHz) {
  ELECHOUSE_cc1101.setSidle();
  ELECHOUSE_cc1101.setMHZ(freqMHz);
  ELECHOUSE_cc1101.SetRx();                       // recalibrates on IDLE->RX
}

int WavenisRadio::readRssi() const {
  return ELECHOUSE_cc1101.getRssi();
}

float WavenisRadio::readFreqErrorHz() const {
  // FREQEST status register (raw addr 0x32): signed AFC frequency-offset
  // estimate, LSB = Fxosc / 2^14. Only meaningful right after RX has locked
  // onto a real carrier - a rough channel-centring aid, not calibrated.
  int8_t raw = (int8_t)ELECHOUSE_cc1101.SpiReadStatus(0x32);
  return raw * (WAVENIS_XTAL_HZ / 16384.0f);
}

// --- live tuning -----------------------------------------------------------

void WavenisRadio::setDeviationKHz(float khz) {
  deviationKHz_ = khz;
  ELECHOUSE_cc1101.setDeviation(khz);
  Serial.printf("[radio] deviation = %.1f kHz\n", khz);
}

void WavenisRadio::setRxBwKHz(float khz) {
  rxBwKHz_ = khz;
  ELECHOUSE_cc1101.setRxBW(khz);
  Serial.printf("[radio] rx bandwidth = %.1f kHz\n", khz);
}

void WavenisRadio::setDataRateKsps(float ksps) {
  dataRateKsps_ = ksps;
  ELECHOUSE_cc1101.setDRate(ksps);
  Serial.printf("[radio] data rate = %.2f ksps\n", ksps);
}

void WavenisRadio::setModulation(uint8_t m) {
  modulation_ = m;
  ELECHOUSE_cc1101.setModulation(m);
  static const char *names[] = {"2-FSK", "GFSK", "ASK/OOK", "4-FSK", "MSK"};
  Serial.printf("[radio] modulation = %s\n", m < 5 ? names[m] : "?");
}

void WavenisRadio::setBurstMarginDb(int db) {
  burstMarginDb_ = db;
  Serial.printf("[radio] burst margin = %d dB\n", db);
}

void WavenisRadio::setBitInvert(bool inv) {
  bitInvert_ = inv;
  Serial.printf("[radio] bit invert = %s\n", inv ? "on" : "off");
}

void WavenisRadio::setLineCode(LineCode lc) {
  lineCode_ = lc;
  const char *name = "nrz";
  if (lc == LineCode::MANCHESTER) name = "manchester";
  else if (lc == LineCode::DIFF_MANCHESTER) name = "diffmanchester";
  Serial.printf("[radio] line code = %s\n", name);
}

void WavenisRadio::setBitOrder(BitOrder bo) {
  bitOrder_ = bo;
  Serial.printf("[radio] bit order = %s\n", bo == BitOrder::LSB_FIRST ? "lsb-first" : "msb-first");
}

void WavenisRadio::setVerbose(bool v) {
  verbose_ = v;
  Serial.printf("[radio] verbose = %s\n", v ? "on" : "off");
}

void WavenisRadio::setPrintEdges(bool on) {
  printEdges_ = on;
  Serial.printf("[radio] print raw edges (E/P lines) = %s\n", on ? "on" : "off");
}

void WavenisRadio::setCarrierSense(bool on) {
  carrierSenseEnabled_ = on;
  if (on) csAsserted_ = false;   // ignore any stale assertion picked up while disabled
  Serial.printf("[radio] hardware carrier-sense trigger = %s\n", on ? "on" : "off");
}

// --- mode control ------------------------------------------------------

void WavenisRadio::startScan(float fStartMHz, float fEndMHz, float stepKHz) {
  stop();
  if (fEndMHz < fStartMHz || stepKHz <= 0) {
    Serial.println("[scan] bad range");
    return;
  }
  scanFStart_  = fStartMHz;
  scanFEnd_    = fEndMHz;
  scanStepKHz_ = stepKHz;
  channels_    = (int)((fEndMHz - fStartMHz) * 1000.0f / stepKHz) + 1;
  if (channels_ > kMaxChannels) {
    channels_ = kMaxChannels;
    scanFEnd_  = fStartMHz + (kMaxChannels - 1) * stepKHz / 1000.0f;
    Serial.printf("[scan] range needs more than %d channels - clipped to %.3f-%.3f MHz\n",
                  kMaxChannels, fStartMHz, scanFEnd_);
  }
  for (int i = 0; i < channels_; i++) {
    floor_[i]   = FLOOR_INIT_DBM;
    inBurst_[i] = false;
  }
  scanFreq_        = fStartMHz;
  lastFloorReport_ = millis();
  applyBaseConfig();
  mode_ = RadioMode::SCAN;
  Serial.printf("[scan] %.3f-%.3f MHz, %.0f kHz step, %d channels\n",
                fStartMHz, scanFEnd_, stepKHz, channels_);
}

void WavenisRadio::startListen(float freqMHz) {
  stop();
  listenFreq_       = freqMHz;
  listenFloor_      = FLOOR_INIT_DBM;
  listenInBurst_    = false;
  lastHeartbeat_    = millis();
  applyBaseConfig();
  tune(freqMHz);
  delayMicroseconds(SCAN_DWELL_US);
  mode_ = RadioMode::LISTEN;
  Serial.printf("[listen] parked on %.3f MHz (RSSI envelope)\n", freqMHz);
}

void WavenisRadio::startCapture(float freqMHz, int maxBursts) {
  stop();
  applyBaseConfig();
  tune(freqMHz);
  delayMicroseconds(SCAN_DWELL_US);

  captureFreq_       = freqMHz;
  captureFloor_      = FLOOR_INIT_DBM;
  captureInBurst_    = false;
  captureBurstEdges_ = 0;
  captureHavePrev_   = false;
  preTrigHead_       = 0;
  preTrigCount_      = 0;
  csAsserted_        = false;
  burstMaxCount_     = maxBursts > 0 ? maxBursts : 0;
  burstCount_        = 0;
  attachEdgeIsr();
  lastHeartbeat_ = millis();
  mode_ = RadioMode::CAPTURE;
  Serial.printf(
      "[capture] async raw on %.3f MHz, RSSI+CS-gated to bursts%s.\n"
      "          'E <dt_us> <level>' = raw edges, 'P ..' = replayed pre-trigger edges,\n"
      "          'H ..' = bit-sliced hex (%.2f ksps, %s%s)\n",
      freqMHz,
      burstMaxCount_ > 0 ? " (auto-stop after N bursts)" : "",
      dataRateKsps_,
      lineCode_ == LineCode::MANCHESTER ? "manchester" :
        lineCode_ == LineCode::DIFF_MANCHESTER ? "diffmanchester" : "nrz",
      bitInvert_ ? ", inverted" : "");
}

void WavenisRadio::startHunt(float fStartMHz, float fEndMHz, float stepKHz, int maxBursts) {
  stop();
  if (fEndMHz < fStartMHz || stepKHz <= 0) {
    Serial.println("[hunt] bad range");
    return;
  }
  scanFStart_  = fStartMHz;
  scanFEnd_    = fEndMHz;
  scanStepKHz_ = stepKHz;
  channels_    = (int)((fEndMHz - fStartMHz) * 1000.0f / stepKHz) + 1;
  if (channels_ > kMaxChannels) {
    channels_ = kMaxChannels;
    scanFEnd_  = fStartMHz + (kMaxChannels - 1) * stepKHz / 1000.0f;
    Serial.printf("[hunt] range needs more than %d channels - clipped to %.3f-%.3f MHz\n",
                  kMaxChannels, fStartMHz, scanFEnd_);
  }
  for (int i = 0; i < channels_; i++) {
    floor_[i]   = FLOOR_INIT_DBM;
    inBurst_[i] = false;
  }
  scanFreq_        = fStartMHz;
  lastFloorReport_ = millis();
  captureInBurst_    = false;
  captureBurstEdges_ = 0;
  captureHavePrev_   = false;
  preTrigHead_       = 0;
  preTrigCount_      = 0;
  csAsserted_        = false;
  burstMaxCount_     = maxBursts > 0 ? maxBursts : 0;
  burstCount_        = 0;
  applyBaseConfig();
  // Edge ISR is attached for the whole mode (like CAPTURE), not just while
  // frozen on a burst, so drainEdges() can keep the pre-trigger ring stocked
  // during the sweep itself - otherwise burstBegin() would have nothing to
  // replay the instant a burst is detected on a channel we weren't yet
  // frozen on.
  attachEdgeIsr();
  mode_ = RadioMode::HUNT;
  Serial.printf("[hunt] %.3f-%.3f MHz, %.0f kHz step, %d channels, "
                "auto-captures on burst detect%s\n",
                fStartMHz, scanFEnd_, stepKHz, channels_,
                burstMaxCount_ > 0 ? " (auto-stop after N bursts)" : "");
}

void WavenisRadio::stop() {
  if ((mode_ == RadioMode::CAPTURE || mode_ == RadioMode::HUNT) && captureInBurst_) {
    bitSliceEnd();
    triggerPulseEnd();
    Serial.printf("[%s] ---- burst aborted (stop) ----\n", modeTag());
    captureInBurst_ = false;
  }
  if (mode_ == RadioMode::CAPTURE || mode_ == RadioMode::HUNT) {
    detachEdgeIsr();
  }
  if (mode_ != RadioMode::IDLE) {
    ELECHOUSE_cc1101.setSidle();
    Serial.println("[radio] stopped (idle)");
  }
  mode_ = RadioMode::IDLE;
}

// --- polling -----------------------------------------------------------

void WavenisRadio::poll() {
  switch (mode_) {
    case RadioMode::SCAN:    pollScan();    break;
    case RadioMode::LISTEN:  pollListen();  break;
    case RadioMode::CAPTURE: pollCapture(); break;
    case RadioMode::HUNT:    pollHunt();    break;
    case RadioMode::IDLE:    default:       break;
  }
}

void WavenisRadio::advanceScanChannel() {
  scanFreq_ += scanStepKHz_ / 1000.0f;
  if (scanFreq_ > scanFEnd_ + 1e-4f) {
    scanFreq_ = scanFStart_;
    // Slow upward leak of the floor so it re-adapts if the environment quietens.
    for (int i = 0; i < channels_; i++) {
      if (floor_[i] != FLOOR_INIT_DBM) floor_[i] += 1;
    }
  }
}

void WavenisRadio::printFloorTable() {
  unsigned long now = millis();
  if (now - lastFloorReport_ < SCAN_REPORT_MS) return;
  lastFloorReport_ = now;
  if (!verbose_) return;
  Serial.print("[scan] noise floor:");
  for (int i = 0; i < channels_; i++) {
    float f = scanFStart_ + i * scanStepKHz_ / 1000.0f;
    Serial.printf(" %.3f=%d", f, floor_[i]);
  }
  Serial.println();
}

void WavenisRadio::pollScan() {
  // Sample the current channel, then advance one step. One channel per poll()
  // keeps the loop responsive.
  int idx = (int)roundf((scanFreq_ - scanFStart_) * 1000.0f / scanStepKHz_);
  if (idx < 0 || idx >= channels_) idx = 0;

  tune(scanFreq_);
  delayMicroseconds(SCAN_DWELL_US);
  int rssi = readRssi();

  // Track a slowly-adapting noise floor (fast down, slow drift up).
  if (rssi < floor_[idx] || floor_[idx] == FLOOR_INIT_DBM) floor_[idx] = rssi;

  if (rssi >= floor_[idx] + burstMarginDb_) {
    if (!inBurst_[idx]) {
      inBurst_[idx] = true;
      Serial.printf("[burst] f=%.3f MHz rssi=%d floor=%d (start)\n",
                    scanFreq_, rssi, floor_[idx]);
      if (burstCb_) burstCb_(scanFreq_, rssi, floor_[idx]);
    }
  } else if (inBurst_[idx]) {
    inBurst_[idx] = false;
    Serial.printf("[burst] f=%.3f MHz rssi=%d floor=%d (end)\n",
                  scanFreq_, rssi, floor_[idx]);
  }

  advanceScanChannel();
  printFloorTable();
}

void WavenisRadio::pollListen() {
  static uint32_t lastSample = 0;
  uint32_t nowUs = micros();
  if (nowUs - lastSample < LISTEN_SAMPLE_US) return;
  lastSample = nowUs;

  int rssi = readRssi();
  if (rssi < listenFloor_ || listenFloor_ == FLOOR_INIT_DBM) listenFloor_ = rssi;

  bool above = rssi >= listenFloor_ + burstMarginDb_;
  if (above) {
    if (!listenInBurst_) {
      listenInBurst_ = true;
      listenBurstStart_ = millis();
      Serial.printf("[listen] burst start rssi=%d floor=%d\n", rssi, listenFloor_);
    }
    Serial.printf("R %lu %d\n", (unsigned long)millis(), rssi);  // envelope sample
  } else if (listenInBurst_) {
    listenInBurst_ = false;
    Serial.printf("[listen] burst end (%lu ms) floor=%d\n",
                  millis() - listenBurstStart_, listenFloor_);
  }

  unsigned long now = millis();
  if (verbose_ && now - lastHeartbeat_ >= HEARTBEAT_MS) {
    lastHeartbeat_ = now;
    Serial.printf("[listen] %.3f MHz rssi=%d floor=%d\n", listenFreq_, rssi, listenFloor_);
  }
}

void WavenisRadio::pollCapture() {
  // Hardware carrier-sense (GDO2) is checked every poll() - much more often
  // than the RSSI-sample timer below - so it can trigger burst start with far
  // less latency than waiting for the next SPI RSSI read.
  if (carrierSenseEnabled_ && !captureInBurst_ && csAsserted_) {
    csAsserted_ = false;
    burstBegin(captureFreq_, readRssi(), captureFloor_);
  }

  // RSSI-gate: decide whether we're currently inside a burst. Sampled on a
  // timer (not every poll) so it doesn't dominate the loop; SPI RSSI reads
  // run concurrently with the GPIO-ISR edge capture without disturbing it,
  // same as pollScan()/pollListen() already do.
  static uint32_t lastRssiSample = 0;
  uint32_t nowUs = micros();
  if (nowUs - lastRssiSample >= CAPTURE_RSSI_US) {
    lastRssiSample = nowUs;
    int rssi = readRssi();
    if (rssi < captureFloor_ || captureFloor_ == FLOOR_INIT_DBM) captureFloor_ = rssi;
    bool above = rssi >= captureFloor_ + burstMarginDb_;

    if (above && !captureInBurst_) {
      burstBegin(captureFreq_, rssi, captureFloor_);
    } else if (!above && captureInBurst_) {
      burstEnd(captureFreq_, rssi, captureFloor_);
      if (mode_ != RadioMode::CAPTURE) return;   // maxBursts reached -> stop()'d
    }
  }

  drainEdges();

  unsigned long now = millis();
  if (verbose_ && !captureInBurst_ && now - lastHeartbeat_ >= HEARTBEAT_MS) {
    lastHeartbeat_ = now;
    Serial.printf("[capture] alive rssi=%d floor=%d\n", readRssi(), captureFloor_);
  }
}

void WavenisRadio::pollHunt() {
  if (captureInBurst_) {
    static uint32_t lastRssiSample = 0;
    uint32_t nowUs = micros();
    if (nowUs - lastRssiSample >= CAPTURE_RSSI_US) {
      lastRssiSample = nowUs;
      int rssi = readRssi();
      int idx  = huntBurstChannelIdx_;
      bool above = rssi >= floor_[idx] + burstMarginDb_;
      if (!above) {
        burstEnd(scanFreq_, rssi, floor_[idx]);
        if (mode_ != RadioMode::HUNT) return;
        advanceScanChannel();
      }
    }
    drainEdges();
    return;
  }

  int idx = (int)roundf((scanFreq_ - scanFStart_) * 1000.0f / scanStepKHz_);
  if (idx < 0 || idx >= channels_) idx = 0;

  // Retune (and discard any CS/pre-trigger state carried over from the
  // channel we just left) BEFORE checking for a burst, so whatever we detect
  // below is genuinely attributable to scanFreq_/idx. Checking CS ahead of
  // the retune (as this used to) risked labeling a flag still latched from
  // the previous channel as a burst on this new, not-yet-tuned one - wrong
  // frequency/RSSI recorded, exactly the evidence this tool exists to get
  // right. Resetting the pre-trigger ring here also scopes it to this
  // channel's dwell only, instead of possibly replaying edges from whatever
  // channel we were on a moment ago.
  tune(scanFreq_);
  csAsserted_   = false;
  preTrigHead_  = 0;
  preTrigCount_ = 0;
  // Also discard whatever's still sitting in the raw edge ISR ring from the
  // channel we just left (accumulated between the last drain and this tune()
  // call) - otherwise the drainEdges() below would pull those stale,
  // previous-channel edges straight into the freshly-reset pre-trigger ring
  // and mislabel them as this channel's.
  capTail_ = capHead_;
  delayMicroseconds(SCAN_DWELL_US);
  drainEdges();   // pull this dwell's edges into the pre-trigger ring before
                   // deciding, so a trigger below has real same-channel
                   // pre-onset data to replay

  if (carrierSenseEnabled_ && csAsserted_) {
    csAsserted_ = false;
    huntBurstChannelIdx_ = idx;
    burstBegin(scanFreq_, readRssi(), floor_[idx]);
    return;
  }

  int rssi = readRssi();

  if (rssi < floor_[idx] || floor_[idx] == FLOOR_INIT_DBM) floor_[idx] = rssi;

  if (rssi >= floor_[idx] + burstMarginDb_) {
    huntBurstChannelIdx_ = idx;
    burstBegin(scanFreq_, rssi, floor_[idx]);
    return;   // stay parked (radio remains tuned to scanFreq_); don't advance while capturing
  }

  advanceScanChannel();
  printFloorTable();
}

// --- shared burst engine (CAPTURE + HUNT) -------------------------------

void WavenisRadio::attachEdgeIsr() {
  if (edgeIsrAttached_) return;
  capHead_ = capTail_ = 0;
  capOverflow_ = false;
  attachInterrupt(digitalPinToInterrupt(CC1101_GDO0), captureIsr, CHANGE);
  edgeIsrAttached_ = true;
}

void WavenisRadio::detachEdgeIsr() {
  if (!edgeIsrAttached_) return;
  detachInterrupt(digitalPinToInterrupt(CC1101_GDO0));
  edgeIsrAttached_ = false;
}

void WavenisRadio::attachCarrierSenseIsr() {
  if (carrierSenseIsrAttached_) return;
  attachInterrupt(digitalPinToInterrupt(CC1101_GDO2), carrierSenseIsr, RISING);
  carrierSenseIsrAttached_ = true;
}

void WavenisRadio::triggerPulseStart() {
  digitalWrite(WAVENIS_TRIGGER_PIN, HIGH);
}

void WavenisRadio::triggerPulseEnd() {
  digitalWrite(WAVENIS_TRIGGER_PIN, LOW);
}

void WavenisRadio::drainEdges() {
  // Drain a bounded number of edges per poll so the loop stays responsive.
  // Always drain (so the ISR ring buffer never overflows). Edges inside a
  // detected burst are printed/bit-sliced; edges outside one are noise-floor
  // toggling for RSSI purposes, but are kept in a small rolling pre-trigger
  // buffer (not simply dropped) so burstBegin() can recover whatever the
  // RSSI/CS detectors missed while catching up to the real carrier onset.
  int budget = 256;
  while (capTail_ != capHead_ && budget-- > 0) {
    uint32_t ts = capTs_[capTail_];
    uint8_t  lv = capLv_[capTail_];
    capTail_ = (capTail_ + 1) % CAP_N;

    if (captureInBurst_) {
      uint32_t dt = captureHavePrev_ ? (ts - capturePrevTs_) : 0;
      if (printEdges_) Serial.printf("E %lu %u\n", (unsigned long)dt, (unsigned)lv);
      bitSliceFeed(ts, lv);
      dtHistFeed(dt, ts);
      captureBurstEdges_++;
    } else {
      preTrigTs_[preTrigHead_] = ts;
      preTrigLv_[preTrigHead_] = lv;
      preTrigHead_ = (preTrigHead_ + 1) % kPreTrigN;
      if (preTrigCount_ < kPreTrigN) preTrigCount_++;
    }
    capturePrevTs_    = ts;
    captureHavePrev_  = true;
  }

  if (capOverflow_) {
    capOverflow_ = false;
    Serial.println("[capture] OVERFLOW (edges dropped - burst faster than serial drain)");
  }
}

const char *WavenisRadio::modeTag() const {
  return (mode_ == RadioMode::HUNT) ? "hunt" : "capture";
}

void WavenisRadio::replayPreTrigger() {
  // Feed the rolling pre-trigger buffer through the same path drainEdges()
  // uses for in-burst edges, in chronological order, before any new edges
  // arrive - recovering the onset that detection latency would otherwise
  // silently drop. Tagged 'P' (not 'E') so offline tooling can see exactly
  // where the RSSI/CS trigger actually fired.
  size_t n = preTrigCount_;
  size_t start = (preTrigHead_ + kPreTrigN - n) % kPreTrigN;
  for (size_t i = 0; i < n; i++) {
    size_t idx = (start + i) % kPreTrigN;
    uint32_t ts = preTrigTs_[idx];
    uint8_t  lv = preTrigLv_[idx];
    uint32_t dt = captureHavePrev_ ? (ts - capturePrevTs_) : 0;
    if (printEdges_) Serial.printf("P %lu %u\n", (unsigned long)dt, (unsigned)lv);
    bitSliceFeed(ts, lv);
    dtHistFeed(dt, ts);
    captureBurstEdges_++;
    capturePrevTs_    = ts;
    captureHavePrev_  = true;
  }
  preTrigCount_ = 0;   // consumed; don't replay the same edges into a later burst
}

void WavenisRadio::burstBegin(float freqMHz, int rssiDbm, int floorDbm) {
  captureInBurst_      = true;
  captureBurstStartUs_ = micros();
  triggerPulseStart();               // fire ASAP for external-instrument alignment
  captureBurstStartMs_ = millis();
  captureBurstEdges_   = 0;
  captureHavePrev_     = false;
  burstFirstBytesLen_  = 0;
  bitSliceStart();
  dtHistReset();
  Serial.printf("[%s] ---- burst start f=%.3f rssi=%d floor=%d ----\n",
                modeTag(), freqMHz, rssiDbm, floorDbm);
  replayPreTrigger();
}

void WavenisRadio::burstEnd(float freqMHz, int rssiDbm, int floorDbm) {
  captureInBurst_ = false;
  triggerPulseEnd();
  bitSliceEnd();
  dtHistPrintTop();
  if (lineCode_ != LineCode::NRZ) printManchesterStats();
  float freqErrHz = readFreqErrorHz();
  unsigned long dur = millis() - captureBurstStartMs_;
  Serial.printf("[%s] ---- burst end dur=%lums edges=%lu freqErr=%.1fHz ----\n",
                modeTag(), dur, (unsigned long)captureBurstEdges_, freqErrHz);
  logAppend(freqMHz, rssiDbm, floorDbm);
  burstCount_++;
  if (burstMaxCount_ > 0 && burstCount_ >= burstMaxCount_) {
    Serial.printf("[%s] max bursts (%d) reached, stopping\n", modeTag(), burstMaxCount_);
    stop();
  }
}

// --- diagnostics -----------------------------------------------------------

void WavenisRadio::printStatus() const {
  static const char *modes[] = {"IDLE", "SCAN", "LISTEN", "CAPTURE", "HUNT"};
  const char *code = lineCode_ == LineCode::MANCHESTER ? "manchester"
                    : lineCode_ == LineCode::DIFF_MANCHESTER ? "diffmanchester"
                    : "nrz";
  Serial.printf("[status] chip=%s mode=%s mod=%u dev=%.1fkHz rxbw=%.1fkHz rate=%.2fksps "
                "margin=%ddB code=%s%s order=%s cs=%s edges=%s verbose=%s\n",
                present_ ? "OK" : "MISSING", modes[(int)mode_],
                modulation_, deviationKHz_, rxBwKHz_, dataRateKsps_,
                burstMarginDb_, code,
                bitInvert_ ? "+inv" : "",
                bitOrder_ == BitOrder::LSB_FIRST ? "lsb" : "msb",
                carrierSenseEnabled_ ? "on" : "off",
                printEdges_ ? "on" : "off",
                verbose_ ? "on" : "off");
}

void WavenisRadio::dumpRegisters() const {
  Serial.printf("[regs] PARTNUM=0x%02X VERSION=0x%02X\n",
                ELECHOUSE_cc1101.SpiReadStatus(CC1101_PARTNUM),
                ELECHOUSE_cc1101.SpiReadStatus(CC1101_VERSION));
  // Dump the config register bank 0x00..0x2E.
  for (uint8_t a = 0x00; a <= 0x2E; a++) {
    if (a % 8 == 0) Serial.printf("\n[regs] %02X:", a);
    Serial.printf(" %02X", ELECHOUSE_cc1101.SpiReadReg(a));
  }
  Serial.println();
}
