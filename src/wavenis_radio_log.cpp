// Burst log (RAM ring + optional LittleFS mirror) half of WavenisRadio.
// Split out of wavenis_radio.cpp purely to keep files navigable; still one
// WavenisRadio class (see wavenis_radio.h), just defined across translation
// units.
#include "wavenis_radio.h"

#include <FS.h>
#include <LittleFS.h>

#include <string.h>

#include "config.h"

// --- burst log (RAM ring + optional LittleFS mirror) ---------------------
//  Both now carry the FULL per-burst bit-sliced byte stream (up to
//  kFirstBytesN bytes), not a short preview, so an unattended multi-hour
//  `hunt` session leaves enough evidence for offline analysis even if nobody
//  was watching the live serial output. /wavenis_log.txt grows by up to ~3
//  bytes of text per captured byte per burst, so it is capped at
//  WAVENIS_LOG_MAX_BYTES: once it hits that size it's rotated to
//  /wavenis_log.txt.1 (one prior generation kept) and a fresh file started -
//  bounded flash usage, no silent write failures on long unattended runs.
//  `log flash` prints both generations; `log clear` removes both.

void WavenisRadio::logAppend(float freqMHz, int rssiDbm, int floorDbm) {
  BurstLogEntry &e = burstLog_[burstLogHead_];
  e.tsMs     = captureBurstStartMs_;
  e.freqMHz  = freqMHz;
  e.rssi     = rssiDbm;
  e.floorDbm = floorDbm;
  e.durMs    = millis() - captureBurstStartMs_;
  e.edges    = captureBurstEdges_;
  e.hexLen   = burstFirstBytesLen_;
  memcpy(e.hex, burstFirstBytes_, burstFirstBytesLen_);
  burstLogHead_ = (burstLogHead_ + 1) % kBurstLogN;
  burstLogCount_++;

  if (flashLogEnabled_) {
    flashLogAppend(e.tsMs, e.freqMHz, e.rssi, e.floorDbm, e.durMs, e.edges, e.hex, e.hexLen);
  }
}

void WavenisRadio::printBurstLog() const {
  int n     = (burstLogCount_ < (uint32_t)kBurstLogN) ? (int)burstLogCount_ : kBurstLogN;
  int start = (burstLogCount_ < (uint32_t)kBurstLogN) ? 0 : burstLogHead_;
  Serial.printf("[log] %d burst(s) in RAM (of %lu total this session, full capture up to %d bytes each):\n",
                n, (unsigned long)burstLogCount_, kFirstBytesN);
  for (int i = 0; i < n; i++) {
    const BurstLogEntry &e = burstLog_[(start + i) % kBurstLogN];
    Serial.printf("  t=%lums f=%.3f rssi=%d floor=%d dur=%lums edges=%lu bytes=%u hex=",
                  e.tsMs, e.freqMHz, e.rssi, e.floorDbm, e.durMs, (unsigned long)e.edges, e.hexLen);
    for (uint16_t j = 0; j < e.hexLen; j++) Serial.printf("%02X ", e.hex[j]);
    Serial.println();
  }
}

void WavenisRadio::flashLogRotateIfNeeded() {
  File f = LittleFS.open("/wavenis_log.txt", "r");
  if (!f) return;
  size_t sz = f.size();
  f.close();
  if (sz < WAVENIS_LOG_MAX_BYTES) return;

  LittleFS.remove("/wavenis_log.txt.1");
  LittleFS.rename("/wavenis_log.txt", "/wavenis_log.txt.1");
  Serial.printf("[flash] /wavenis_log.txt reached %u bytes - rotated to .1\n", (unsigned)sz);
}

void WavenisRadio::flashLogAppend(unsigned long tsMs, float freqMHz, int rssiDbm, int floorDbm,
                                   unsigned long durMs, uint32_t edges,
                                   const uint8_t *hex, uint16_t hexLen) {
  flashLogRotateIfNeeded();

  File f = LittleFS.open("/wavenis_log.txt", "a");
  if (!f) {
    Serial.println("[flash] append failed");
    return;
  }
  f.printf("t=%lu f=%.3f rssi=%d floor=%d dur=%lu edges=%lu bytes=%u hex=",
           tsMs, freqMHz, rssiDbm, floorDbm, durMs, (unsigned long)edges, hexLen);
  for (uint16_t j = 0; j < hexLen; j++) f.printf("%02X ", hex[j]);
  f.println();
  f.close();
}

void WavenisRadio::dumpFlashLog() const {
  if (!flashLogEnabled_) {
    Serial.println("[flash] not mounted");
    return;
  }
  File old = LittleFS.open("/wavenis_log.txt.1", "r");
  if (old) {
    Serial.printf("[flash] /wavenis_log.txt.1 (previous generation, %u bytes):\n", (unsigned)old.size());
    while (old.available()) Serial.write(old.read());
    old.close();
  }
  File f = LittleFS.open("/wavenis_log.txt", "r");
  if (!f) {
    Serial.println("[flash] no current log file yet");
    return;
  }
  Serial.printf("[flash] /wavenis_log.txt (%u bytes):\n", (unsigned)f.size());
  while (f.available()) Serial.write(f.read());
  f.close();
}

void WavenisRadio::clearFlashLog() {
  if (!flashLogEnabled_) {
    Serial.println("[flash] not mounted");
    return;
  }
  LittleFS.remove("/wavenis_log.txt");
  LittleFS.remove("/wavenis_log.txt.1");
  Serial.println("[flash] log cleared");
}
