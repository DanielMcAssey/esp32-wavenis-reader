// Bit-slicer + dt-histogram halves of the CAPTURE/HUNT burst engine.
// Split out of wavenis_radio.cpp purely to keep files navigable; still one
// WavenisRadio class (see wavenis_radio.h), just defined across translation
// units.
#include "wavenis_radio.h"

#include <string.h>

// --- bit-slicer ----------------------------------------------------------
//  Reconstructs a byte stream from burst edges by sampling the held level
//  once per hypothesized chip period (bit period for NRZ, half a bit for the
//  Manchester family). Purely a visualization aid: if the data-rate/line-
//  coding hypothesis is wrong the output is meaningless, so raw edges ('E'/
//  'P' lines) are always available alongside it as ground truth.

void WavenisRadio::bitSliceStart() {
  uint32_t bitUs = (dataRateKsps_ > 0.0f) ? (uint32_t)(1000.0f / dataRateKsps_ + 0.5f) : 0;
  bitPeriodUs_   = bitUs;
  chipPeriodUs_  = (lineCode_ != LineCode::NRZ && bitUs >= 2) ? (bitUs / 2) : bitUs;
  nextBitTimeUs_ = 0;
  bitPrevValid_  = false;
  bitAccum_      = 0;
  bitCount_      = 0;
  hexLineLen_    = 0;
  manchesterHaveFirstChip_ = false;
  manchesterChipPairs_     = 0;
  manchesterViolations_    = 0;
  diffPrevChip_            = 0;
  diffPrevChipValid_       = false;
}

void WavenisRadio::bitSliceFeed(uint32_t ts, uint8_t lv) {
  if (chipPeriodUs_ == 0) return;   // rate hypothesis unusable, skip reconstruction

  if (!bitPrevValid_) {
    bitPrevValid_  = true;
    bitPrevLevel_  = lv;
    nextBitTimeUs_ = ts + chipPeriodUs_;
    return;
  }

  // The signal held bitPrevLevel_ from the previous edge until ts; sample it
  // at every chip boundary that falls in that span.
  while ((int32_t)(ts - nextBitTimeUs_) >= 0) {
    bitSliceEmit(bitPrevLevel_);
    nextBitTimeUs_ += chipPeriodUs_;
  }
  bitPrevLevel_ = lv;
}

void WavenisRadio::bitSliceEmit(uint8_t lvl) {
  if (bitInvert_) lvl ^= 1;

  if (lineCode_ == LineCode::NRZ) {
    appendBit(lvl);
    return;
  }

  // Manchester family: pair up chips (bit period = 2 chips). A validly
  // clocked signal always transitions mid-bit; c0==c1 is a violation and is
  // dropped rather than guessed.
  if (!manchesterHaveFirstChip_) {
    manchesterFirstChip_    = lvl;
    manchesterHaveFirstChip_ = true;
    return;
  }
  manchesterChipPairs_++;
  uint8_t c0 = manchesterFirstChip_;
  uint8_t c1 = lvl;
  manchesterHaveFirstChip_ = false;
  if (c0 == c1) {
    manchesterViolations_++;
    diffPrevChipValid_ = false;   // clock lost; resync boundary detection
    return;
  }

  if (lineCode_ == LineCode::MANCHESTER) {
    appendBit(c0 == 0 ? 1 : 0);
    return;
  }

  // DIFF_MANCHESTER: bit value is encoded by whether the level changes at the
  // bit BOUNDARY relative to the previous bit's trailing chip - not by the
  // (always-present) mid-bit transition direction. Convention here: a
  // boundary transition = 0, no transition = 1. This mapping is itself an
  // unverified hypothesis - try `set invert` if the bytes look scrambled.
  uint8_t bit = 1;
  if (diffPrevChipValid_ && c0 != diffPrevChip_) bit = 0;
  diffPrevChip_      = c1;
  diffPrevChipValid_ = true;
  appendBit(bit);
}

void WavenisRadio::appendBit(uint8_t bit) {
  if (bitOrder_ == BitOrder::MSB_FIRST) {
    bitAccum_ = (uint8_t)((bitAccum_ << 1) | (bit & 1));
  } else {
    bitAccum_ = (uint8_t)((bitAccum_ >> 1) | ((bit & 1) << 7));
  }
  if (++bitCount_ == 8) {
    hexLine_[hexLineLen_++] = bitAccum_;
    if (burstFirstBytesLen_ < kFirstBytesN) burstFirstBytes_[burstFirstBytesLen_++] = bitAccum_;
    bitAccum_ = 0;
    bitCount_ = 0;
    if (hexLineLen_ == kHexLineBytes) bitSliceFlushLine();
  }
}

void WavenisRadio::bitSliceFlushLine() {
  if (hexLineLen_ == 0) return;
  Serial.print("H");
  for (uint8_t i = 0; i < hexLineLen_; i++) Serial.printf(" %02X", hexLine_[i]);
  Serial.println();
  hexLineLen_ = 0;
}

void WavenisRadio::bitSliceEnd() {
  bitSliceFlushLine();   // trailing partial byte (< 8 bits) is dropped, not enough to reconstruct
}

void WavenisRadio::printManchesterStats() const {
  if (manchesterChipPairs_ == 0) return;
  float pct = 100.0f * manchesterViolations_ / manchesterChipPairs_;
  Serial.printf("[%s] manchester-family: %lu/%lu chip-pairs invalid (%.1f%%)\n",
                modeTag(), (unsigned long)manchesterViolations_,
                (unsigned long)manchesterChipPairs_, pct);
}

// --- dt histogram --------------------------------------------------------
//  Buckets raw edge-to-edge gaps so the true symbol period can be read off
//  empirically (dominant bucket / harmonics) instead of only guessing from
//  the WAVENIS_DATARATE_KSPS hypothesis. Split into an "early" window (near
//  burst start, covering a long wake-up preamble) and a "late" window (the
//  rest), since preamble and payload need not share a symbol rate.

void WavenisRadio::dtHistReset() {
  memset((void *)dtHistPre_, 0, sizeof(dtHistPre_));
  memset((void *)dtHistPost_, 0, sizeof(dtHistPost_));
  dtOverflowPre_  = 0;
  dtOverflowPost_ = 0;
}

void WavenisRadio::dtHistFeed(uint32_t dt, uint32_t ts) {
  if (dt == 0) return;
  // Signed diff so pre-trigger edges (ts before captureBurstStartUs_) fall
  // through to the "early" window instead of wrapping to a huge unsigned gap.
  int32_t elapsed = (int32_t)(ts - captureBurstStartUs_);
  bool pre = elapsed < (int32_t)kDtWindowSplitUs;

  uint16_t *hist = pre ? dtHistPre_ : dtHistPost_;
  uint32_t *ovf  = pre ? &dtOverflowPre_ : &dtOverflowPost_;

  uint32_t b = dt / kDtBucketWidthUs;
  if (b >= (uint32_t)kDtNumBuckets) {
    (*ovf)++;
    return;
  }
  if (hist[b] < 0xFFFF) hist[b]++;
}

void WavenisRadio::dtHistPrintWindow(const char *label, const uint16_t *hist, uint32_t overflow) const {
  int topIdx[5] = {-1, -1, -1, -1, -1};
  for (int b = 0; b < kDtNumBuckets; b++) {
    uint16_t c = hist[b];
    if (c == 0) continue;
    for (int i = 0; i < 5; i++) {
      if (topIdx[i] == -1 || c > hist[topIdx[i]]) {
        for (int j = 4; j > i; j--) topIdx[j] = topIdx[j - 1];
        topIdx[i] = b;
        break;
      }
    }
  }
  Serial.printf("[%s] dt histogram %s (top, us x count):", modeTag(), label);
  for (int i = 0; i < 5; i++) {
    if (topIdx[i] < 0) break;
    Serial.printf(" %ux%u", topIdx[i] * kDtBucketWidthUs, hist[topIdx[i]]);
  }
  if (overflow) {
    Serial.printf("  (+%lu >%dus)", (unsigned long)overflow, kDtNumBuckets * kDtBucketWidthUs);
  }
  Serial.println();
}

void WavenisRadio::dtHistPrintTop() const {
  char labelPre[16], labelPost[16];
  snprintf(labelPre,  sizeof(labelPre),  "first %lums", (unsigned long)(kDtWindowSplitUs / 1000));
  snprintf(labelPost, sizeof(labelPost), "after %lums",  (unsigned long)(kDtWindowSplitUs / 1000));
  dtHistPrintWindow(labelPre,  dtHistPre_,  dtOverflowPre_);
  dtHistPrintWindow(labelPost, dtHistPost_, dtOverflowPost_);
}
