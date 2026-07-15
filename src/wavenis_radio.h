#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
//  Wavenis 868 discovery radio - direct CC1101 control (no packet stack).
//
//  Wavenis is a proprietary FHSS baseband (see wavenis_868_technical_reference.md).
//  We cannot use a wM-Bus-style packet engine, so the CC1101 is driven directly
//  as a raw GFSK front-end and we observe energy / raw symbols ourselves.
//
//  Discovery modes share one radio configuration:
//    - SCAN    : sweep a frequency grid, track a per-channel noise floor and
//                report RSSI bursts -> finds WHERE the meter transmits and the
//                ~1.1 s long / 50 ms short wake-up signatures (reference §10, §58).
//    - LISTEN  : park on one frequency and stream the RSSI envelope -> lets you
//                see a single burst's shape/timing.
//    - CAPTURE : park on one frequency in async raw mode and timestamp GDO0
//                edges -> raw symbol stream for offline wake-up/sync/whitening/
//                FEC analysis (reference §60).
//    - HUNT    : SCAN + CAPTURE fused. Sweeps the grid like SCAN, but the
//                instant a burst is detected on any channel it freezes there
//                and captures edges like CAPTURE, then resumes sweeping once
//                the burst ends. Since the FHSS hop plan is unknown (reference
//                §42-43), this is what actually catches a burst without
//                already knowing which of the 15 channels it lands on.
//
//  CAPTURE and HUNT share one "burst engine":
//    - RSSI-gated edge capture, additionally accelerated by the CC1101's own
//      hardware carrier-sense on GDO2 (lower latency than SPI-polled RSSI).
//    - A rolling pre-trigger edge buffer that is replayed into the burst the
//      instant it's detected, recovering the onset edges that detection
//      latency would otherwise silently drop - exactly where a wake-up/sync
//      pattern needs to be found.
//    - A live bit-slicer (reconstructs bytes at the current data-rate/line-
//      coding/bit-order hypothesis, printed as 'H ..' hex), with NRZ,
//      Manchester and differential-Manchester hypotheses (reference §47).
//    - A dt histogram, split into "early" (near burst start) and "late"
//      windows, so a symbol-rate change between wake-up preamble and payload
//      is visible instead of averaged away.
//    - A burst log (RAM ring + LittleFS mirror) that now persists the FULL
//      bit-sliced byte stream per burst (not just a short preview), so
//      unattended multi-hour `hunt` sessions leave enough evidence behind for
//      offline analysis even if nobody was watching the live serial output.
//    - An optional external trigger pulse (WAVENIS_TRIGGER_PIN) so a
//      companion SDR/logic analyzer can be time-aligned with this receiver's
//      own capture (reference §58/§66: correlated captures are the highest-
//      value evidence).
//
//  All timing-sensitive work stays here; loop() just calls poll().
// ---------------------------------------------------------------------------

enum class RadioMode : uint8_t { IDLE, SCAN, LISTEN, CAPTURE, HUNT };

// Line-coding hypothesis applied by the bit-slicer (reference §47: unknown
// whether Wavenis uses raw NRZ, Manchester, or differential Manchester on the
// air). DIFF_MANCHESTER's transition-at-boundary=0 / no-transition=1
// convention is itself an unverified sub-hypothesis - flip `set invert` if
// bytes look scrambled.
enum class LineCode : uint8_t { NRZ, MANCHESTER, DIFF_MANCHESTER };

// Bit order within a reconstructed byte (reference §47: unknown whether radio
// bits are emitted MSB or LSB first - application values being MSB-first does
// not prove the radio bitstream is).
enum class BitOrder : uint8_t { MSB_FIRST, LSB_FIRST };

// Optional hook so the app can forward burst detections to MQTT diagnostics.
// Called from poll() context (not from an ISR), so it is safe to publish.
typedef void (*BurstCallback)(float freqMHz, int rssiDbm, int floorDbm);

class WavenisRadio {
public:
  // Bring up SPI + CC1101 with the acquisition GFSK config from config.h, and
  // mount LittleFS for the persistent burst log (best-effort; capture/hunt
  // still work over serial-only if the mount fails).
  // Returns false if the chip does not respond (check wiring / 3.3V power).
  bool begin();

  // True if the CC1101 answered on SPI (valid PARTNUM/VERSION).
  bool present() const { return present_; }

  // --- live tuning (applied on the next radio (re)configure) ---
  void setDeviationKHz(float khz);
  void setRxBwKHz(float khz);
  void setDataRateKsps(float ksps);
  void setModulation(uint8_t m);   // 0=2-FSK 1=GFSK 2=OOK 3=4-FSK 4=MSK
  void setBurstMarginDb(int db);   // RSSI margin above floor that counts as a burst
  void setBitInvert(bool inv);     // flip GDO0 polarity before bit-slicing
  void setLineCode(LineCode lc);   // NRZ / Manchester / differential-Manchester hypothesis
  void setBitOrder(BitOrder bo);   // MSB-first or LSB-first byte packing
  void setVerbose(bool v);         // gate heartbeat/status/floor-table chatter
  void setPrintEdges(bool on);     // suppress raw 'E'/'P' serial lines (cuts volume on long bursts)
  void setCarrierSense(bool on);   // use GDO2 hardware carrier-sense as an extra, lower-latency burst trigger

  // --- mode control ---
  void startScan(float fStartMHz, float fEndMHz, float stepKHz);
  void startListen(float freqMHz);
  void startCapture(float freqMHz, int maxBursts = 0);   // maxBursts<=0 = unbounded
  void startHunt(float fStartMHz, float fEndMHz, float stepKHz, int maxBursts = 0);
  void stop();                     // -> IDLE (radio to sleep)

  // Advance the active mode. Non-blocking; safe to call every loop().
  void poll();

  RadioMode mode() const { return mode_; }
  bool captureActive() const { return mode_ == RadioMode::CAPTURE || mode_ == RadioMode::HUNT; }

  // Print current config / a raw CC1101 register dump over Serial.
  void printStatus() const;
  void dumpRegisters() const;

  // Burst log: RAM ring buffer (this session) and LittleFS (survives reboot).
  // Both now hold the FULL per-burst bit-sliced byte stream, not a preview.
  void printBurstLog() const;
  void dumpFlashLog() const;
  void clearFlashLog();

  void setBurstCallback(BurstCallback cb) { burstCb_ = cb; }

private:
  void applyBaseConfig();          // GFSK params + async raw front-end
  void tune(float freqMHz);        // idle -> set freq -> RX (recalibrates)
  int  readRssi() const;
  float readFreqErrorHz() const;   // CC1101 FREQEST estimate (channel-centring aid)

  void pollScan();
  void pollListen();
  void pollCapture();
  void pollHunt();

  void advanceScanChannel();       // shared SCAN/HUNT channel-stepping + floor leak
  void printFloorTable();          // shared SCAN/HUNT periodic noise-floor report
  const char *modeTag() const;     // "capture" or "hunt", for shared log lines

  // Shared burst engine (CAPTURE + HUNT).
  void attachEdgeIsr();
  void detachEdgeIsr();
  void drainEdges();
  void burstBegin(float freqMHz, int rssiDbm, int floorDbm);
  void burstEnd(float freqMHz, int rssiDbm, int floorDbm);

  // Rolling pre-trigger edge buffer: continuously stocked with the most
  // recent edges while NOT in a burst, so that when RSSI/carrier-sense
  // detection finally trips (which always lags the real carrier onset by at
  // least one detector sample period), the edges the detector missed can be
  // recovered instead of silently discarded.
  void replayPreTrigger();

  // Hardware carrier-sense (GDO2) ISR glue.
  void attachCarrierSenseIsr();

  // External trigger pulse (WAVENIS_TRIGGER_PIN) bracketing a detected burst,
  // for time-aligning a companion SDR/logic analyzer capture.
  void triggerPulseStart();
  void triggerPulseEnd();

  // Streaming bit-slicer: reconstructs bytes from burst edges at the current
  // data-rate/line-coding/bit-order hypothesis, printed as 'H ...' hex lines
  // as they fill up.
  void bitSliceStart();
  void bitSliceFeed(uint32_t ts, uint8_t lv);
  void bitSliceEmit(uint8_t lvl);      // one NRZ bit or one Manchester-family chip
  void appendBit(uint8_t bit);
  void bitSliceFlushLine();
  void bitSliceEnd();
  void printManchesterStats() const;

  // dt histogram: helps measure the true symbol period from real edges, split
  // into an "early" window (near burst start - covers a long wake-up
  // preamble) and a "late" window (rest of the burst), since preamble and
  // payload need not share a symbol rate.
  void dtHistReset();
  void dtHistFeed(uint32_t dt, uint32_t ts);
  void dtHistPrintTop() const;
  void dtHistPrintWindow(const char *label, const uint16_t *hist, uint32_t overflow) const;

  // Burst log (RAM ring + optional LittleFS mirror, rotated at WAVENIS_LOG_MAX_BYTES).
  void logAppend(float freqMHz, int rssiDbm, int floorDbm);
  void flashLogAppend(unsigned long tsMs, float freqMHz, int rssiDbm, int floorDbm,
                      unsigned long durMs, uint32_t edges,
                      const uint8_t *hex, uint16_t hexLen);
  void flashLogRotateIfNeeded();

  bool     present_ = false;
  RadioMode mode_   = RadioMode::IDLE;
  bool     verbose_ = true;

  // Tunable radio parameters (hypotheses from config.h by default).
  float deviationKHz_;
  float rxBwKHz_;
  float dataRateKsps_;
  uint8_t modulation_;
  int   burstMarginDb_;

  // Scan/hunt state (a shared channel grid + noise floor).
  float scanFStart_ = 0, scanFEnd_ = 0, scanStepKHz_ = 0;
  float scanFreq_   = 0;            // current channel being sampled
  static constexpr int kMaxChannels = 64;
  int   floor_[kMaxChannels];      // per-channel noise floor (dBm)
  bool  inBurst_[kMaxChannels];    // burst-in-progress latch per channel (SCAN only)
  int   channels_ = 0;
  unsigned long lastFloorReport_ = 0;

  // Listen state.
  float listenFreq_ = 0;
  int   listenFloor_ = 0;
  bool  listenInBurst_ = false;
  unsigned long listenBurstStart_ = 0;
  unsigned long lastHeartbeat_ = 0;

  // Capture/hunt burst-engine state.
  float captureFreq_ = 0;          // CAPTURE's parked frequency (HUNT uses scanFreq_)
  int   captureFloor_ = 0;         // CAPTURE's single-channel floor (HUNT uses floor_[])
  bool  captureInBurst_ = false;
  unsigned long captureBurstStartMs_ = 0;
  uint32_t captureBurstStartUs_ = 0;  // micros() at burst start, for dt-window splitting
  uint32_t captureBurstEdges_ = 0;
  uint32_t capturePrevTs_ = 0;
  bool     captureHavePrev_ = false;
  int   huntBurstChannelIdx_ = 0;  // channel HUNT is frozen on while capturing
  bool  edgeIsrAttached_ = false;
  int   burstMaxCount_ = 0;        // 0 = unbounded
  int   burstCount_ = 0;
  bool  printEdges_ = true;        // `set edges` - suppress raw E/P lines to cut serial volume
  bool  carrierSenseEnabled_ = true;   // `set cs` - GDO2 hardware carrier-sense as extra trigger
  bool  carrierSenseIsrAttached_ = false;

  // Pre-trigger edge ring (see replayPreTrigger()). Count-based (not
  // time-based): at typical NRZ edge densities near 9.6 ksps this covers tens
  // of ms, which is generous versus the ~1 ms RSSI-sample-period detection lag.
  static constexpr size_t kPreTrigN = 256;
  uint32_t preTrigTs_[kPreTrigN];
  uint8_t  preTrigLv_[kPreTrigN];
  size_t   preTrigHead_ = 0;   // next write index
  size_t   preTrigCount_ = 0;  // valid entries (<=kPreTrigN)

  // Bit-slicer state.
  bool     bitInvert_ = false;
  LineCode lineCode_ = LineCode::NRZ;
  BitOrder bitOrder_ = BitOrder::MSB_FIRST;
  uint32_t bitPeriodUs_ = 0;
  uint32_t chipPeriodUs_ = 0;
  uint32_t nextBitTimeUs_ = 0;
  bool     bitPrevValid_ = false;
  uint8_t  bitPrevLevel_ = 0;
  uint8_t  bitAccum_ = 0;
  uint8_t  bitCount_ = 0;
  static constexpr int kHexLineBytes = 16;
  uint8_t  hexLine_[kHexLineBytes];
  uint8_t  hexLineLen_ = 0;
  // Full per-burst bit-sliced byte capture (not just a preview) - sized for a
  // ~1.28 s continuous NRZ burst at 9.6 ksps, comfortably covering the ~1.1 s
  // long wake-up (reference §10.1). Persisted whole to the RAM/flash burst log.
  static constexpr int kFirstBytesN = 1536;
  uint8_t  burstFirstBytes_[kFirstBytesN];
  uint16_t burstFirstBytesLen_ = 0;
  bool     manchesterHaveFirstChip_ = false;
  uint8_t  manchesterFirstChip_ = 0;
  uint32_t manchesterChipPairs_ = 0;
  uint32_t manchesterViolations_ = 0;
  uint8_t  diffPrevChip_ = 0;          // DIFF_MANCHESTER: trailing chip of the previous bit
  bool     diffPrevChipValid_ = false;

  // dt histogram (4us buckets, 0..2047us), split into early/late windows.
  static constexpr int kDtBucketWidthUs = 4;
  static constexpr int kDtNumBuckets = 512;
  static constexpr uint32_t kDtWindowSplitUs = 200000;   // 200 ms early/late split (heuristic)
  uint16_t dtHistPre_[kDtNumBuckets];   // edges within kDtWindowSplitUs of burst start
  uint16_t dtHistPost_[kDtNumBuckets];  // edges after that
  uint32_t dtOverflowPre_ = 0;
  uint32_t dtOverflowPost_ = 0;

  // Burst log (RAM ring buffer; mirrored to LittleFS if mounted). Each entry
  // now carries the FULL captured byte stream (see kFirstBytesN), so the
  // buffer is kept comparatively shallow to bound RAM use.
  struct BurstLogEntry {
    unsigned long tsMs;
    float freqMHz;
    int   rssi;
    int   floorDbm;
    unsigned long durMs;
    uint32_t edges;
    uint8_t hex[kFirstBytesN];
    uint16_t hexLen;
  };
  static constexpr int kBurstLogN = 8;
  BurstLogEntry burstLog_[kBurstLogN];
  int burstLogHead_ = 0;
  uint32_t burstLogCount_ = 0;
  bool flashLogEnabled_ = false;

  BurstCallback burstCb_ = nullptr;
};

extern WavenisRadio radio;
