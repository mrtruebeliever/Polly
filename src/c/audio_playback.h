#pragma once
#include <pebble.h>

// Must match CHUNK_SIZE in src/pkjs/index.js. The phone sends chunk N's bytes
// to land contiguously after chunk N-1 in the ring. Bumped 256 -> 1024:
// throughput is round-trip-latency bound (~45ms/ack), so fewer, larger chunks
// raise effective bytes/sec ~linearly. Must stay well under the inbox (2048)
// once the per-message dict overhead (~30B) is added.
#define AUDIO_CHUNK_SIZE 1024

// The only value of AUDIO_FORMAT: IMA ADPCM (adpcm.h), 16 kHz mono, 8 KB per second.
#define AUDIO_FORMAT_ADPCM_16KHZ 1
#define AUDIO_BYTES_PER_MS 8

// Streamed playback uses a small FIXED ring buffer instead of one malloc sized to
// the whole phrase, so memory use does not depend on its length. It holds the
// compressed sound: 1.5 seconds.
#define AUDIO_RING_BYTES (12 * 1024)

// Bytes to gather before the speaker starts, so a slow first few chunks do not
// starve it. The small amount will do when the link has just shown to be at least
// twice as fast as the sound plays.
#define AUDIO_PREBUFFER_FAST_BYTES (3 * 1024)
#define AUDIO_PREBUFFER_BYTES (6 * 1024)

typedef void (*AudioPlaybackDoneCallback)(bool success);

// Flow control: tells the phone the highest chunk index the watch can currently
// accept (a credit). The watch raises this as it drains the ring, so delivery
// self-throttles to the playback rate and the ring never overflows. Returns
// false if the request couldn't be sent (outbox busy) so the caller can retry.
typedef bool (*AudioRequestCallback)(int up_to_index);

// Begins a streamed playback of `total_len` bytes of ADPCM. The phone may start
// before it has the whole phrase: then `is_exact` is false, `total_len` an estimate,
// and audio_playback_set_total() follows. Allocates only a small ring, not the whole
// phrase. `request_cb` is called immediately with the initial credit and again as the
// ring drains; `done_cb` fires when playback finishes (true) or fails (false). Returns
// false -- with nothing allocated and no callback pending -- if `total_len` is zero or
// the allocation fails.
bool audio_playback_begin(uint32_t total_len, bool is_exact,
                          AudioRequestCallback request_cb,
                          AudioPlaybackDoneCallback done_cb);

// The exact length, once the phone knows it.
void audio_playback_set_total(uint32_t total_len);

// Feeds chunk `chunk_index` into the ring (its bytes land right after the
// previous chunk; the credit scheme guarantees the space). Starts the speaker
// once enough has arrived (see above), pumps audio to it, and raises the
// phone's credit as space frees. Ignored if no playback is in progress.
void audio_playback_append_chunk(uint32_t chunk_index, const uint8_t *data, uint32_t len);

// Cancels any in-progress streamed playback and frees the ring. Does NOT invoke
// the done callback (used for app-level aborts, e.g. a new dictation or BACK).
void audio_playback_abort(void);

// How far the current phrase has got, 0-100 (0 when nothing is playing). Counts
// bytes handed to the speaker, so it runs a fraction of a second ahead of the ear.
int audio_playback_progress(void);

// True once the speaker has been opened, i.e. there is something to hear.
bool audio_playback_is_audible(void);
