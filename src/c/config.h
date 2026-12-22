#pragma once
#include <pebble.h>

// Quick-phrase presets (spoken from the DOWN-button menu).
#define CONFIG_PRESET_SLOTS    4
// Per phrase, incl. NUL. Kept in step with TRANSCRIPT_MAX_CHARS (200) so a
// preset can be as long as a dictated phrase -- streaming playback no longer
// caps phrase length, and 64 was silently truncating longer presets mid-word.
// Well within persist's 256-byte string limit.
#define CONFIG_PRESET_BUF_SIZE 201

// Values of the BIRD setting (src/pkjs/config.*.json).
typedef enum {
  CONFIG_BIRD_CLASSIC,
  CONFIG_BIRD_ANIME_RED,
  CONFIG_BIRD_ANIME_BLUE,
  CONFIG_BIRD_COUNT,
} ConfigBird;

// Loads persisted settings (or defaults) into memory. Call once at startup.
void config_load(void);

// AppMessage inbox handler for settings pushed from the phone (Clay).
// Persists changed values; parrot_anim reads them live on its next timer tick.
void config_inbox_received(DictionaryIterator *iter, void *context);

// Decode an integer tuple by its actual type and width. The real phone app packs
// integers at their smallest width, so reading value->int32 blindly picks up
// neighbouring dict bytes -- and the emulator, which always sends 4 bytes, never
// shows it. Shared with polly.c, which decodes the TTS/audio-stream tuples.
int32_t config_tuple_int(const Tuple *t);

bool config_idle_anim_enabled(void);
int config_idle_anim_freq(void);        // 0-100, scales idle animation interval
ConfigBird config_bird(void);           // which parrot plays Polly
int config_speech_volume(void);         // 0-100, passed to speaker_stream_open
bool config_skip_confirm(void);         // use dictated text without asking first

// Quick phrases: count of non-empty presets, and the index-th non-empty phrase
// (compacted -- index 0..count-1, skips blank slots). Returns "" if out of range.
int config_preset_count(void);
const char *config_preset_phrase(int index);
