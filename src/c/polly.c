#include <pebble.h>
#include "config.h"
#include "parrot_window.h"
#include "dictation_flow.h"
#include "audio_playback.h"
#include "phrase_menu_window.h"
#include "polly.h"

// True from the moment we send a TRANSCRIPT until the AUDIO_* round trip ends
// (success, TTS_ERROR, or a transport failure). Lets the inbox dispatcher tell
// a legitimate AUDIO_* message apart from a stray late one after an abort, and
// lets transport-failure handlers know whether they interrupted a TTS request.
static bool s_audio_expected;

// The current round trip is an AI answer: worth leaving on screen afterwards.
static bool s_is_answer;

// From sending a CLAUDE_MESSAGE until its CLAUDE_RESULT, so a late result cannot take
// over the screen.
static bool s_claude_pending;

// Speaking the confirmation that a message went to Claude. Whatever goes wrong with the
// speech, the message has gone: then the confirmation is shown instead of an error.
static bool s_confirming;
static char s_confirmation[48];

#define CLAUDE_UNSURE "Not sure it arrived, check Claude"

static bool round_trip_active(void) {
  return s_audio_expected || s_claude_pending;
}

// A quicker Bluetooth link while a round trip is on its way or about to start. It
// costs power, so back to normal as soon as Polly is done.
static void set_fast_link(bool fast) {
  app_comm_set_sniff_interval(fast ? SNIFF_INTERVAL_REDUCED : SNIFF_INTERVAL_NORMAL);
}

static void show_confirmation(void) {
  parrot_window_show_transcript(s_confirmation);
  parrot_window_idle_with_bubble();
  if (!quiet_time_is_active()) {
    vibes_short_pulse();
  }
}

static void fail(const char *message) {
  s_audio_expected = false;
  s_claude_pending = false;
  set_fast_link(false);
  audio_playback_abort();
  if (s_confirming) {
    s_confirming = false;
    show_confirmation();
    return;
  }
  parrot_window_show_message(message);
  parrot_window_set_state(UI_STATE_ERROR);
  if (!quiet_time_is_active()) {
    vibes_short_pulse();   // the wait can be long enough to have looked away
  }
}

// --- Watchdog -----------------------------------------------------------------
//
// Every wait ends on a message from the phone. If the phone app is killed or goes
// out of range halfway, that message never comes and Polly would think, or hold
// her beak open, forever.
#define WATCHDOG_TICK_MS 1000
#define THINKING_LIMIT_S 55   // the phone's own limits: 25 s for the AI + 20 s for the speech
#define STALLED_LIMIT_S  10   // no new audio played while speaking

static AppTimer *s_watchdog_timer;
static int s_waited_s, s_last_progress;

static void watchdog_tick(void *context) {
  s_watchdog_timer = NULL;
  AppUiState state = parrot_window_get_state();
  if (!round_trip_active() || (state != UI_STATE_THINKING && state != UI_STATE_SPEAKING)) {
    return;
  }
  int progress = state == UI_STATE_SPEAKING ? audio_playback_progress() + 1 : 0;
  if (progress != s_last_progress) {
    s_last_progress = progress;
    s_waited_s = 0;
  }
  if (++s_waited_s > (state == UI_STATE_SPEAKING ? STALLED_LIMIT_S : THINKING_LIMIT_S)) {
    fail(s_claude_pending ? CLAUDE_UNSURE :
         state == UI_STATE_SPEAKING ? "Lost the connection" : "No reply from your phone");
    return;
  }
  s_watchdog_timer = app_timer_register(WATCHDOG_TICK_MS, watchdog_tick, NULL);
}

static void start_watchdog(void) {
  s_waited_s = 0;
  s_last_progress = 0;
  if (!s_watchdog_timer) {
    s_watchdog_timer = app_timer_register(WATCHDOG_TICK_MS, watchdog_tick, NULL);
  }
}

static void begin_round_trip(bool is_answer) {
  s_confirming = false;
  s_claude_pending = false;
  s_is_answer = is_answer;
  set_fast_link(true);
  s_audio_expected = true;
  start_watchdog();
}

// --- Outbound: text -> phone --------------------------------------------------
//
// TRANSCRIPT is spoken verbatim, and so is PHRASE, whose sound the phone keeps for
// next time. QUESTION goes to the AI first; the phone replies with ANSWER (shown in
// the bubble) and then the audio, like for a transcript. CLAUDE_MESSAGE goes to the
// Claude plugin; the phone replies with CLAUDE_RESULT.

#define SEND_RETRY_MS 50
#define SEND_RETRIES 40

static uint32_t s_outgoing_key;
static const char *s_outgoing_text;   // static storage: the transcript or a preset
static int s_send_retries;

// The outbox may still be busy with the WARM_UP message sent just before.
static void try_send_text(void *context) {
  if (!round_trip_active()) {
    return;   // stopped in the meantime
  }
  DictionaryIterator *out;
  AppMessageResult result = app_message_outbox_begin(&out);
  if (result == APP_MSG_BUSY && s_send_retries-- > 0) {
    app_timer_register(SEND_RETRY_MS, try_send_text, NULL);
    return;
  }
  if (result != APP_MSG_OK || dict_write_cstring(out, s_outgoing_key, s_outgoing_text) != DICT_OK ||
      app_message_outbox_send() != APP_MSG_OK) {
    fail("Couldn't reach your phone");
  }
}

static void send_text(uint32_t key, const char *text) {
  s_outgoing_key = key;
  s_outgoing_text = text;
  s_send_retries = SEND_RETRIES;
  try_send_text(NULL);
}

// Text is coming: the phone can open its connections while the user is still talking
// or choosing. Values match src/pkjs/index.js. Nothing depends on it arriving.
#define WARM_UP_SPEECH 1
#define WARM_UP_AI 2

static void warm_up(int what) {
  set_fast_link(true);
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) == APP_MSG_OK) {
    dict_write_int32(out, MESSAGE_KEY_WARM_UP, what);
    app_message_outbox_send();
  }
}

// Flow control for streamed audio: tell the phone the highest chunk index we
// can currently accept. audio_playback raises this as it drains its ring, so
// delivery self-throttles to the playback rate. Returns whether the request
// went out (false on a busy outbox -- audio_playback retries on the next pump).
static bool send_chunk_request(int up_to_index) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) != APP_MSG_OK) {
    return false;
  }
  dict_write_int32(out, MESSAGE_KEY_CHUNK_REQUEST, up_to_index);
  return app_message_outbox_send() == APP_MSG_OK;
}

// --- Speak an arbitrary string (shared by dictation + preset phrases) ---------

static void speak_text(uint32_t key, const char *text) {
  parrot_window_show_transcript(text);
  parrot_window_set_state(UI_STATE_THINKING);
  begin_round_trip(false);
  send_text(key, text);
}

void polly_speak_phrase(const char *text) {
  if (!text || !text[0] || parrot_window_get_state() != UI_STATE_IDLE) {
    return;
  }
  speak_text(MESSAGE_KEY_PHRASE, text);
}

// --- Dictation result ---------------------------------------------------------

static void on_dictation_result(DictationResult result, const char *transcript) {
  switch (result) {
    case DICTATION_RESULT_SUCCESS:
      speak_text(MESSAGE_KEY_TRANSCRIPT, transcript);
      break;

    case DICTATION_RESULT_CANCELLED:
      set_fast_link(false);
      parrot_window_set_state(UI_STATE_IDLE);
      break;

    case DICTATION_RESULT_ERROR:
      fail("Couldn't hear you");
      break;
  }
}

// The text goes to one of the user's Claude chats. The plugin only confirms delivery;
// Claude's reply stays in Claude.
static void on_claude_dictation_result(DictationResult result, const char *transcript) {
  switch (result) {
    case DICTATION_RESULT_SUCCESS:
      parrot_window_show_transcript(transcript);
      parrot_window_set_state(UI_STATE_THINKING);
      set_fast_link(true);
      s_claude_pending = true;
      start_watchdog();
      send_text(MESSAGE_KEY_CLAUDE_MESSAGE, transcript);
      break;

    case DICTATION_RESULT_CANCELLED:
      set_fast_link(false);
      parrot_window_set_state(UI_STATE_IDLE);
      break;

    case DICTATION_RESULT_ERROR:
      fail("Couldn't hear you");
      break;
  }
}

// AI variant: the dictated text is a question -> ask the phone's AI, then speak
// the answer (rather than speaking the question verbatim).
static void on_ai_dictation_result(DictationResult result, const char *transcript) {
  switch (result) {
    case DICTATION_RESULT_SUCCESS:
      parrot_window_show_transcript(transcript);   // show the question while thinking
      parrot_window_set_state(UI_STATE_THINKING);
      begin_round_trip(true);
      send_text(MESSAGE_KEY_QUESTION, transcript);
      break;

    case DICTATION_RESULT_CANCELLED:
      set_fast_link(false);
      parrot_window_set_state(UI_STATE_IDLE);
      break;

    case DICTATION_RESULT_ERROR:
      fail("Couldn't hear you");
      break;
  }
}

// Polly only talks. With the watch's speaker muted (Settings → Sounds &
// Haptics, or Quiet Time) the firmware would play every phrase into silence
// after a full dictation and TTS round trip, so say so up front instead.
static bool speaker_blocked(void) {
  if (!speaker_is_muted()) {
    return false;
  }
  parrot_window_show_message("Watch speaker is muted");
  parrot_window_set_state(UI_STATE_ERROR);
  return true;
}

// A button that starts something works from idle, and straight from an error too:
// pressing it again is the natural way to retry.
static bool ready_to_start(bool needs_speaker) {
  AppUiState state = parrot_window_get_state();
  if (state != UI_STATE_IDLE && state != UI_STATE_ERROR) {
    return false;
  }
  if (needs_speaker && speaker_blocked()) {
    return false;
  }
  parrot_window_set_state(UI_STATE_IDLE);
  return true;
}

// `for_claude`: a message that leaves for good. The text is always checked first, and
// it can go out with the speaker muted; the confirmation is then shown.
static void start_dictation(DictationResultCallback on_result, int warm_up_for, bool for_claude) {
  if (!ready_to_start(!for_claude)) {
    return;
  }
  if (!dictation_flow_is_available()) {
    fail("No mic available");
    return;
  }
  parrot_window_set_state(UI_STATE_LISTENING);
  warm_up(warm_up_for);
  dictation_flow_start(on_result, for_claude);
}

static void stop_and_go_idle(void) {
  s_audio_expected = false;
  s_claude_pending = false;   // a message on its way cannot be recalled; just stop waiting
  s_confirming = false;
  set_fast_link(false);
  audio_playback_abort();
  parrot_window_set_state(UI_STATE_IDLE);
}

// SELECT is the stop button while Polly is busy (parrot_window shows that icon).
static void on_select_pressed(void) {
  AppUiState state = parrot_window_get_state();
  if (state == UI_STATE_THINKING || state == UI_STATE_SPEAKING) {
    stop_and_go_idle();
    return;
  }
  start_dictation(on_dictation_result, WARM_UP_SPEECH, false);
}

static void on_up_pressed(void) {
  start_dictation(on_ai_dictation_result, WARM_UP_SPEECH | WARM_UP_AI, false);
}

static void on_up_held(void) {
  start_dictation(on_claude_dictation_result, WARM_UP_SPEECH, true);
}

static void on_down_pressed(void) {
  if (!ready_to_start(true)) {
    return;
  }
  if (config_preset_count() == 0) {
    fail("Add phrases in Polly's phone settings");
    return;
  }
  warm_up(WARM_UP_SPEECH);
  set_fast_link(false);   // the menu may stay open for a while
  phrase_menu_window_push(polly_speak_phrase);
}

// BACK: from any non-idle state (error, thinking, speaking) return to the idle
// start screen instead of quitting; abort any in-flight audio. A finished answer
// that is still on screen goes first. From idle, BACK exits the app as usual.
static void on_back_pressed(void) {
  if (parrot_window_get_state() == UI_STATE_IDLE && !parrot_window_bubble_visible()) {
    window_stack_pop(true);
    return;
  }
  stop_and_go_idle();
}

// --- Playback completion -------------------------------------------------------

static void on_playback_done(bool success) {
  s_audio_expected = false;
  s_confirming = false;
  set_fast_link(false);
  if (!success) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "polly: playback finished unsuccessfully");
  }
  if (s_is_answer) {
    parrot_window_idle_with_bubble();
  } else {
    parrot_window_set_state(UI_STATE_IDLE);
  }
}

// --- Inbound: AUDIO_* round trip ----------------------------------------------

// Codes from src/pkjs/index.js (ERR_*). Each says what to do about it.
static const char *error_text(int32_t code) {
  switch (code) {
    case 1:  return "Add your speech key in Polly's phone settings";
    case 2:  return "Couldn't get online";
    case 5:  return "Add your Gemini key in Polly's phone settings";
    case 6:  return "Google refused the key or voice, check the settings";
    case 7:  return "Google is busy, try again later";
    default: return "Couldn't speak that";
  }
}

static void handle_tts_error(Tuple *t_error) {
  int32_t code = config_tuple_int(t_error);
  APP_LOG(APP_LOG_LEVEL_WARNING, "polly: TTS_ERROR=%ld", (long)code);
  if (!s_audio_expected) {
    return;   // already stopped by the user
  }
  fail(error_text(code));
}

// AUDIO_TOTAL_LEN comes with AUDIO_FORMAT to announce the sound, or later without it
// to replace an estimated length. AUDIO_DONE is present when the length is exact.
static void handle_audio_length(DictionaryIterator *iter) {
  if (!s_audio_expected) {
    return;
  }
  uint32_t total = (uint32_t)config_tuple_int(dict_find(iter, MESSAGE_KEY_AUDIO_TOTAL_LEN));
  bool is_exact = dict_find(iter, MESSAGE_KEY_AUDIO_DONE) != NULL;
  Tuple *t_format = dict_find(iter, MESSAGE_KEY_AUDIO_FORMAT);
  if (!t_format) {
    if (is_exact) { audio_playback_set_total(total); }
    return;
  }
  // Allocates only a small ring and grants the phone its first window of chunks; the
  // speaker starts once enough has buffered.
  if (config_tuple_int(t_format) == AUDIO_FORMAT_ADPCM_16KHZ &&
      audio_playback_begin(total, is_exact, send_chunk_request, on_playback_done)) {
    parrot_window_set_state(UI_STATE_SPEAKING);
  } else {
    fail("Couldn't speak that");
  }
}

static void handle_audio_chunk(DictionaryIterator *iter) {
  Tuple *t_index = dict_find(iter, MESSAGE_KEY_AUDIO_CHUNK_INDEX);
  Tuple *t_chunk = dict_find(iter, MESSAGE_KEY_AUDIO_CHUNK);
  if (!s_audio_expected || !t_index || !t_chunk) {
    return;
  }
  audio_playback_append_chunk((uint32_t)config_tuple_int(t_index), t_chunk->value->data,
                              t_chunk->length);
}

// --- Inbound: result of a message to Claude --------------------------------------

// Codes from src/pkjs/claude.js.
static const char *claude_error_text(int32_t code) {
  switch (code) {
    case 1:  return "Install the Claude plugin on your phone";
    case 2:  return "Set up the Claude plugin on your phone";
    case 3:  return "Allow it on your phone, then try again";
    case 4:  return CLAUDE_UNSURE;
    case 6:  return "Update the Pebble app on your phone";
    case 7:  return "Claude is busy, try again later";
    default: return "Couldn't reach Claude";
  }
}

static void handle_claude_result(DictionaryIterator *iter, Tuple *t_result) {
  if (!s_claude_pending) {
    return;   // the user stopped waiting
  }
  int32_t code = config_tuple_int(t_result);
  if (code != 0) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "polly: CLAUDE_RESULT=%ld", (long)code);
    fail(claude_error_text(code));
    return;
  }
  // The phone words the confirmation in the language of the voice.
  Tuple *t_answer = dict_find(iter, MESSAGE_KEY_ANSWER);
  strncpy(s_confirmation, t_answer ? t_answer->value->cstring : "Sent to Claude.", sizeof(s_confirmation) - 1);
  if (speaker_is_muted()) {
    stop_and_go_idle();
    show_confirmation();
    return;
  }
  parrot_window_show_transcript(s_confirmation);
  parrot_window_set_state(UI_STATE_THINKING);
  begin_round_trip(false);
  s_confirming = true;
  send_text(MESSAGE_KEY_PHRASE, s_confirmation);
}

// --- AppMessage plumbing -------------------------------------------------------

// One inbox handler serves both the TTS round trip (TRANSCRIPT's reply) and
// Clay settings updates -- they arrive on the same channel, so dispatch on
// whichever keys are present rather than wiring up two separate registrations.
static void inbox_received(DictionaryIterator *iter, void *context) {
  Tuple *t;

  if ((t = dict_find(iter, MESSAGE_KEY_CLAUDE_RESULT))) {
    handle_claude_result(iter, t);
    return;
  }
  if ((t = dict_find(iter, MESSAGE_KEY_TTS_ERROR))) {
    handle_tts_error(t);
    return;
  }
  // The AI's answer text, to show in the bubble while Polly speaks it. Only
  // honoured mid-round-trip so a stray late message can't hijack the bubble.
  if ((t = dict_find(iter, MESSAGE_KEY_ANSWER))) {
    if (s_audio_expected) {
      parrot_window_show_transcript(t->value->cstring);
    }
    return;
  }
  if (dict_find(iter, MESSAGE_KEY_AUDIO_TOTAL_LEN)) {
    handle_audio_length(iter);
    return;
  }
  if (dict_find(iter, MESSAGE_KEY_AUDIO_CHUNK)) {
    handle_audio_chunk(iter);
    return;
  }

  config_inbox_received(iter, context);
  parrot_window_apply_bird();
}

// Not the end of it: the phone sends a message that did not arrive again, and the
// watchdog steps in when that fails too.
static void inbox_dropped(AppMessageResult reason, void *context) {
  APP_LOG(APP_LOG_LEVEL_WARNING, "polly: inbox dropped (%d)", (int)reason);
}

static void outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *context) {
  APP_LOG(APP_LOG_LEVEL_ERROR, "polly: outbox failed (%d)", (int)reason);
  if (s_claude_pending && reason == APP_MSG_SEND_TIMEOUT) {
    fail(CLAUDE_UNSURE);   // it may have arrived, with only the reply lost
  } else if (round_trip_active()) {
    fail("Couldn't reach your phone");
  }
}

// --- App lifecycle --------------------------------------------------------------

// One app-wide subscription powers the touch sensor; the events go to whichever
// window is on top. (The system navigation bridge crashes the app on firmware
// 4.33.1 — see the note in init().)
static void touch_dispatch(const TouchEvent *event, void *context) {
  if (phrase_menu_window_is_top())  { phrase_menu_window_handle_touch(event); }
  else if (parrot_window_is_top())  { parrot_window_handle_touch(event); }
}

static void init(void) {
  // No app_touch_navigation_enable() here: on firmware 4.33.1 the system touch
  // bridge faults inside firmware on the first touch and kills the app. Buttons
  // only until a later firmware fixes it.
  srand(time(NULL));   // the chirp picks a pattern at random (parrot_anim.c)
  config_load();
  dictation_flow_init();
  parrot_window_set_select_handler(on_select_pressed);
  parrot_window_set_up_handler(on_up_pressed);
  parrot_window_set_up_long_handler(on_up_held);
  parrot_window_set_down_handler(on_down_pressed);
  parrot_window_set_back_handler(on_back_pressed);
  parrot_window_push();
  touch_service_subscribe(touch_dispatch, NULL);

  app_message_register_inbox_received(inbox_received);
  app_message_register_inbox_dropped(inbox_dropped);
  app_message_register_outbox_failed(outbox_failed);
  // Larger inbox than a typical settings-only app: AUDIO_CHUNK carries binary
  // PCM payloads alongside the small Clay/transcript tuples.
  app_message_open(2048, 1024);
}

static void deinit(void) {
  audio_playback_abort();
  dictation_flow_deinit();
  parrot_window_destroy();
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
