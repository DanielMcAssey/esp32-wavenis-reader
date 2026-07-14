#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
//  Wavenis 868 discovery radio - direct CC1101 control (no packet stack).
//
//  Wavenis is a proprietary FHSS baseband (see wavenis_868_technical_reference.md).
//  We cannot use a wM-Bus-style packet engine, so the CC1101 is driven directly
//  as a raw GFSK front-end and we observe energy / raw symbols ourselves.
//
//  Two discovery modes share one radio configuration:
//    - SCAN    : sweep a frequency grid, track a per-channel noise floor and
//                report RSSI bursts -> finds WHERE the meter transmits and the
//                ~1.1 s long / 50 ms short wake-up signatures (reference §10, §58).
//    - LISTEN  : park on one frequency and stream the RSSI envelope -> lets you
//                see a single burst's shape/timing.
//    - CAPTURE : park on one frequency in async raw mode and timestamp GDO0
//                edges -> raw symbol stream for offline wake-up/sync/whitening/
//                FEC analysis (reference §60).
//
//  All timing-sensitive work stays here; loop() just calls poll().
// ---------------------------------------------------------------------------

enum class RadioMode : uint8_t { IDLE, SCAN, LISTEN, CAPTURE };

// Optional hook so the app can forward burst detections to MQTT diagnostics.
// Called from poll() context (not from an ISR), so it is safe to publish.
typedef void (*BurstCallback)(float freqMHz, int rssiDbm, int floorDbm);

class WavenisRadio {
public:
  // Bring up SPI + CC1101 with the acquisition GFSK config from config.h.
  // Returns false if the chip does not respond (check wiring / 3.3V power).
  bool begin();

  // True if the CC1101 answered on SPI (valid PARTNUM/VERSION).
  bool present() const { return present_; }

  // --- live tuning (applied on the next radio (re)configure) ---
  void setDeviationKHz(float khz);
  void setRxBwKHz(float khz);
  void setDataRateKsps(float ksps);
  void setModulation(uint8_t m);   // 0=2-FSK 1=GFSK 2=OOK 3=4-FSK 4=MSK

  // --- mode control ---
  void startScan(float fStartMHz, float fEndMHz, float stepKHz);
  void startListen(float freqMHz);
  void startCapture(float freqMHz);
  void stop();                     // -> IDLE (radio to sleep)

  // Advance the active mode. Non-blocking; safe to call every loop().
  void poll();

  RadioMode mode() const { return mode_; }
  bool captureActive() const { return mode_ == RadioMode::CAPTURE; }

  // Print current config / a raw CC1101 register dump over Serial.
  void printStatus() const;
  void dumpRegisters() const;

  void setBurstCallback(BurstCallback cb) { burstCb_ = cb; }

private:
  void applyBaseConfig();          // GFSK params + async raw front-end
  void tune(float freqMHz);        // idle -> set freq -> RX (recalibrates)
  int  readRssi() const;

  void pollScan();
  void pollListen();
  void pollCapture();

  bool     present_ = false;
  RadioMode mode_   = RadioMode::IDLE;

  // Tunable radio parameters (hypotheses from config.h by default).
  float deviationKHz_;
  float rxBwKHz_;
  float dataRateKsps_;
  uint8_t modulation_;

  // Scan state.
  float scanFStart_ = 0, scanFEnd_ = 0, scanStepKHz_ = 0;
  float scanFreq_   = 0;            // current channel being sampled
  static constexpr int kMaxChannels = 64;
  int   floor_[kMaxChannels];      // per-channel noise floor (dBm)
  bool  inBurst_[kMaxChannels];    // burst-in-progress latch per channel
  int   channels_ = 0;
  unsigned long lastFloorReport_ = 0;

  // Listen state.
  float listenFreq_ = 0;
  int   listenFloor_ = 0;
  bool  listenInBurst_ = false;
  unsigned long listenBurstStart_ = 0;
  unsigned long lastHeartbeat_ = 0;

  BurstCallback burstCb_ = nullptr;
};

extern WavenisRadio radio;
