#include "wavenis_radio.h"

#include <ELECHOUSE_CC1101_SRC_DRV.h>

#include "config.h"

// ---------------------------------------------------------------------------
//  Tuning constants for the discovery modes.
// ---------------------------------------------------------------------------
static constexpr uint32_t SCAN_DWELL_US     = 4000;   // per-channel AGC settle + read
static constexpr int      BURST_MARGIN_DB   = 8;      // RSSI above floor => "burst"
static constexpr uint32_t SCAN_REPORT_MS    = 5000;   // noise-floor table cadence
static constexpr uint32_t LISTEN_SAMPLE_US  = 2000;   // RSSI sampling period (listen)
static constexpr uint32_t HEARTBEAT_MS      = 3000;   // idle heartbeat (listen/capture)
static constexpr int      FLOOR_INIT_DBM    = 10;     // impossibly high; first read sets it

// ---------------------------------------------------------------------------
//  Async raw-capture edge buffer (filled by GPIO ISR, drained in poll()).
//
//  Portability note: the ESP32 RMT peripheral would give hardware-timed pulse
//  widths, but its Arduino API differs across core versions. A GPIO-interrupt
//  timestamp ring buffer is portable and more than adequate at ~9.6 kbaud;
//  moving to RMT is a later hardware-timing upgrade.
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

WavenisRadio radio;

// ---------------------------------------------------------------------------

bool WavenisRadio::begin() {
  deviationKHz_ = WAVENIS_DEVIATION_KHZ;
  rxBwKHz_      = WAVENIS_RXBW_KHZ;
  dataRateKsps_ = WAVENIS_DATARATE_KSPS;
  modulation_   = WAVENIS_MODULATION;

  ELECHOUSE_cc1101.setSpiPin(CC1101_SCK, CC1101_MISO, CC1101_MOSI, CC1101_CS);
  ELECHOUSE_cc1101.setGDO(CC1101_GDO0, CC1101_GDO2);
  ELECHOUSE_cc1101.Init();

  present_ = ELECHOUSE_cc1101.getCC1101();
  pinMode(CC1101_GDO0, INPUT);
  applyBaseConfig();
  ELECHOUSE_cc1101.setSidle();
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

// --- mode control ----------------------------------------------------------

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
  if (channels_ > kMaxChannels) channels_ = kMaxChannels;
  for (int i = 0; i < channels_; i++) {
    floor_[i]   = FLOOR_INIT_DBM;
    inBurst_[i] = false;
  }
  scanFreq_        = fStartMHz;
  lastFloorReport_ = millis();
  applyBaseConfig();
  mode_ = RadioMode::SCAN;
  Serial.printf("[scan] %.3f-%.3f MHz, %.0f kHz step, %d channels\n",
                fStartMHz, fEndMHz, stepKHz, channels_);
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

void WavenisRadio::startCapture(float freqMHz) {
  stop();
  applyBaseConfig();
  tune(freqMHz);
  delayMicroseconds(SCAN_DWELL_US);

  capHead_ = capTail_ = 0;
  capOverflow_ = false;
  attachInterrupt(digitalPinToInterrupt(CC1101_GDO0), captureIsr, CHANGE);

  lastHeartbeat_ = millis();
  mode_ = RadioMode::CAPTURE;
  Serial.printf("[capture] async raw on %.3f MHz. GDO0 edges as 'E <dt_us> <level>'\n",
                freqMHz);
}

void WavenisRadio::stop() {
  if (mode_ == RadioMode::CAPTURE) {
    detachInterrupt(digitalPinToInterrupt(CC1101_GDO0));
  }
  if (mode_ != RadioMode::IDLE) {
    ELECHOUSE_cc1101.setSidle();
    Serial.println("[radio] stopped (idle)");
  }
  mode_ = RadioMode::IDLE;
}

// --- polling ---------------------------------------------------------------

void WavenisRadio::poll() {
  switch (mode_) {
    case RadioMode::SCAN:    pollScan();    break;
    case RadioMode::LISTEN:  pollListen();  break;
    case RadioMode::CAPTURE: pollCapture(); break;
    case RadioMode::IDLE:    default:       break;
  }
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

  if (rssi >= floor_[idx] + BURST_MARGIN_DB) {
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

  // Advance channel.
  scanFreq_ += scanStepKHz_ / 1000.0f;
  if (scanFreq_ > scanFEnd_ + 1e-4f) {
    scanFreq_ = scanFStart_;
    // Slow upward leak of the floor so it re-adapts if the environment quietens.
    for (int i = 0; i < channels_; i++) {
      if (floor_[i] != FLOOR_INIT_DBM) floor_[i] += 1;
    }
  }

  unsigned long now = millis();
  if (now - lastFloorReport_ >= SCAN_REPORT_MS) {
    lastFloorReport_ = now;
    Serial.print("[scan] noise floor:");
    for (int i = 0; i < channels_; i++) {
      float f = scanFStart_ + i * scanStepKHz_ / 1000.0f;
      Serial.printf(" %.3f=%d", f, floor_[i]);
    }
    Serial.println();
  }
}

void WavenisRadio::pollListen() {
  static uint32_t lastSample = 0;
  uint32_t nowUs = micros();
  if (nowUs - lastSample < LISTEN_SAMPLE_US) return;
  lastSample = nowUs;

  int rssi = readRssi();
  if (rssi < listenFloor_ || listenFloor_ == FLOOR_INIT_DBM) listenFloor_ = rssi;

  bool above = rssi >= listenFloor_ + BURST_MARGIN_DB;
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
  if (now - lastHeartbeat_ >= HEARTBEAT_MS) {
    lastHeartbeat_ = now;
    Serial.printf("[listen] %.3f MHz rssi=%d floor=%d\n", listenFreq_, rssi, listenFloor_);
  }
}

void WavenisRadio::pollCapture() {
  // Drain a bounded number of edges per poll so the loop stays responsive.
  static uint32_t prevTs = 0;
  static bool havePrev = false;
  int budget = 256;
  while (capTail_ != capHead_ && budget-- > 0) {
    uint32_t ts = capTs_[capTail_];
    uint8_t  lv = capLv_[capTail_];
    capTail_ = (capTail_ + 1) % CAP_N;
    uint32_t dt = havePrev ? (ts - prevTs) : 0;
    prevTs = ts;
    havePrev = true;
    Serial.printf("E %lu %u\n", (unsigned long)dt, (unsigned)lv);
  }

  if (capOverflow_) {
    capOverflow_ = false;
    Serial.println("[capture] OVERFLOW (edges dropped - burst faster than serial drain)");
  }

  unsigned long now = millis();
  if (now - lastHeartbeat_ >= HEARTBEAT_MS) {
    lastHeartbeat_ = now;
    Serial.printf("[capture] alive rssi=%d\n", readRssi());
  }
}

// --- diagnostics -----------------------------------------------------------

void WavenisRadio::printStatus() const {
  static const char *modes[] = {"IDLE", "SCAN", "LISTEN", "CAPTURE"};
  Serial.printf("[status] chip=%s mode=%s mod=%u dev=%.1fkHz rxbw=%.1fkHz rate=%.2fksps\n",
                present_ ? "OK" : "MISSING", modes[(int)mode_],
                modulation_, deviationKHz_, rxBwKHz_, dataRateKsps_);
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
