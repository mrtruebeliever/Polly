#include "parrot_window.h"
#include "touch_nav.h"
#include "parrot_anim.h"
#include "audio_playback.h"
#include "config.h"

// Sprite geometry, printed by resources/images/gen_art.py. Poses with folded wings
// are cropped to the bird and drawn at its folded_x (BIRDS); the wings-out ones span the
// whole width.
#define BIRD_W 166
#define BIRD_H 181

#define BIRD_Y 46          // resting, just below the canopy
#define BIRD_Y_BUBBLE 82   // ducked down to make room for the bubble
#define DUCK_MS 180

#define BUBBLE_X 4
#define BUBBLE_BOTTOM 86   // the bubble grows upwards from here
#define BUBBLE_PAD_X 8
#define BUBBLE_PAD_Y 5
#define BUBBLE_RADIUS 8
// Gothic keeps its spare room above the letters. Shifting the text up by it centres
// the lines, and keeps the tails of the line above out of the clip when scrolled.
#define TEXT_LIFT 4
#define TAIL_H 16
#define BUBBLE_BUF_SIZE 1024   // an AI answer of 200 tokens, the phone's limit, fits

#define CLOCK_H 34

#define HINTS_MS 4000      // how long the button names stay up after launch
#define LINGER_MS 12000    // how long an answer stays up after it was spoken
#define BUBBLE_TICK_MS 250

static Window *s_window;
static BitmapLayer *s_bg_layer;
static GBitmap *s_bg_bitmap;

static Layer *s_bird_layer;
static GBitmap *s_pose_bitmap;   // borrowed from s_poses
static Animation *s_duck_animation;

static TextLayer *s_clock_layer;
static char s_clock_buf[8];

static Layer *s_bubble_layer;    // box and tail
static Layer *s_bubble_clip;     // the lines that are visible
static TextLayer *s_bubble_text; // all lines, moved up inside the clip to scroll
static char s_bubble_buf[BUBBLE_BUF_SIZE];
static GRect s_bubble_box;
static int s_line_h, s_lines, s_visible_lines, s_top_line;
static int s_dots;               // thought bubble: how many of the three puffs show
static AppTimer *s_bubble_timer;
static AppTimer *s_linger_timer;

static Layer *s_hints_layer;
static AppTimer *s_hints_timer;

static ActionBarLayer *s_action_bar;
static GBitmap *s_icon_ask, *s_icon_talk, *s_icon_phrases, *s_icon_stop;

static AppUiState s_state = UI_STATE_IDLE;
static void (*s_select_handler)(void);
static void (*s_up_handler)(void);
static void (*s_up_long_handler)(void);
static void (*s_down_handler)(void);
static void (*s_back_handler)(void);

// --- Pose bitmaps: loaded in small per-state groups, never all at once -------
//
// 4-bit palettised, so 10 KB for a folded pose and 15 KB with the wings out; the
// backdrop takes 19 KB. All nine poses together would still crowd out the audio
// ring and the AppMessage buffers on emery's ~128 KB heap, so only the poses the
// current state can show are resident.
typedef enum {
  POSE_GROUP_NONE,
  POSE_GROUP_IDLE,
  POSE_GROUP_FLAP,     // transient: idle wing-flap and the reaction to a tap
  POSE_GROUP_SPEAK,
  POSE_GROUP_THINK,
  POSE_GROUP_ERROR,
} PoseGroup;

static GBitmap *s_poses[PARROT_POSE_COUNT];
static PoseGroup s_pose_group = POSE_GROUP_NONE;
static ParrotPose s_pose;       // the one on screen
static ConfigBird s_bird;       // whose poses are loaded

static bool prv_group_has(PoseGroup group, ParrotPose pose) {
  switch (group) {
    case POSE_GROUP_IDLE:
      return pose == PARROT_POSE_IDLE || pose == PARROT_POSE_BLINK || pose == PARROT_POSE_TILT;
    case POSE_GROUP_FLAP:
      return pose == PARROT_POSE_IDLE || pose == PARROT_POSE_HAPPY || pose == PARROT_POSE_FLAP;
    case POSE_GROUP_SPEAK:
      return pose == PARROT_POSE_IDLE || pose == PARROT_POSE_SPEAK_1 || pose == PARROT_POSE_SPEAK_2;
    case POSE_GROUP_THINK: return pose == PARROT_POSE_THINK;
    case POSE_GROUP_ERROR: return pose == PARROT_POSE_SAD;
    default:               return false;
  }
}

// The parrots to choose from (setting BIRD), all with the same poses and frame size.
typedef struct {
  int16_t folded_x;
  uint32_t poses[PARROT_POSE_COUNT];
} Bird;

static const Bird BIRDS[CONFIG_BIRD_COUNT] = {
  [CONFIG_BIRD_CLASSIC] = {
    .folded_x = 22,
    .poses = {
      [PARROT_POSE_IDLE] = RESOURCE_ID_IMG_PARROT_IDLE,
      [PARROT_POSE_BLINK] = RESOURCE_ID_IMG_PARROT_BLINK,
      [PARROT_POSE_TILT] = RESOURCE_ID_IMG_PARROT_TILT,
      [PARROT_POSE_SPEAK_1] = RESOURCE_ID_IMG_PARROT_SPEAK_1,
      [PARROT_POSE_SPEAK_2] = RESOURCE_ID_IMG_PARROT_SPEAK_2,
      [PARROT_POSE_FLAP] = RESOURCE_ID_IMG_PARROT_FLAP,
      [PARROT_POSE_HAPPY] = RESOURCE_ID_IMG_PARROT_HAPPY,
      [PARROT_POSE_THINK] = RESOURCE_ID_IMG_PARROT_THINK,
      [PARROT_POSE_SAD] = RESOURCE_ID_IMG_PARROT_SAD,
    },
  },
  [CONFIG_BIRD_ANIME_RED] = {
    .folded_x = 24,
    .poses = {
      [PARROT_POSE_IDLE] = RESOURCE_ID_IMG_ANIME_RED_IDLE,
      [PARROT_POSE_BLINK] = RESOURCE_ID_IMG_ANIME_RED_BLINK,
      [PARROT_POSE_TILT] = RESOURCE_ID_IMG_ANIME_RED_TILT,
      [PARROT_POSE_SPEAK_1] = RESOURCE_ID_IMG_ANIME_RED_SPEAK_1,
      [PARROT_POSE_SPEAK_2] = RESOURCE_ID_IMG_ANIME_RED_SPEAK_2,
      [PARROT_POSE_FLAP] = RESOURCE_ID_IMG_ANIME_RED_FLAP,
      [PARROT_POSE_HAPPY] = RESOURCE_ID_IMG_ANIME_RED_HAPPY,
      [PARROT_POSE_THINK] = RESOURCE_ID_IMG_ANIME_RED_THINK,
      [PARROT_POSE_SAD] = RESOURCE_ID_IMG_ANIME_RED_SAD,
    },
  },
  [CONFIG_BIRD_ANIME_BLUE] = {
    .folded_x = 24,
    .poses = {
      [PARROT_POSE_IDLE] = RESOURCE_ID_IMG_ANIME_BLUE_IDLE,
      [PARROT_POSE_BLINK] = RESOURCE_ID_IMG_ANIME_BLUE_BLINK,
      [PARROT_POSE_TILT] = RESOURCE_ID_IMG_ANIME_BLUE_TILT,
      [PARROT_POSE_SPEAK_1] = RESOURCE_ID_IMG_ANIME_BLUE_SPEAK_1,
      [PARROT_POSE_SPEAK_2] = RESOURCE_ID_IMG_ANIME_BLUE_SPEAK_2,
      [PARROT_POSE_FLAP] = RESOURCE_ID_IMG_ANIME_BLUE_FLAP,
      [PARROT_POSE_HAPPY] = RESOURCE_ID_IMG_ANIME_BLUE_HAPPY,
      [PARROT_POSE_THINK] = RESOURCE_ID_IMG_ANIME_BLUE_THINK,
      [PARROT_POSE_SAD] = RESOURCE_ID_IMG_ANIME_BLUE_SAD,
    },
  },
};

// Frees what the new group does not need first, then loads what is missing.
static void prv_load_pose_group(PoseGroup group) {
  if (s_pose_group == group) {
    return;
  }
  s_pose_group = group;
  for (int i = 0; i < PARROT_POSE_COUNT; i++) {
    if (s_poses[i] && !prv_group_has(group, i)) {
      if (s_pose_bitmap == s_poses[i]) { s_pose_bitmap = NULL; }
      gbitmap_destroy(s_poses[i]);
      s_poses[i] = NULL;
    }
  }
  for (int i = 0; i < PARROT_POSE_COUNT; i++) {
    if (!s_poses[i] && prv_group_has(group, i)) {
      s_poses[i] = gbitmap_create_with_resource(BIRDS[s_bird].poses[i]);
    }
  }
}

static PoseGroup prv_pose_group_for_state(AppUiState state) {
  switch (state) {
    case UI_STATE_SPEAKING: return POSE_GROUP_SPEAK;
    case UI_STATE_THINKING: return POSE_GROUP_THINK;
    case UI_STATE_ERROR:    return POSE_GROUP_ERROR;
    default:                return POSE_GROUP_IDLE;
  }
}

void parrot_window_set_pose(ParrotPose pose) {
  if (!s_bird_layer || !s_poses[pose]) {
    return;
  }
  s_pose = pose;
  s_pose_bitmap = s_poses[pose];
  layer_mark_dirty(s_bird_layer);
}

// Another parrot chosen in the settings: same pose, other feathers.
void parrot_window_apply_bird(void) {
  if (s_bird == config_bird()) {
    return;
  }
  PoseGroup group = s_pose_group;
  prv_load_pose_group(POSE_GROUP_NONE);
  s_bird = config_bird();
  prv_load_pose_group(group);
  parrot_window_set_pose(s_pose);
}

void parrot_window_load_flap_group(void) {
  prv_load_pose_group(POSE_GROUP_FLAP);
  parrot_window_set_pose(PARROT_POSE_IDLE);
}

void parrot_window_load_idle_group(void) {
  prv_load_pose_group(POSE_GROUP_IDLE);
  parrot_window_set_pose(PARROT_POSE_IDLE);
}

static void prv_bird_update_proc(Layer *layer, GContext *ctx) {
  if (!s_pose_bitmap) {
    return;
  }
  GRect frame = gbitmap_get_bounds(s_pose_bitmap);
  frame.origin.x = frame.size.w < BIRD_W ? BIRDS[s_bird].folded_x : 0;
  graphics_context_set_compositing_mode(ctx, GCompOpSet);
  graphics_draw_bitmap_in_rect(ctx, s_pose_bitmap, frame);
}

static void prv_duck_stopped(Animation *animation, bool finished, void *context) {
  if (s_duck_animation == animation) { s_duck_animation = NULL; }
}

// Slides the bird between its resting place and the lower one under a bubble.
static void prv_move_bird(int16_t y) {
  GRect from = layer_get_frame(s_bird_layer);
  GRect to = GRect(0, y, BIRD_W, BIRD_H);
  if (s_duck_animation) {
    animation_unschedule(s_duck_animation);
    s_duck_animation = NULL;
  }
  if (from.origin.y == y) {
    return;
  }
  PropertyAnimation *move = property_animation_create_layer_frame(s_bird_layer, &from, &to);
  if (!move) {
    layer_set_frame(s_bird_layer, to);
    return;
  }
  s_duck_animation = property_animation_get_animation(move);
  animation_set_duration(s_duck_animation, DUCK_MS);
  animation_set_curve(s_duck_animation, AnimationCurveEaseOut);
  animation_set_handlers(s_duck_animation, (AnimationHandlers) { .stopped = prv_duck_stopped }, NULL);
  animation_schedule(s_duck_animation);
}

// --- Clock ------------------------------------------------------------------

static void prv_update_clock(struct tm *tick_time, TimeUnits units) {
  strftime(s_clock_buf, sizeof(s_clock_buf), clock_is_24h_style() ? "%H:%M" : "%I:%M", tick_time);
  bool drop_zero = !clock_is_24h_style() && s_clock_buf[0] == '0';
  text_layer_set_text(s_clock_layer, s_clock_buf + (drop_zero ? 1 : 0));
}

// --- Button names, shown briefly after launch -------------------------------

static void prv_hints_update_proc(Layer *layer, GContext *ctx) {
  static const char *NAMES[] = { "Ask AI", "Repeat", "Phrases" };
  GRect bounds = layer_get_bounds(layer);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  for (int i = 0; i < 3; i++) {
    GSize text = graphics_text_layout_get_content_size(NAMES[i], font, bounds, GTextOverflowModeFill,
                                                       GTextAlignmentLeft);
    // The action bar centres its icons at 1/4, 1/2 and 3/4 of the height, give
    // or take a few pixels.
    int cy = bounds.size.h / 2 + (i - 1) * 60;
    GRect box = GRect(bounds.size.w - text.w - 16, cy - 13, text.w + 12, 26);
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, grect_inset(box, GEdgeInsets(-2)), 7, GCornersAll);
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_rect(ctx, box, 5, GCornersAll);
    graphics_context_set_text_color(ctx, GColorBlack);
    graphics_draw_text(ctx, NAMES[i], font, GRect(box.origin.x, cy - 13, box.size.w, 24),
                       GTextOverflowModeFill, GTextAlignmentCenter, NULL);
  }
}

static void prv_hide_hints(void *context) {
  if (context == NULL && s_hints_timer) {
    app_timer_cancel(s_hints_timer);
  }
  s_hints_timer = NULL;
  if (s_hints_layer) { layer_set_hidden(s_hints_layer, true); }
}

// --- Bubble -----------------------------------------------------------------

static void prv_bubble_update_proc(Layer *layer, GContext *ctx) {
  const GRect box = s_bubble_box;
  const int bottom = box.origin.y + box.size.h;
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, box, BUBBLE_RADIUS, GCornersAll);

  if (s_state == UI_STATE_THINKING) {
    // A thought: puffs that rise from the head, one more each tick.
    static const struct { int8_t x, y, r; } PUFFS[] = { {31, 14, 3}, {36, 8, 4}, {44, 2, 5} };
    for (int pass = 0; pass < 2; pass++) {
      graphics_context_set_fill_color(ctx, pass ? GColorWhite : GColorBlack);
      for (int i = 0; i < s_dots; i++) {
        graphics_fill_circle(ctx, GPoint(PUFFS[i].x, bottom + PUFFS[i].y), PUFFS[i].r + (pass ? 0 : 2));
      }
    }
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_rect(ctx, grect_inset(box, GEdgeInsets(2)), BUBBLE_RADIUS - 2, GCornersAll);
    return;
  }

  // Speech: a tail towards the beak, drawn row by row so it stays pixel-crisp.
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, grect_inset(box, GEdgeInsets(2)), BUBBLE_RADIUS - 2, GCornersAll);
  for (int i = -2; i < TAIL_H; i++) {
    int left = 34 - (i + 2) / 4;
    int right = 48 - i;
    if (i >= 0) {
      graphics_context_set_fill_color(ctx, GColorBlack);
      graphics_fill_rect(ctx, GRect(left - 2, bottom + i, right - left + 4, 1), 0, GCornerNone);
    }
    if (right > left && i < TAIL_H - 2) {
      graphics_context_set_fill_color(ctx, GColorWhite);
      graphics_fill_rect(ctx, GRect(left, bottom + i, right - left, 1), 0, GCornerNone);
    }
  }
}

static void prv_scroll_to(int line) {
  int max = s_lines - s_visible_lines;
  if (line > max) { line = max; }
  if (line < 0) { line = 0; }
  if (line == s_top_line) {
    return;
  }
  s_top_line = line;
  GRect frame = layer_get_frame(text_layer_get_layer(s_bubble_text));
  frame.origin.y = -line * s_line_h - TEXT_LIFT;
  layer_set_frame(text_layer_get_layer(s_bubble_text), frame);
}

static void prv_bubble_tick(void *context) {
  s_bubble_timer = NULL;
  if (s_state == UI_STATE_THINKING) {
    s_dots = s_dots % 3 + 1;
    layer_mark_dirty(s_bubble_layer);
  } else if (s_state == UI_STATE_SPEAKING) {
    // Keep the line being spoken second from the top.
    prv_scroll_to(audio_playback_progress() * s_lines / 100 - 1);
  } else {
    return;
  }
  s_bubble_timer = app_timer_register(BUBBLE_TICK_MS, prv_bubble_tick, NULL);
}

static int prv_text_height(const char *text, GFont font, int width) {
  return graphics_text_layout_get_content_size(text, font, GRect(0, 0, width, 2000),
                                               GTextOverflowModeWordWrap, GTextAlignmentCenter).h;
}

// Short texts get a large font; anything over three lines of that drops to a
// smaller one, four lines at a time.
static void bubble_set_text(const char *text, GColor color) {
  strncpy(s_bubble_buf, text, sizeof(s_bubble_buf) - 1);
  size_t len = strlen(s_bubble_buf);
  if (strlen(text) > len) {
    // Do not cut a multi-byte character in half.
    while (len > 0 && (s_bubble_buf[len - 1] & 0xC0) == 0x80) { len--; }
    if (len > 0 && (s_bubble_buf[len - 1] & 0x80)) { len--; }
    s_bubble_buf[len] = '\0';
  }

  const int box_w = BIRD_W - 2 * BUBBLE_X;
  const int text_w = box_w - 2 * BUBBLE_PAD_X;
  const char *keys[] = { FONT_KEY_GOTHIC_24_BOLD, FONT_KEY_GOTHIC_18_BOLD };
  const int max_lines[] = { 3, 4 };
  GFont font = NULL;
  for (int i = 0; i < 2; i++) {
    font = fonts_get_system_font(keys[i]);
    int one = prv_text_height("A", font, text_w);
    s_line_h = prv_text_height("A\nA", font, text_w) - one;
    s_lines = (prv_text_height(s_bubble_buf, font, text_w) - one + s_line_h / 2) / s_line_h + 1;
    s_visible_lines = s_lines < max_lines[i] ? s_lines : max_lines[i];
    if (s_lines <= max_lines[i]) { break; }
  }

  int text_h = s_visible_lines * s_line_h;
  int box_h = text_h + 2 * BUBBLE_PAD_Y;
  s_bubble_box = GRect(BUBBLE_X, BUBBLE_BOTTOM - box_h, box_w, box_h);
  layer_set_frame(s_bubble_clip, GRect(BUBBLE_X + BUBBLE_PAD_X, s_bubble_box.origin.y + BUBBLE_PAD_Y,
                                       text_w, text_h));
  text_layer_set_font(s_bubble_text, font);
  text_layer_set_text_color(s_bubble_text, color);
  s_top_line = 0;
  layer_set_frame(text_layer_get_layer(s_bubble_text), GRect(0, -TEXT_LIFT, text_w, s_lines * s_line_h + s_line_h));
  text_layer_set_text(s_bubble_text, s_bubble_buf);

  layer_set_hidden(s_bubble_layer, false);
  layer_mark_dirty(s_bubble_layer);
  layer_set_hidden(text_layer_get_layer(s_clock_layer), s_bubble_box.origin.y < CLOCK_H);
  prv_hide_hints(NULL);
  prv_move_bird(BIRD_Y_BUBBLE);
}

void parrot_window_show_transcript(const char *text) {
  bubble_set_text(text, GColorBlack);
}

// Every failure the app can report comes through here; red both reads and signals.
void parrot_window_show_message(const char *text) {
  bubble_set_text(text, GColorDarkCandyAppleRed);
}

static void prv_stop_linger(void) {
  if (s_linger_timer) {
    app_timer_cancel(s_linger_timer);
    s_linger_timer = NULL;
  }
}

void parrot_window_clear_bubble(void) {
  prv_stop_linger();
  layer_set_hidden(s_bubble_layer, true);
  layer_set_hidden(text_layer_get_layer(s_clock_layer), false);
  prv_move_bird(BIRD_Y);
}

bool parrot_window_bubble_visible(void) {
  return s_bubble_layer && !layer_get_hidden(s_bubble_layer);
}

static void prv_linger_done(void *context) {
  s_linger_timer = NULL;
  parrot_window_clear_bubble();
}

// --- State ------------------------------------------------------------------

AppUiState parrot_window_get_state(void) {
  return s_state;
}

// While Polly is busy the only thing left to do is stop her, so that is the only
// icon shown. After an error every button works again.
static void prv_update_icons(void) {
  bool busy = s_state == UI_STATE_THINKING || s_state == UI_STATE_SPEAKING;
  if (busy) {
    action_bar_layer_clear_icon(s_action_bar, BUTTON_ID_UP);
    action_bar_layer_clear_icon(s_action_bar, BUTTON_ID_DOWN);
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, s_icon_stop);
  } else {
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_UP, s_icon_ask);
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, s_icon_talk);
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_DOWN, s_icon_phrases);
  }
}

static void prv_enter_state(AppUiState state) {
  s_state = state;
  prv_stop_linger();
  prv_update_icons();
  layer_mark_dirty(s_bubble_layer);   // the tail differs between thinking and speaking

  if (s_bubble_timer) {
    app_timer_cancel(s_bubble_timer);
    s_bubble_timer = NULL;
  }
  if (state == UI_STATE_THINKING || state == UI_STATE_SPEAKING) {
    s_dots = 1;
    s_bubble_timer = app_timer_register(BUBBLE_TICK_MS, prv_bubble_tick, NULL);
  }

  // Swap in the poses this state needs *before* parrot_anim starts setting them.
  prv_load_pose_group(prv_pose_group_for_state(state));
  parrot_anim_set_state(state);
}

void parrot_window_set_state(AppUiState state) {
  if (state == UI_STATE_IDLE || state == UI_STATE_LISTENING) {
    parrot_window_clear_bubble();
  }
  prv_enter_state(state);
}

void parrot_window_idle_with_bubble(void) {
  prv_enter_state(UI_STATE_IDLE);
  prv_scroll_to(0);
  s_linger_timer = app_timer_register(LINGER_MS, prv_linger_done, NULL);
}

// --- Click handling ----------------------------------------------------------

void parrot_window_set_select_handler(void (*handler)(void)) {
  s_select_handler = handler;
}

void parrot_window_set_up_handler(void (*handler)(void)) {
  s_up_handler = handler;
}

void parrot_window_set_up_long_handler(void (*handler)(void)) {
  s_up_long_handler = handler;
}

void parrot_window_set_down_handler(void (*handler)(void)) {
  s_down_handler = handler;
}

void parrot_window_set_back_handler(void (*handler)(void)) {
  s_back_handler = handler;
}

static void prv_select_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_select_handler) {
    s_select_handler();
  }
}

static void prv_up_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_up_handler) {
    s_up_handler();
  }
}

static void prv_up_long_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_up_long_handler) {
    s_up_long_handler();
  }
}

static void prv_down_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_down_handler) {
    s_down_handler();
  }
}

static void prv_back_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_back_handler) {
    s_back_handler();
  }
}

static void prv_click_config_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select_click_handler);
  window_single_click_subscribe(BUTTON_ID_UP, prv_up_click_handler);
  window_long_click_subscribe(BUTTON_ID_UP, 0, prv_up_long_click_handler, NULL);  // 0: the usual delay
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_down_click_handler);
  // Override the default BACK (which would exit the app) so the caller can
  // bounce back to idle from an error/busy state.
  window_single_click_subscribe(BUTTON_ID_BACK, prv_back_click_handler);
}

// --- Touch handling (PBL_TOUCH -- emery has a real touchscreen) -------------

// Reading back a long answer after it was spoken; each swipe buys more time.
static void prv_swipe_bubble(int lines) {
  if (s_state != UI_STATE_IDLE || !parrot_window_bubble_visible()) {
    return;
  }
  prv_scroll_to(s_top_line + lines);
  prv_stop_linger();
  s_linger_timer = app_timer_register(LINGER_MS, prv_linger_done, NULL);
}

bool parrot_window_is_top(void) {
  return s_window && window_stack_get_top_window() == s_window;
}

// Raw touch, forwarded from the app-wide subscription (polly.c). The icons in the
// action bar can be tapped like the buttons beside them; a tap anywhere else pokes
// the parrot, or dismisses an error.
void parrot_window_handle_touch(const TouchEvent *event) {
  GPoint point;
  switch (touch_nav_feed(NULL, event, &point)) {
    case TOUCH_NAV_TAP:
      // Decided on liftoff rather than touchdown so a swipe is not also a tap.
      if (point.x >= BIRD_W) {
        int third = point.y * 3 / layer_get_bounds(window_get_root_layer(s_window)).size.h;
        void (*handler)(void) = third == 0 ? s_up_handler : third == 1 ? s_select_handler : s_down_handler;
        if (handler) { handler(); }
      } else if (s_state == UI_STATE_ERROR) {
        parrot_window_set_state(UI_STATE_IDLE);
      } else if (s_state == UI_STATE_IDLE) {
        parrot_anim_trigger_happy();
      }
      break;
    case TOUCH_NAV_SWIPE_UP:
      prv_swipe_bubble(s_visible_lines - 1);
      break;
    case TOUCH_NAV_SWIPE_DOWN:
      prv_swipe_bubble(1 - s_visible_lines);
      break;
    case TOUCH_NAV_BACK:
      // Same meaning as the BACK button: from a non-idle state it returns to
      // idle (aborting any speech), and only from idle does it leave the app.
      if (s_back_handler) { s_back_handler(); }
      break;
    default:
      break;
  }
}

// --- Window lifecycle --------------------------------------------------------

static void prv_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  window_set_background_color(window, GColorDarkGreen);   // what shows if the backdrop fails to load

  s_bg_bitmap = gbitmap_create_with_resource(RESOURCE_ID_IMG_JUNGLE_BG);
  if (!s_bg_bitmap) {
    APP_LOG(APP_LOG_LEVEL_ERROR, "backdrop failed to load");
  }
  s_bg_layer = bitmap_layer_create(GRect(0, 0, BIRD_W, bounds.size.h));
  bitmap_layer_set_background_color(s_bg_layer, GColorClear);
  bitmap_layer_set_bitmap(s_bg_layer, s_bg_bitmap);
  layer_add_child(root, bitmap_layer_get_layer(s_bg_layer));

  s_clock_layer = text_layer_create(GRect(0, -2, BIRD_W, CLOCK_H));
  text_layer_set_font(s_clock_layer, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD));
  text_layer_set_text_alignment(s_clock_layer, GTextAlignmentCenter);
  text_layer_set_background_color(s_clock_layer, GColorClear);
  text_layer_set_text_color(s_clock_layer, GColorWhite);
  layer_add_child(root, text_layer_get_layer(s_clock_layer));
  time_t now = time(NULL);
  prv_update_clock(localtime(&now), MINUTE_UNIT);
  tick_timer_service_subscribe(MINUTE_UNIT, prv_update_clock);

  s_bird = config_bird();
  s_bird_layer = layer_create(GRect(0, BIRD_Y, BIRD_W, BIRD_H));
  layer_set_update_proc(s_bird_layer, prv_bird_update_proc);
  layer_add_child(root, s_bird_layer);

  s_bubble_layer = layer_create(GRect(0, 0, BIRD_W, BUBBLE_BOTTOM + TAIL_H + 4));
  layer_set_update_proc(s_bubble_layer, prv_bubble_update_proc);
  layer_set_hidden(s_bubble_layer, true);
  layer_add_child(root, s_bubble_layer);
  s_bubble_clip = layer_create(GRectZero);
  layer_set_clips(s_bubble_clip, true);
  layer_add_child(s_bubble_layer, s_bubble_clip);
  s_bubble_text = text_layer_create(GRectZero);
  text_layer_set_text_alignment(s_bubble_text, GTextAlignmentCenter);
  text_layer_set_background_color(s_bubble_text, GColorClear);
  text_layer_set_overflow_mode(s_bubble_text, GTextOverflowModeWordWrap);
  layer_add_child(s_bubble_clip, text_layer_get_layer(s_bubble_text));

  s_hints_layer = layer_create(GRect(0, 0, BIRD_W, bounds.size.h));
  layer_set_update_proc(s_hints_layer, prv_hints_update_proc);
  layer_add_child(root, s_hints_layer);
  s_hints_timer = app_timer_register(HINTS_MS, prv_hide_hints, s_window);

  // Action bar: icons telling the user what UP / SELECT / DOWN do.
  s_icon_ask = gbitmap_create_with_resource(RESOURCE_ID_IMG_ICON_ASK);
  s_icon_talk = gbitmap_create_with_resource(RESOURCE_ID_IMG_ICON_TALK);
  s_icon_phrases = gbitmap_create_with_resource(RESOURCE_ID_IMG_ICON_PHRASES);
  s_icon_stop = gbitmap_create_with_resource(RESOURCE_ID_IMG_ICON_STOP);
  s_action_bar = action_bar_layer_create();
  action_bar_layer_set_background_color(s_action_bar, GColorBlack);
  action_bar_layer_set_click_config_provider(s_action_bar, prv_click_config_provider);
  action_bar_layer_add_to_window(s_action_bar, window);

  parrot_anim_init();
  parrot_window_set_state(UI_STATE_IDLE);

  window_set_touch_bridge_disabled(window, true);
}

static void prv_window_unload(Window *window) {
  parrot_anim_deinit();
  tick_timer_service_unsubscribe();
  prv_stop_linger();
  prv_hide_hints(NULL);
  if (s_bubble_timer) {
    app_timer_cancel(s_bubble_timer);
    s_bubble_timer = NULL;
  }
  if (s_duck_animation) {
    animation_unschedule(s_duck_animation);
    s_duck_animation = NULL;
  }

  action_bar_layer_destroy(s_action_bar);
  gbitmap_destroy(s_icon_ask);
  gbitmap_destroy(s_icon_talk);
  gbitmap_destroy(s_icon_phrases);
  gbitmap_destroy(s_icon_stop);

  layer_destroy(s_hints_layer);
  s_hints_layer = NULL;
  text_layer_destroy(s_bubble_text);
  layer_destroy(s_bubble_clip);
  layer_destroy(s_bubble_layer);
  s_bubble_layer = NULL;
  layer_destroy(s_bird_layer);
  s_bird_layer = NULL;
  text_layer_destroy(s_clock_layer);
  bitmap_layer_destroy(s_bg_layer);
  gbitmap_destroy(s_bg_bitmap);
  s_bg_bitmap = NULL;

  prv_load_pose_group(POSE_GROUP_NONE);
}

void parrot_window_push(void) {
  if (s_window) {
    return;
  }
  s_window = window_create();
  // The click config provider is registered via the action bar in prv_window_load
  // (action_bar_layer_add_to_window), so it isn't set directly on the window here.
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = prv_window_load,
    .unload = prv_window_unload,
  });
  window_stack_push(s_window, true);
}

void parrot_window_destroy(void) {
  if (!s_window) {
    return;
  }
  window_destroy(s_window);
  s_window = NULL;
}
