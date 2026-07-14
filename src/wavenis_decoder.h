#pragma once

#include <Arduino.h>
#include <vector>

// ---------------------------------------------------------------------------
//  Wavenis application decoder - PLACEHOLDER (Phase B/C).
//
//  This does nothing useful yet. Wavenis is a proprietary FHSS baseband whose
//  wake-up pattern, sync word, line coding, whitening, interleaver, FEC, radio
//  frame and integrity check are all still unknown (see
//  wavenis_868_technical_reference.md, §42-§56). Until raw captures from
//  wavenis_radio's CAPTURE mode let us reconstruct that pipeline offline, there
//  is nothing to decode.
//
//  The type and entry point exist now so main.cpp is already shaped for the
//  eventual reader and the future MQTT reading-publish path has something to
//  target.
//
//  Target decode pipeline (reference §60), to be implemented in software once
//  the parameters are measured:
//
//      raw symbols (from CAPTURE)
//        -> wake-up detection
//        -> sync search
//        -> packet extraction
//        -> dewhitening
//        -> deinterleaving
//        -> FEC decoding
//        -> MAC parsing (6-byte src/dst address, length, sequence)
//        -> integrity validation
//        -> application payload  (e.g. 0x01->0x81 current value, reference §30-§31)
//        -> WavenisReading
// ---------------------------------------------------------------------------

struct WavenisReading {
  bool     valid = false;               // true once a frame decodes + validates
  uint8_t  address[6] = {0};            // 6-byte Wavenis radio address (reference §7-§8)
  uint8_t  appCommand = 0;              // application response byte (e.g. 0x81)
  uint32_t currentValue = 0;            // raw counter/index (scaling is profile-specific)
  uint8_t  status = 0;                  // application status / alarm bits (reference §37)
  // Unknown/extra bytes are preserved for analysis rather than discarded.
  std::vector<uint8_t> raw;
};

// Attempt to decode a (hypothetical) recovered application payload. Returns a
// reading with valid=false until the baseband pipeline above is implemented.
WavenisReading wavenisDecode(const std::vector<uint8_t> &appPayload);
