#include "adpcm.h"

static const int8_t INDEX_STEP[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static const int16_t STEPS[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
  73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
  494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
  2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
  11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

void adpcm_decode(AdpcmState *state, const uint8_t *in, uint32_t len, int16_t *out) {
  int32_t predictor = state->predictor;
  int32_t index = state->index;
  for (uint32_t i = 0; i < len * 2; i++) {
    int code = (i & 1) ? in[i / 2] >> 4 : in[i / 2] & 0x0F;
    int32_t step = STEPS[index];
    int32_t diff = step >> 3;
    if (code & 4) { diff += step; }
    if (code & 2) { diff += step >> 1; }
    if (code & 1) { diff += step >> 2; }
    predictor += (code & 8) ? -diff : diff;
    if (predictor > 32767) { predictor = 32767; }
    if (predictor < -32768) { predictor = -32768; }
    index += INDEX_STEP[code & 7];
    if (index < 0) { index = 0; }
    if (index > 88) { index = 88; }
    out[i] = (int16_t)predictor;
  }
  state->predictor = predictor;
  state->index = index;
}
