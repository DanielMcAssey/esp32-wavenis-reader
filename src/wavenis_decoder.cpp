#include "wavenis_decoder.h"

// Placeholder (Phase B/C). The proprietary baseband must be reverse-engineered
// from raw captures before there is any application payload to parse, so this
// always reports "not decoded". See wavenis_decoder.h for the target pipeline.
WavenisReading wavenisDecode(const std::vector<uint8_t> &appPayload) {
  WavenisReading r;
  r.valid = false;
  r.raw = appPayload;
  return r;
}
