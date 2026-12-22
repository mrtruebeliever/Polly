#pragma once
#include <stdint.h>

// IMA ADPCM, 4 bits per sample, low nibble first. The encoder is in
// src/pkjs/speech_codec.js; both ends start at zero and keep their state for the
// whole phrase, so there are no block headers.
typedef struct {
  int32_t predictor;
  int32_t index;
} AdpcmState;

// Decodes `len` bytes into `len * 2` samples.
void adpcm_decode(AdpcmState *state, const uint8_t *in, uint32_t len, int16_t *out);
