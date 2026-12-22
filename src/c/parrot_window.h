#pragma once
#include <pebble.h>

// Drives both the on-screen state label and which idle/talk animation runs.
typedef enum {
  UI_STATE_IDLE,
  UI_STATE_LISTENING,
  UI_STATE_THINKING,
  UI_STATE_SPEAKING,
  UI_STATE_ERROR,
} AppUiState;

// Discrete illustration poses swapped onto the parrot's BitmapLayer.
typedef enum {
  PARROT_POSE_IDLE,
  PARROT_POSE_BLINK,
  PARROT_POSE_TILT,
  PARROT_POSE_SPEAK_1,
  PARROT_POSE_SPEAK_2,
  PARROT_POSE_FLAP,
  PARROT_POSE_HAPPY,
  PARROT_POSE_THINK,
  PARROT_POSE_SAD,
  PARROT_POSE_COUNT,
} ParrotPose;

void parrot_window_push(void);
void parrot_window_destroy(void);

// Registers the single-click handler for BUTTON_ID_SELECT (parrot_window owns
// the window's click config provider; the caller decides whether/how to react,
// e.g. only starting dictation while in UI_STATE_IDLE).
void parrot_window_set_select_handler(void (*handler)(void));

// Single-click handlers for UP (ask-AI) and DOWN (preset-phrase menu). Same
// pattern as SELECT: parrot_window owns the click config; the caller decides
// how to react (e.g. only while UI_STATE_IDLE).
void parrot_window_set_up_handler(void (*handler)(void));
void parrot_window_set_down_handler(void (*handler)(void));

// UP held down: send a dictated message to Claude.
void parrot_window_set_up_long_handler(void (*handler)(void));

// BACK handler. parrot_window overrides the system default so the caller can,
// e.g., return to idle from an error/busy state instead of exiting the app.
void parrot_window_set_back_handler(void (*handler)(void));

// Centralizes UI transitions: the bubble's shape, the button icons and the
// matching pose/animation. IDLE and LISTENING clear the bubble.
void parrot_window_set_state(AppUiState state);
AppUiState parrot_window_get_state(void);

// Swaps the parrot illustration frame. Called by parrot_anim's timers.
void parrot_window_set_pose(ParrotPose pose);

// Shows the parrot chosen in the settings, if that changed.
void parrot_window_apply_bird(void);

// The wings-out poses are not in the idle group; these swap the resident pose
// group to {IDLE, HAPPY, FLAP} for the duration of a flap, then back, so the heap
// never holds more than three poses. Loading is idempotent.
void parrot_window_load_flap_group(void);
void parrot_window_load_idle_group(void);

// Shows `text` in the speech bubble (used for the dictated transcript).
void parrot_window_show_transcript(const char *text);

// Shows `text` as a one-line status/error message in the speech bubble.
void parrot_window_show_message(const char *text);

void parrot_window_clear_bubble(void);
bool parrot_window_bubble_visible(void);

// Goes back to idle but leaves the bubble up for a while, so an answer can still
// be read (and swiped through) after Polly has stopped speaking.
void parrot_window_idle_with_bubble(void);

// Raw touch, forwarded from the app-wide subscription while this window is on top.
bool parrot_window_is_top(void);
void parrot_window_handle_touch(const TouchEvent *event);
