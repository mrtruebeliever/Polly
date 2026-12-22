#include "audio_playback.h"
#include "adpcm.h"
#include "config.h"
#include <limits.h>

// The ring is unpacked block by block. speaker_stream_write() takes only what fits in
// the firmware's stream buffer (8 KB, a quarter of a second at 16 kHz 16-bit); what is
// left of a block goes in on the next pump.
#define BLOCK_BYTES 512
#define PUMP_INTERVAL_MS 30

// After running dry, wait for this much before going on: one short pause is less
// disturbing than a stutter on every chunk.
#define REFILL_BYTES (2 * AUDIO_CHUNK_SIZE)

// Re-grant credit to the phone only once roughly half the ring has freed up, so
// we send about one CHUNK_REQUEST per half-ring consumed instead of one per
// chunk (which would double the round trips and halve throughput).
#define GRANT_BATCH_CHUNKS ((AUDIO_RING_BYTES / AUDIO_CHUNK_SIZE) / 2)

// Allocated as one for the duration of a phrase.
typedef struct {
  uint8_t ring[AUDIO_RING_BYTES];
  int16_t block[BLOCK_BYTES * 2];
} Buffers;

static Buffers *s_buffers;
static uint32_t s_block_len;   // bytes of sound in the block
static uint32_t s_block_pos;   // of which handed to the speaker
static AdpcmState s_adpcm;
static bool s_exact;           // s_total is final, not an estimate
static bool s_starved;         // ran dry, gathering REFILL_BYTES
static time_t s_begin_s;
static uint16_t s_begin_ms;
static uint32_t s_total;       // total bytes expected for this phrase
static uint32_t s_received;    // bytes written into the ring (monotonic)
static uint32_t s_played;      // bytes unpacked for the speaker (monotonic)
static bool s_speaker_open;    // speaker_stream_open() has been called
static bool s_playing;         // a playback session is active (ring allocated)
static int s_last_grant;       // highest chunk index granted to the phone so far
static AppTimer *s_pump_timer;
static AudioRequestCallback s_request_cb;
static AudioPlaybackDoneCallback s_done_cb;

// Tears down all session state and frees the ring. Does not touch the speaker
// (callers handle that) or invoke the done callback.
static void prv_reset_state(void) {
  if (s_pump_timer) {
    app_timer_cancel(s_pump_timer);
    s_pump_timer = NULL;
  }
  free(s_buffers);
  s_buffers = NULL;
  s_total = s_received = s_played = 0;
  s_block_len = s_block_pos = 0;
  s_adpcm = (AdpcmState) { 0 };
  s_exact = false;
  s_starved = false;
  s_speaker_open = false;
  s_playing = false;
  s_last_grant = -1;
  s_request_cb = NULL;
  s_done_cb = NULL;
}

// Highest chunk index that still fits under (already-played bytes + ring
// capacity). Raising this as s_played grows is what lets the phone keep sending.
static void prv_recompute_grant(void) {
  if (!s_request_cb) {
    return;
  }
  long grant = (long)((s_played + AUDIO_RING_BYTES) / AUDIO_CHUNK_SIZE) - 1;
  long last = s_exact ? (long)((s_total + AUDIO_CHUNK_SIZE - 1) / AUDIO_CHUNK_SIZE) - 1 : LONG_MAX;
  if (grant > last) {
    grant = last;
  }
  // Batch grants (half a ring at a time) except always release the final index
  // so the tail of a phrase isn't left ungranted.
  if (grant > s_last_grant &&
      (grant - s_last_grant >= (long)GRANT_BATCH_CHUNKS || grant == last)) {
    // Only advance s_last_grant if the request actually went out; a busy outbox
    // returns false and the next pump (20ms) retries the same grant.
    if (s_request_cb((int)grant)) {
      s_last_grant = (int)grant;
    }
  }
}

static void prv_finish_speaker_cb(SpeakerFinishReason reason, void *context) {
  bool success = (reason == SpeakerFinishReasonDone) && (s_played >= s_total);
  AudioPlaybackDoneCallback cb = s_done_cb;
  prv_reset_state();
  if (cb) {
    cb(success);
  }
}

// Unpacks and hands over as much as the speaker will take, then comes back on a timer
// until the last byte is in. After that the stream is closed; the finish callback
// fires when the sound has really ended. A pump unpacks no more than the firmware's
// buffer holds, well under a millisecond's work, so the screen and buttons never wait.
static void prv_pump(void *context) {
  s_pump_timer = NULL;
  if (!s_buffers || !s_speaker_open) {
    return;
  }
  uint32_t avail = s_received - s_played;
  bool all_in = s_exact && s_received >= s_total;
  if (s_starved && (avail >= REFILL_BYTES || all_in)) {
    s_starved = false;
  }

  while (!s_starved) {
    if (s_block_pos == s_block_len) {
      uint32_t pos = s_played % AUDIO_RING_BYTES;
      uint32_t len = s_received - s_played;
      if (len > BLOCK_BYTES) { len = BLOCK_BYTES; }
      if (len > AUDIO_RING_BYTES - pos) { len = AUDIO_RING_BYTES - pos; }  // up to the ring's end
      if (len == 0) {
        break;
      }
      adpcm_decode(&s_adpcm, s_buffers->ring + pos, len, s_buffers->block);
      s_played += len;
      s_block_len = len * 2 * sizeof(int16_t);
      s_block_pos = 0;
    }
    uint32_t want = s_block_len - s_block_pos;
    uint32_t wrote = speaker_stream_write((uint8_t *)s_buffers->block + s_block_pos, want);
    s_block_pos += wrote;
    if (wrote < want) {
      break;   // the speaker has enough for now
    }
  }

  if (s_block_pos == s_block_len && s_played == s_received) {
    if (all_in) {
      speaker_stream_close();
      free(s_buffers);
      s_buffers = NULL;
      return;
    }
    s_starved = true;
  }
  prv_recompute_grant();
  s_pump_timer = app_timer_register(PUMP_INTERVAL_MS, prv_pump, NULL);
}

static void prv_pump_now(void) {
  if (s_pump_timer) {
    app_timer_cancel(s_pump_timer);
    s_pump_timer = NULL;
  }
  prv_pump(NULL);
}

bool audio_playback_begin(uint32_t total_len, bool is_exact,
                          AudioRequestCallback request_cb,
                          AudioPlaybackDoneCallback done_cb) {
  audio_playback_abort();

  if (total_len == 0) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "audio_playback: refusing total_len=0");
    return false;
  }
  s_buffers = malloc(sizeof(Buffers));
  if (!s_buffers) {
    APP_LOG(APP_LOG_LEVEL_ERROR, "audio_playback: malloc(%d) failed (heap free %lu)",
            (int)sizeof(Buffers), (unsigned long)heap_bytes_free());
    return false;
  }

  s_total = total_len;
  s_exact = is_exact;
  s_playing = true;
  s_request_cb = request_cb;
  s_done_cb = done_cb;
  time_ms(&s_begin_s, &s_begin_ms);

  // Release the first window of credit (as many chunks as the ring can hold).
  prv_recompute_grant();
  return true;
}

// Enough gathered to start the speaker?
static bool prv_ready_to_start(void) {
  if (s_received >= AUDIO_PREBUFFER_BYTES || (s_exact && s_received >= s_total)) {
    return true;
  }
  if (s_received < AUDIO_PREBUFFER_FAST_BYTES) {
    return false;
  }
  time_t now_s;
  uint16_t now_ms;
  time_ms(&now_s, &now_ms);
  int32_t elapsed_ms = (int32_t)(now_s - s_begin_s) * 1000 + now_ms - s_begin_ms;
  return elapsed_ms >= 0 && s_received >= (uint32_t)elapsed_ms * 2 * AUDIO_BYTES_PER_MS;
}

// Starts the speaker when it is time, then hands over whatever is queued.
static void prv_start_or_pump(void) {
  if (s_speaker_open) {
    // While waiting for the speaker the timer does the work; when starved, go now.
    if (!s_pump_timer || s_starved) {
      prv_pump_now();
    }
    return;
  }
  if (!prv_ready_to_start()) {
    return;
  }
  if (speaker_get_status() != SpeakerStatusIdle) {
    speaker_stop();
  }
  if (!speaker_stream_open(SpeakerPcmFormat_16kHz_16bit, (uint8_t)config_speech_volume())) {
    APP_LOG(APP_LOG_LEVEL_ERROR, "audio_playback: speaker_stream_open failed");
    AudioPlaybackDoneCallback cb = s_done_cb;
    prv_reset_state();
    if (cb) {
      cb(false);
    }
    return;
  }
  speaker_set_finish_callback(prv_finish_speaker_cb, NULL);
  s_speaker_open = true;
  prv_pump_now();
}

void audio_playback_set_total(uint32_t total_len) {
  if (!s_buffers || s_exact) {
    return;
  }
  s_total = total_len;
  s_exact = true;
  prv_recompute_grant();
  prv_start_or_pump();
}

void audio_playback_append_chunk(uint32_t chunk_index, const uint8_t *data, uint32_t len) {
  if (!s_buffers || !data || !s_playing) {
    return;
  }

  // Chunks arrive strictly in order; their bytes land right after the previous
  // ones. A mismatch means a dropped/reordered message -- bail rather than write
  // at the wrong offset (which would play as noise).
  uint64_t expected_offset = (uint64_t)chunk_index * AUDIO_CHUNK_SIZE;
  if (expected_offset != s_received) {
    APP_LOG(APP_LOG_LEVEL_WARNING,
            "audio_playback: out-of-order chunk %lu (expected offset %lu, have %lu) -- ignoring",
            (unsigned long)chunk_index, (unsigned long)expected_offset,
            (unsigned long)s_received);
    return;
  }
  if (s_received - s_played + len > AUDIO_RING_BYTES) {
    APP_LOG(APP_LOG_LEVEL_ERROR,
            "audio_playback: ring overflow (credit bug) -- dropping chunk %lu",
            (unsigned long)chunk_index);
    return;
  }

  uint32_t pos = s_received % AUDIO_RING_BYTES;
  uint32_t to_end = AUDIO_RING_BYTES - pos;
  if (len <= to_end) {
    memcpy(s_buffers->ring + pos, data, len);
  } else {
    memcpy(s_buffers->ring + pos, data, to_end);             // up to the ring's end
    memcpy(s_buffers->ring, data + to_end, len - to_end);    // wrap the remainder
  }
  s_received += len;

  prv_start_or_pump();
}

void audio_playback_abort(void) {
  if (s_speaker_open) {
    speaker_set_finish_callback(NULL, NULL);  // don't fire done_cb on our own stop
    speaker_stop();
  }
  prv_reset_state();
}

int audio_playback_progress(void) {
  if (!s_total) {
    return 0;
  }
  int progress = (uint64_t)s_played * 100 / s_total;
  return progress > 100 ? 100 : progress;   // the total may be an estimate
}

bool audio_playback_is_audible(void) {
  return s_speaker_open;
}
