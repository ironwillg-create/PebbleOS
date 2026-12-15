/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "phone_ui.h"

#include "phone_formatting.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pbl/analytics/analytics.h>
#include <pbl/i18n/i18n.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>
#include <pbl/util/units.h>
#include <pbl/util/uuid.h>

#include <applib/fonts/fonts.h>
#include <applib/ui/action_bar_layer.h>
#include <applib/ui/action_bar_layer_private.h>
#include <applib/ui/ui.h>
#include <applib/ui/window_private.h>
#include <applib/ui/window_stack.h>
#include <kernel/event_loop.h>
#include <kernel/ui/kernel_ui.h>
#include <kernel/ui/modals/modal_manager.h>
#include <kernel/ui/system_icons.h>
#include <pebble/services/blob_db/ios_notif_pref_db.h>
#include <pebble/services/evented_timer.h>
#include <pebble/services/light.h>
#include <pebble/services/notifications/alerts.h>
#include <pebble/services/notifications/notification_constants.h>
#include <pebble/services/phone_call.h>
#include <pebble/services/timeline/timeline.h>
#include <pebble/services/timeline/timeline_actions.h>
#include <pebble/services/vibes/vibe_client.h>
#include <pebble/services/vibes/vibe_score.h>
#include <popups/notifications/notifications_presented_list.h>
#include <process_management/app_install_manager.h>
#include <process_management/app_manager.h>
#include <resource/resource_ids.auto.h>

// The call screen: one page that says who is calling and what the call is doing, with the
// actions on the action bar. Top to bottom: the caller (biggest, wrapped in full), the company,
// the state with the call's time, and a status line pinned to the bottom for hints and
// questions. Nothing is cut with an ellipsis: when the text does not fit, the fonts step down
// first. Holding SELECT opens the RTS Console app, which has the call's audio controls.

#define DECLINE_DELAY_MS       2000
#define SMS_REPLY_DELAY_MS     1200
#define SMS_REPLY_IOS_DELAY_MS 600
#define ACCEPT_DELAY_MS        3000
#define CALL_END_DELAY_MS      5000
#define OUTGOING_CALL_DELAY_MS 5000
#define MISSED_CALL_DELAY_MS   180000
// Phones stop ringing well within this window (carriers give up after at most
// ~60s). Past it, assume we missed the call-ended event and stop vibing.
#define MAX_RING_DURATION_S 90

// The screen appears on its own, often while a thumb is already on a button. For this long
// after it does, DOWN asks before it declines or hangs up.
#define GUARD_MS       2500
#define CONFIRM_MS     3000
#define HINT_MS        4000
#define NOTE_MS        3000
#define LONG_PRESS_MS  500
#define STATUS_HEIGHT  28
#define TEXT_GAP       2
#define TEXT_MARGIN    PBL_IF_RECT_ELSE(5, 4)
#define TEXT_ALIGNMENT PBL_IF_RECT_ELSE(GTextAlignmentLeft, GTextAlignmentCenter)

// A name and a company, whole.
#define NAME_BUFFER_LENGTH  128
#define NOTE_BUFFER_LENGTH  40
#define STATE_BUFFER_LENGTH 32

// The Calls watchapp (split out of RTS Console 2026-12-15): audio controls and quick replies.
#define RTS_CONSOLE_UUID                                                                       \
  UuidMake(0x08, 0xe5, 0xd6, 0xad, 0x3a, 0xd4, 0x47, 0x4e, 0xad, 0x2a, 0x6f, 0x22, 0x14, 0xe6, \
           0x14, 0x7a)

typedef enum {
  PhoneCallActions_None = 0,
  PhoneCallActions_Decline = 1 << 0,
  PhoneCallActions_Answer = 1 << 1,
  PhoneCallActions_Reply = 1 << 2,
} PhoneCallActions;

typedef enum {
  PhoneScreenRinging,
  PhoneScreenCalling,
  PhoneScreenOnCall,
  PhoneScreenAccepted,
  PhoneScreenEnded,
  PhoneScreenDeclined,
  PhoneScreenDisconnected,
  PhoneScreenMissed,
} PhoneScreenState;

typedef enum {
  PhoneNoteNone,
  PhoneNoteQuestion,
  PhoneNoteError,
} PhoneNoteKind;

typedef struct {
  Window window;
  Layer body;
  ActionBarLayer action_bar;

  GBitmap up_bitmap;
  GBitmap select_bitmap;
  GBitmap down_bitmap;
  ClickHandler up_action;
  ClickHandler select_action;
  ClickHandler down_action;

  PhoneScreenState state;
  char name[NAME_BUFFER_LENGTH];
  char company[NAME_BUFFER_LENGTH];
  char note[NOTE_BUFFER_LENGTH];
  PhoneNoteKind note_kind;
  bool show_hint;
  bool guard;
  bool confirm_pending;
  bool rts_console_installed;

  EventedTimerID call_duration_timer;
  EventedTimerID window_pop_timer;
  EventedTimerID hint_timer;
  EventedTimerID guard_timer;
  EventedTimerID note_timer;
  time_t call_start_time;
  int call_seconds;
  VibeScore *vibe_score;
  struct pbl_wallclock_work ring_timer;
  time_t ring_start_time;
  bool show_ongoing_call_ui;

  // Incoming call reply data
  TimelineItem *call_response_item;
  bool waiting_for_action_result;
  bool open_reply_menu_on_pop;
} PhoneUIData;

static PhoneUIData *s_phone_ui_data;
static void prv_window_pop(void);
static void prv_window_pop_with_delay(uint32_t delay_ms);
static void prv_action_bar_setup(PhoneCallActions actions);

static void prv_set_answer_window(void) {
  modal_window_push(&s_phone_ui_data->window, ModalPriorityPhone, false /* don't animate */);
}

static void prv_set_reply_window(void) {
  modal_window_push(&s_phone_ui_data->window, ModalPriorityNotification, false /* don't animate */);
}

static void prv_redraw(void) {
  layer_mark_dirty(&s_phone_ui_data->body);
}

//! Timed flags
static void prv_cancel_timer(EventedTimerID *timer) {
  evented_timer_cancel(*timer);
  *timer = EVENTED_TIMER_INVALID_ID;
}

static void prv_hint_expired(void *unused) {
  if (!s_phone_ui_data) {
    return;
  }
  s_phone_ui_data->hint_timer = EVENTED_TIMER_INVALID_ID;
  s_phone_ui_data->show_hint = false;
  prv_redraw();
}

static void prv_show_hint(void) {
  if (!s_phone_ui_data->rts_console_installed) {
    return;
  }
  s_phone_ui_data->show_hint = true;
  prv_cancel_timer(&s_phone_ui_data->hint_timer);
  s_phone_ui_data->hint_timer =
      evented_timer_register(HINT_MS, false /* repeating */, prv_hint_expired, nullptr);
  prv_redraw();
}

static void prv_guard_expired(void *unused) {
  if (!s_phone_ui_data) {
    return;
  }
  s_phone_ui_data->guard_timer = EVENTED_TIMER_INVALID_ID;
  s_phone_ui_data->guard = false;
}

// The screen changed under the user's thumb: DOWN asks first for a moment.
static void prv_arm_guard(void) {
  s_phone_ui_data->guard = true;
  prv_cancel_timer(&s_phone_ui_data->guard_timer);
  s_phone_ui_data->guard_timer =
      evented_timer_register(GUARD_MS, false /* repeating */, prv_guard_expired, nullptr);
}

static void prv_note_expired(void *unused) {
  if (!s_phone_ui_data) {
    return;
  }
  s_phone_ui_data->note_timer = EVENTED_TIMER_INVALID_ID;
  s_phone_ui_data->note[0] = '\0';
  s_phone_ui_data->note_kind = PhoneNoteNone;
  s_phone_ui_data->confirm_pending = false;
  prv_redraw();
}

static void prv_set_note(const char *text, PhoneNoteKind kind, uint32_t duration_ms) {
  strncpy(s_phone_ui_data->note, text, NOTE_BUFFER_LENGTH);
  s_phone_ui_data->note[NOTE_BUFFER_LENGTH - 1] = '\0';
  s_phone_ui_data->note_kind = kind;
  prv_cancel_timer(&s_phone_ui_data->note_timer);
  s_phone_ui_data->note_timer =
      evented_timer_register(duration_ms, false /* repeating */, prv_note_expired, nullptr);
  prv_redraw();
}

static void prv_clear_note(void) {
  prv_cancel_timer(&s_phone_ui_data->note_timer);
  s_phone_ui_data->note[0] = '\0';
  s_phone_ui_data->note_kind = PhoneNoteNone;
  s_phone_ui_data->confirm_pending = false;
}

static void prv_set_state(PhoneScreenState state) {
  s_phone_ui_data->state = state;
  prv_redraw();
}

//! Caller
static void prv_set_caller(PebblePhoneCaller *caller) {
  // An empty name means the phone only knows the number.
  const char *text = (caller->name && (caller->name[0] != '\0')) ? caller->name : caller->number;
  if (!text) {
    return;
  }
  char collapsed[NAME_BUFFER_LENGTH];
  if (!phone_format_caller_name_full(text, collapsed, sizeof(collapsed))) {
    strncpy(collapsed, text, sizeof(collapsed));
    collapsed[sizeof(collapsed) - 1] = '\0';
  }
  phone_format_caller_split(collapsed, s_phone_ui_data->name, NAME_BUFFER_LENGTH,
                            s_phone_ui_data->company, NAME_BUFFER_LENGTH);
  prv_redraw();
}

//! Drawing
typedef struct {
  const char *name;
  const char *company;
  const char *state;
} PhoneFit;

// Largest first. The name only keeps the biggest size while it stays within two lines: a third
// line at that size is a stray fragment. Only the last step may clip.
static const PhoneFit s_fit_steps[] = {
  {FONT_KEY_GOTHIC_28_BOLD, FONT_KEY_GOTHIC_18, FONT_KEY_GOTHIC_24_BOLD},
  {FONT_KEY_GOTHIC_24_BOLD, FONT_KEY_GOTHIC_18, FONT_KEY_GOTHIC_24_BOLD},
  {FONT_KEY_GOTHIC_24_BOLD, FONT_KEY_GOTHIC_14, FONT_KEY_GOTHIC_18_BOLD},
  {FONT_KEY_GOTHIC_18_BOLD, FONT_KEY_GOTHIC_14, FONT_KEY_GOTHIC_18_BOLD},
};

static int16_t prv_text_height(GContext *ctx, const char *text, GFont font, int16_t width,
                               int16_t max_height) {
  if (!text || (text[0] == '\0')) {
    return 0;
  }
  return graphics_text_layout_get_max_used_size(ctx, text, font, GRect(0, 0, width, max_height),
                                                GTextOverflowModeWordWrap, TEXT_ALIGNMENT, nullptr)
      .h;
}

static GColor prv_page_color(void) {
  switch (s_phone_ui_data->state) {
    case PhoneScreenRinging:
      return PBL_IF_COLOR_ELSE(GColorMintGreen, GColorWhite);
    case PhoneScreenEnded:
    case PhoneScreenDeclined:
    case PhoneScreenDisconnected:
    case PhoneScreenMissed:
      return PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite);
    default:
      return GColorWhite;
  }
}

static void prv_state_text(char *text, size_t length, GColor *color) {
  char duration[16];
  phone_format_call_duration(s_phone_ui_data->call_seconds, duration, sizeof(duration));
  *color = GColorBlack;
  switch (s_phone_ui_data->state) {
    case PhoneScreenRinging:
      *color = PBL_IF_COLOR_ELSE(GColorDarkGreen, GColorBlack);
      strncpy(text, pbl_i18n_get("Incoming call", s_phone_ui_data), length);
      break;
    case PhoneScreenCalling:
      *color = PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack);
      strncpy(text, pbl_i18n_get("Calling...", s_phone_ui_data), length);
      break;
    case PhoneScreenOnCall:
      snprintf(text, length, "%s  %s", pbl_i18n_get("On call", s_phone_ui_data), duration);
      break;
    case PhoneScreenAccepted:
      strncpy(text, pbl_i18n_get("Call accepted", s_phone_ui_data), length);
      break;
    case PhoneScreenEnded:
      snprintf(text, length, "%s  %s", pbl_i18n_get("Call ended", s_phone_ui_data), duration);
      break;
    case PhoneScreenDeclined:
      *color = PBL_IF_COLOR_ELSE(GColorDarkCandyAppleRed, GColorBlack);
      strncpy(text, pbl_i18n_get("Declined", s_phone_ui_data), length);
      break;
    case PhoneScreenDisconnected:
      *color = PBL_IF_COLOR_ELSE(GColorDarkCandyAppleRed, GColorBlack);
      strncpy(text, pbl_i18n_get("Disconnected", s_phone_ui_data), length);
      break;
    case PhoneScreenMissed:
      *color = PBL_IF_COLOR_ELSE(GColorDarkCandyAppleRed, GColorBlack);
      strncpy(text, pbl_i18n_get("Missed call", s_phone_ui_data), length);
      break;
  }
  text[length - 1] = '\0';
}

static const char *prv_status_text(GColor *background, GColor *foreground) {
  *foreground = GColorBlack;
  *background = PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite);
  if (s_phone_ui_data->note[0] != '\0') {
    if (s_phone_ui_data->note_kind == PhoneNoteError) {
      *background = PBL_IF_COLOR_ELSE(GColorRed, GColorBlack);
      *foreground = GColorWhite;
    }
    return s_phone_ui_data->note;
  }
  if (s_phone_ui_data->show_hint) {
    return pbl_i18n_get("Hold middle: Calls", s_phone_ui_data);
  }
  return "";
}

static void prv_body_update_proc(Layer *layer, GContext *ctx) {
  const GRect bounds = layer->bounds;
  graphics_context_set_fill_color(ctx, prv_page_color());
  graphics_fill_rect(ctx, &bounds);

  const char *name = (s_phone_ui_data->name[0] != '\0')
                         ? s_phone_ui_data->name
                         : pbl_i18n_get("Unknown caller", s_phone_ui_data);
  const char *company = s_phone_ui_data->company;
  char state[STATE_BUFFER_LENGTH];
  GColor state_color;
  prv_state_text(state, sizeof(state), &state_color);

  // The text keeps clear of the action bar, on whichever side it is.
  const GRect content = PBL_IF_RECT_ELSE(action_bar_layer_preferred_inset_bounds(bounds),
                                         action_bar_layer_centered_content_bounds(bounds));
  const int16_t text_x = content.origin.x + TEXT_MARGIN;
  const int16_t width = content.size.w - 2 * TEXT_MARGIN;
  const int16_t status_y = bounds.size.h - STATUS_HEIGHT;
  const int16_t available = status_y - 4;

  // Find the largest step at which the whole block fits above the status line.
  unsigned step;
  int16_t name_h = 0;
  int16_t company_h = 0;
  int16_t state_h = 0;
  int16_t block = 0;
  for (step = 0; step < PBL_ARRAY_SIZE(s_fit_steps); step++) {
    const PhoneFit *fit = &s_fit_steps[step];
    const GFont name_font = fonts_get_system_font(fit->name);
    name_h = prv_text_height(ctx, name, name_font, width, bounds.size.h);
    company_h =
        prv_text_height(ctx, company, fonts_get_system_font(fit->company), width, bounds.size.h);
    state_h = prv_text_height(ctx, state, fonts_get_system_font(fit->state), width, bounds.size.h);
    block = name_h + (company_h ? company_h + TEXT_GAP : 0) + TEXT_GAP + state_h;
    if ((step == 0) && (name_h > 2 * fonts_get_font_height(name_font))) {
      continue;
    }
    if (block <= available) {
      break;
    }
  }
  if (step == PBL_ARRAY_SIZE(s_fit_steps)) {
    step = PBL_ARRAY_SIZE(s_fit_steps) - 1;
  }
  const PhoneFit *fit = &s_fit_steps[step];

  // Gothic draws a few pixels below the top of its box; the offsets even out the gaps.
  int16_t y = PBL_MAX((available - block) / 2 + 2, 2);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, name, fonts_get_system_font(fit->name),
                     GRect(text_x, y - 3, width, name_h + 8), GTextOverflowModeWordWrap,
                     TEXT_ALIGNMENT, nullptr);
  y += name_h;
  if (company_h) {
    graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
    graphics_draw_text(ctx, company, fonts_get_system_font(fit->company),
                       GRect(text_x, y - 1, width, company_h + 8), GTextOverflowModeWordWrap,
                       TEXT_ALIGNMENT, nullptr);
    y += company_h + TEXT_GAP;
  }
  y += TEXT_GAP;
  graphics_context_set_text_color(ctx, state_color);
  graphics_draw_text(ctx, state, fonts_get_system_font(fit->state),
                     GRect(text_x, y - 3, width, state_h + 8), GTextOverflowModeWordWrap,
                     TEXT_ALIGNMENT, nullptr);

  // The status line is pinned, so a message never moves anything else.
  GColor status_bg;
  GColor status_fg;
  const char *status = prv_status_text(&status_bg, &status_fg);
  if (status[0] == '\0') {
    return;
  }
  const GRect line = GRect(content.origin.x, status_y, content.size.w, STATUS_HEIGHT);
  graphics_context_set_fill_color(ctx, status_bg);
  graphics_fill_rect(ctx, &line);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  const int16_t status_w = width;
  if (prv_text_height(ctx, status, font, status_w, bounds.size.h) > 22) {
    font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
  }
  const int16_t status_h = prv_text_height(ctx, status, font, status_w, bounds.size.h);
  const int16_t status_text_y =
      PBL_MAX(status_y + (STATUS_HEIGHT - status_h) / 2 - 2, status_y - 2);
  graphics_context_set_text_color(ctx, status_fg);
  graphics_draw_text(ctx, status, font, GRect(text_x, status_text_y, status_w, STATUS_HEIGHT + 2),
                     GTextOverflowModeWordWrap, TEXT_ALIGNMENT, nullptr);
}

//! Ring functionality
static void prv_ring(struct pbl_work *work) {
  PBL_LOG_DBG("RING");
  if (!s_phone_ui_data) {
    // There is a mutex-related issue that can appear where the timer callback will execute after
    // phone_ui cancels the timer and frees the vibe_score / s_phone_ui_data. Thus, bail early
    // if we detect this bad state.
    return;
  }
  if ((pbl_realtime() - s_phone_ui_data->ring_start_time) > MAX_RING_DURATION_S) {
    // The call-ended event never arrived (e.g. an ANCS removal lost across a
    // re-subscription); don't vibe until the user dismisses the window.
    PBL_LOG_WRN("Still ringing after %ds; stopping the vibe loop", MAX_RING_DURATION_S);
    pbl_wallclock_work_stop(&s_phone_ui_data->ring_timer);
    return;
  }
  if (alerts_should_vibrate_for_type(AlertPhoneCall)) {
    if (!s_phone_ui_data->vibe_score) {
      return;
    }
    vibe_score_do_vibe(s_phone_ui_data->vibe_score);
  }
  if (alerts_should_enable_backlight_for_type(AlertPhoneCall)) {
    light_enable_interaction();
  }
}

static void prv_start_ringing(void) {
  alerts_incoming_alert_analytics();
  s_phone_ui_data->ring_start_time = pbl_realtime();
  unsigned int vibe_repeat_interval_sec;
  s_phone_ui_data->vibe_score = vibe_client_get_score(VibeClient_PhoneCalls);
  if (!s_phone_ui_data->vibe_score) {
    return;
  }
  unsigned int vibe_interval_ms = vibe_score_get_duration_ms(s_phone_ui_data->vibe_score) +
                                  vibe_score_get_repeat_delay_ms(s_phone_ui_data->vibe_score);
  vibe_repeat_interval_sec = PBL_MAX(PBL_DIV_ROUND_UP(vibe_interval_ms, PBL_MSEC_PER_SEC), 1U);
  prv_ring(nullptr);
  pbl_wallclock_work_start(&pbl_sys_workq_high, &s_phone_ui_data->ring_timer, 1,
                           vibe_repeat_interval_sec);
}

static void prv_stop_ringing(void) {
  pbl_wallclock_work_stop(&s_phone_ui_data->ring_timer);
  if (s_phone_ui_data->vibe_score) {
    vibe_score_destroy(s_phone_ui_data->vibe_score);
    s_phone_ui_data->vibe_score = nullptr;
  }
  vibes_cancel();
}

//! Call duration
static void prv_update_call_time(void *unused) {
  if ((s_phone_ui_data == nullptr) || (s_phone_ui_data->call_start_time == 0)) {
    return;
  }
  s_phone_ui_data->call_seconds = (int)(pbl_realtime() - s_phone_ui_data->call_start_time);
  prv_redraw();
}

static void prv_start_call_duration_timer(void) {
  if (s_phone_ui_data->call_start_time == 0) {
    s_phone_ui_data->call_start_time = pbl_realtime();
  }
  evented_timer_cancel(s_phone_ui_data->call_duration_timer);
  s_phone_ui_data->call_duration_timer =
      evented_timer_register(1000, true /* repeating */, prv_update_call_time, nullptr);
  prv_update_call_time(nullptr);
}

// Stops the clock and keeps how long the call lasted, for the end screen.
static void prv_stop_call_duration_timer(void) {
  prv_update_call_time(nullptr);
  prv_cancel_timer(&s_phone_ui_data->call_duration_timer);
  s_phone_ui_data->call_start_time = 0;
}

// Handles cleanup when the SMS reply menu closes
static void prv_action_menu_did_close(ActionMenu *action_menu, const ActionMenuItem *item,
                                      void *context) {
  timeline_item_destroy(context);
}

static void prv_ancs_response_action_result_handler(bool success, void *timeline_item) {
  timeline_item_destroy(timeline_item);

  // We got the action result for our iOS reply. We can now close the phone ui window because we
  // are displaying the action menu (but only if the original window hasn't already been torn down)
  if (s_phone_ui_data && s_phone_ui_data->waiting_for_action_result) {
    prv_window_pop();
  }
}

// Creates a new reply action menu and pushes it with notification modal priority
static void prv_open_reply_action_menu(void *unused) {
  // Drop the call window priority so we properly animate in the menu
  prv_set_reply_window();

  // The timeline item will be cleaned up by the action menu/action callbacks
  TimelineItem *item = s_phone_ui_data->call_response_item;
  s_phone_ui_data->call_response_item = nullptr;

  TimelineItemAction *reply_action = timeline_item_find_reply_action(item);

  if (!reply_action) {
    return;
  }

  switch (reply_action->type) {
    case TimelineItemActionTypeResponse:
      timeline_actions_push_response_menu(
          item, reply_action, SMS_REPLY_COLOR, prv_action_menu_did_close,
          modal_manager_get_window_stack(ModalPriorityNotification),
          TimelineItemActionSourcePhoneUi, true /* standalone_reply */);
      break;
    case TimelineItemActionTypeAncsResponse:
      // Mark this window so we know to pop it when we get a response
      s_phone_ui_data->waiting_for_action_result = true;

      // Kick off the reply action automatically - we will pop the phone ui once we get an action
      // result and can show the action menu
      timeline_actions_invoke_action(reply_action, item, prv_ancs_response_action_result_handler,
                                     item);
      break;
    default:
      break;
  }
}

//! Action bar click handlers
static void prv_answer_click_handler(ClickRecognizerRef recognizer, void *unused) {
  prv_stop_ringing();
  phone_call_answer();
  prv_clear_note();

  if (s_phone_ui_data->show_ongoing_call_ui) {
    prv_action_bar_setup(PhoneCallActions_Decline);
    prv_start_call_duration_timer();
    prv_set_state(PhoneScreenOnCall);
    prv_show_hint();
  } else {
    prv_action_bar_setup(PhoneCallActions_None);
    prv_set_state(PhoneScreenAccepted);
    prv_window_pop_with_delay(ACCEPT_DELAY_MS);
  }

  prv_set_answer_window();
}

static void prv_decline_call(void) {
  prv_stop_ringing();
  phone_call_decline();

  const bool was_on_call = (s_phone_ui_data->state == PhoneScreenOnCall);
  prv_stop_call_duration_timer();
  prv_clear_note();
  s_phone_ui_data->show_hint = false;
  prv_action_bar_setup(PhoneCallActions_None);
  prv_set_state(was_on_call ? PhoneScreenEnded : PhoneScreenDeclined);
}

static void prv_decline_click_handler(ClickRecognizerRef recognizer, void *unused) {
  if (s_phone_ui_data->guard && !s_phone_ui_data->confirm_pending) {
    const bool ringing = (s_phone_ui_data->state == PhoneScreenRinging);
    prv_set_note(pbl_i18n_get(ringing ? "Press again to decline" : "Press again to hang up",
                              s_phone_ui_data),
                 PhoneNoteQuestion, CONFIRM_MS);
    s_phone_ui_data->confirm_pending = true;
    return;
  }
  prv_decline_call();
  prv_window_pop_with_delay((s_phone_ui_data->state == PhoneScreenEnded) ? CALL_END_DELAY_MS
                                                                         : DECLINE_DELAY_MS);
}

static void prv_sms_reply_click_handler(ClickRecognizerRef recognizer, void *unused) {
  prv_decline_call();
  s_phone_ui_data->open_reply_menu_on_pop = true;

  const TimelineItemAction *reply_action =
      timeline_item_find_reply_action(s_phone_ui_data->call_response_item);

  switch (reply_action->type) {
    case TimelineItemActionTypeResponse:
      // On Android, we just open the action menu at the same time we pop the window
      prv_window_pop_with_delay(SMS_REPLY_DELAY_MS);
      break;
    case TimelineItemActionTypeAncsResponse:
      // On iOS, show the "Call Declined" animation and send the AncsResponse message shortly after
      // We hold the phone UI up until timeline_actions responds or another call comes in
      s_phone_ui_data->window_pop_timer = evented_timer_register(
          SMS_REPLY_IOS_DELAY_MS, false /* repeating */, prv_open_reply_action_menu, nullptr);
      break;
    default:
      break;
  }
}

// Holding SELECT hands the call to the RTS Console app, which shows it with the audio controls;
// the call itself goes on. This screen goes away: it is a modal, so it would otherwise stay on
// top of the app.
static void prv_open_rts_console_handler(ClickRecognizerRef recognizer, void *unused) {
  const PhoneScreenState state = s_phone_ui_data->state;
  if ((state != PhoneScreenRinging) && (state != PhoneScreenOnCall) &&
      (state != PhoneScreenCalling)) {
    return;
  }
  const Uuid uuid = RTS_CONSOLE_UUID;
  const AppInstallId id = app_install_get_id_for_uuid(&uuid);
  if (id == INSTALL_ID_INVALID) {
    prv_set_note(pbl_i18n_get("The Calls app is not installed", s_phone_ui_data), PhoneNoteError,
                 NOTE_MS);
    return;
  }
  prv_window_pop();
  app_manager_put_launch_app_event(&(AppLaunchEventConfig){
    .id = id,
    .common.reason = APP_LAUNCH_USER,
    .common.button = BUTTON_ID_SELECT,
  });
}

static void prv_pop_click_handler(ClickRecognizerRef recognizer, void *unused) {
  prv_stop_ringing();
  prv_window_pop();
}

//! Action bar setup functions
static void prv_set_action_bar_icon(ButtonId button, ResourceId resource, GBitmap *storage) {
  if (resource == RESOURCE_ID_INVALID) {
    action_bar_layer_clear_icon(&s_phone_ui_data->action_bar, button);
    return;
  }

  gbitmap_deinit(storage);
  gbitmap_init_with_resource_system(storage, SYSTEM_APP, resource);
  action_bar_layer_set_icon(&s_phone_ui_data->action_bar, button, storage);
}

// Names can sometimes actually be phone numbers. We're assuming that phone numbers will always
// match /^[() +0-9-]+$/
static bool prv_is_string_a_phone_number(const char *name) {
  size_t length = strlen(name);

  // Blocked/unknown numbers on Android start with a '-'
  if ((name[0] == '-') || (length == 0)) {
    return false;
  }

  for (size_t i = 0; i < length; ++i) {
    unsigned char chr = name[i];
    if ((chr != '(') && (chr != ')') && (chr != '+') && (chr != ' ') && (chr != '-') &&
        (chr != '.') && !isdigit(chr)) {
      return false;
    }
  }
  return true;
}

// Returns the appropriate app id for the given phone number and call source
static const char *prv_get_app_id(const char *number, PhoneCallSource source) {
  if (!number) {
    return nullptr;
  }

  // Select appropriate app id
  switch (source) {
    case PhoneCallSource_PP:
      // We require the this to be a valid number when coming from PP
      if (prv_is_string_a_phone_number(number)) {
        return ANDROID_PHONE_KEY;
      }
      break;
    case PhoneCallSource_ANCS:
    case PhoneCallSource_ANCS_Legacy:
      return IOS_PHONE_KEY;
      break;
  }

  return nullptr;
}

// Checks for the existence of a call reply action in the notif pref db and loads it into
// a timeline item
static bool prv_load_sms_reply_action(const char *number, PhoneCallSource source) {
  const char *app_id = prv_get_app_id(number, source);

  if (!app_id) {
    return false;
  }

  // Load actions from prefs db and determine if we have an SMS reply option
  iOSNotifPrefs *notif_prefs = ios_notif_pref_db_get_prefs((uint8_t *)app_id, strlen(app_id));
  if (!notif_prefs) {
    return false;
  }

  // Add attributes to the timeline item for contact lookup
  AttributeList attributes = {};

  attribute_list_add_cstring(&attributes, AttributeIdSender, number);
  attribute_list_add_cstring(&attributes, AttributeIdiOSAppIdentifier, app_id);

  TimelineItem *item = timeline_item_create_with_attributes(
      0, 0, TimelineItemTypeNotification, LayoutIdUnknown, &attributes, &notif_prefs->action_group);
  bool rv = false;

  // Make sure we have a reply action (this properly handles NULL items)
  const TimelineItemAction *reply_action = timeline_item_find_reply_action(item);
  if (reply_action) {
    s_phone_ui_data->call_response_item = item;
    rv = true;

    if (reply_action->type == TimelineItemActionTypeResponse) {
      item->header.id = (Uuid)UUID_SEND_SMS;
    }
  } else {
    timeline_item_destroy(item);
  }

  attribute_list_destroy_list(&attributes);
  ios_notif_pref_db_free_prefs(notif_prefs);

  return rv;
}

//! Action bar click configurations
static void prv_click_config_provider(void *context) {
  if (s_phone_ui_data->up_action) {
    window_single_click_subscribe(BUTTON_ID_UP, s_phone_ui_data->up_action);
  }

  if (s_phone_ui_data->select_action) {
    window_single_click_subscribe(BUTTON_ID_SELECT, s_phone_ui_data->select_action);
  }
  window_long_click_subscribe(BUTTON_ID_SELECT, LONG_PRESS_MS, prv_open_rts_console_handler,
                              nullptr);

  if (s_phone_ui_data->down_action) {
    window_single_click_subscribe(BUTTON_ID_DOWN, s_phone_ui_data->down_action);
  }

  window_single_click_subscribe(BUTTON_ID_BACK, prv_pop_click_handler);
}

static void prv_action_bar_setup(PhoneCallActions actions) {
  s_phone_ui_data->up_action = nullptr;
  s_phone_ui_data->select_action = nullptr;
  s_phone_ui_data->down_action = nullptr;

  ResourceId up_icon = RESOURCE_ID_INVALID;
  ResourceId select_icon = RESOURCE_ID_INVALID;
  ResourceId down_icon = RESOURCE_ID_INVALID;

  if (actions & PhoneCallActions_Answer) {
    s_phone_ui_data->up_action = prv_answer_click_handler;
    up_icon = RESOURCE_ID_ACTION_BAR_ICON_CHECK;
  }

  if (actions & PhoneCallActions_Reply) {
    s_phone_ui_data->select_action = prv_sms_reply_click_handler;
    select_icon = RESOURCE_ID_ACTION_BAR_ICON_SMS;
  } else if ((actions != PhoneCallActions_None) && s_phone_ui_data->rts_console_installed) {
    // Nothing on a short press; the dots say there is more behind a long one.
    select_icon = RESOURCE_ID_ACTION_BAR_ICON_MORE;
  }

  if (actions & PhoneCallActions_Decline) {
    s_phone_ui_data->down_action = prv_decline_click_handler;
    down_icon = RESOURCE_ID_ACTION_BAR_ICON_X;
  }

  prv_set_action_bar_icon(BUTTON_ID_UP, up_icon, &s_phone_ui_data->up_bitmap);
  prv_set_action_bar_icon(BUTTON_ID_SELECT, select_icon, &s_phone_ui_data->select_bitmap);
  prv_set_action_bar_icon(BUTTON_ID_DOWN, down_icon, &s_phone_ui_data->down_bitmap);

  action_bar_layer_set_click_config_provider(&s_phone_ui_data->action_bar,
                                             prv_click_config_provider);
}

static void prv_phone_ui_deinit(void) {
  if (s_phone_ui_data == nullptr) {
    return;
  }

  gbitmap_deinit(&s_phone_ui_data->up_bitmap);
  gbitmap_deinit(&s_phone_ui_data->select_bitmap);
  gbitmap_deinit(&s_phone_ui_data->down_bitmap);

  evented_timer_cancel(s_phone_ui_data->call_duration_timer);
  evented_timer_cancel(s_phone_ui_data->window_pop_timer);
  evented_timer_cancel(s_phone_ui_data->hint_timer);
  evented_timer_cancel(s_phone_ui_data->guard_timer);
  evented_timer_cancel(s_phone_ui_data->note_timer);

  action_bar_layer_deinit(&s_phone_ui_data->action_bar);
  layer_deinit(&s_phone_ui_data->body);

  pbl_i18n_free_all(s_phone_ui_data);

  prv_stop_ringing();

  window_deinit(&s_phone_ui_data->window);

  timeline_item_destroy(s_phone_ui_data->call_response_item);

  pbl_free(s_phone_ui_data);

  s_phone_ui_data = nullptr;
}

static void prv_handle_window_unload(Window *window) {
  prv_phone_ui_deinit();
}

//! Window destroy functions
//! Currently only 1 call window can exist at a time
static void prv_window_pop(void) {
  if (s_phone_ui_data == nullptr) {
    // Check to make sure we didn't get popped already.
    // There could possibly be 2 of these callback in the queue at time if this is called right
    // after a prv_pop_with_delay
    return;
  }

  if (s_phone_ui_data->open_reply_menu_on_pop) {
    prv_open_reply_action_menu(nullptr);
  }

  window_stack_remove(&s_phone_ui_data->window, true /* animated */);

  // The window_stack_remove() call should run the unload handler (which deinits the ui),
  // but in the rare case that the window never loaded (i.e. a higher priority modal was up)
  // then we could leak the phone_ui data and assert on the next phone call.
  // Deinit again to cover this case (will be a no-op) if the window was already deinited.
  prv_phone_ui_deinit();
}

static void prv_window_pop_cb(void *unused) {
  s_phone_ui_data->window_pop_timer = EVENTED_TIMER_INVALID_ID;
  prv_window_pop();
}

static void prv_window_pop_with_delay(uint32_t delay_ms) {
  evented_timer_cancel(s_phone_ui_data->window_pop_timer);
  s_phone_ui_data->window_pop_timer =
      evented_timer_register(delay_ms, false /* repeating */, prv_window_pop_cb, nullptr);
}

//! Window setup
//! Currently only 1 call window can exist at a time
static void prv_phone_ui_init(void) {
  PBL_ASSERTN(s_phone_ui_data == nullptr);

  s_phone_ui_data = pbl_zalloc_check(sizeof(PhoneUIData));
  pbl_wallclock_work_init(&s_phone_ui_data->ring_timer, prv_ring);

  const Uuid uuid = RTS_CONSOLE_UUID;
  s_phone_ui_data->rts_console_installed =
      (app_install_get_id_for_uuid(&uuid) != INSTALL_ID_INVALID);

  Window *window = &s_phone_ui_data->window;

  window_init(window, WINDOW_NAME("Phone"));
  window_set_status_bar_icon(window, (GBitmap *)&s_status_icon_phone_bitmap);
  window_set_window_handlers(&s_phone_ui_data->window, &(WindowHandlers){
                                                         .unload = prv_handle_window_unload,
                                                       });
  window_set_overrides_back_button(window, true);
  window_set_background_color(window, GColorWhite);
#ifdef CONFIG_TOUCH
  // A sleeve on the glass must not answer, decline or hang up: only the buttons act here.
  window_set_touch_bridge_disabled(window, true);
#endif

  layer_init(&s_phone_ui_data->body, &window->layer.bounds);
  layer_set_update_proc(&s_phone_ui_data->body, prv_body_update_proc);
  layer_add_child(&window->layer, &s_phone_ui_data->body);

  action_bar_layer_init(&s_phone_ui_data->action_bar);
  action_bar_layer_set_background_color(&s_phone_ui_data->action_bar, GColorBlack);
  action_bar_layer_add_to_window(&s_phone_ui_data->action_bar, window);

  modal_window_push(window, ModalPriorityCritical, true /* animated */);
}

static bool prv_check_popups_are_blocked(void) {
  if (launcher_popups_are_blocked()) {
    PBL_LOG_INFO("Ignoring call event. Popups are blocked");
    return true;
  }
  return false;
}

//!
//! API for updating / creating the phone UI
//!
void phone_ui_handle_incoming_call(PebblePhoneCaller *caller, bool show_ongoing_call_ui,
                                   PhoneCallSource source) {
  if (prv_check_popups_are_blocked()) {
    return;
  }

  if (s_phone_ui_data) {
    // In this case we are waiting to pop the window and a new event has come in.
    // Pop it immediately and then set up for the new event
    prv_window_pop();
  }

  prv_phone_ui_init();
  s_phone_ui_data->show_ongoing_call_ui = show_ongoing_call_ui;
  s_phone_ui_data->state = PhoneScreenRinging;

  bool can_reply = false;
  if (caller) {
    prv_set_caller(caller);

    // Check if we support sms reply
    can_reply = prv_load_sms_reply_action(caller->number, source);
  }

  uint8_t actions = PhoneCallActions_Decline | PhoneCallActions_Answer;
  if (can_reply) {
    actions |= PhoneCallActions_Reply;
  }
  prv_action_bar_setup(actions);
  prv_arm_guard();
  prv_show_hint();

  prv_start_ringing();
}

void phone_ui_handle_outgoing_call(PebblePhoneCaller *caller) {
  if (s_phone_ui_data) {
    // In this case we are waiting to pop the window and a new event has come in.
    // Pop it immediately and then set up for the new event
    prv_window_pop();
  }

  prv_phone_ui_init();
  s_phone_ui_data->state = PhoneScreenCalling;

  if (caller) {
    prv_set_caller(caller);
  }

  prv_action_bar_setup(PhoneCallActions_None);

  prv_window_pop_with_delay(OUTGOING_CALL_DELAY_MS);
}

void phone_ui_handle_missed_call(void) {
  if (!s_phone_ui_data) {
    return;
  }

  prv_stop_ringing();
  prv_clear_note();
  s_phone_ui_data->show_hint = false;
  prv_action_bar_setup(PhoneCallActions_None);
  prv_set_state(PhoneScreenMissed);

  prv_window_pop_with_delay(MISSED_CALL_DELAY_MS);
}

void phone_ui_handle_call_start(bool can_decline) {
  if (!s_phone_ui_data) {
    PBL_LOG_ERR("Can't handle call start, UI isn't setup");
    return;
  }

  prv_stop_ringing();
  prv_clear_note();

  const bool already_on_call = (s_phone_ui_data->state == PhoneScreenOnCall);
  prv_action_bar_setup(can_decline ? PhoneCallActions_Decline : PhoneCallActions_None);
  prv_start_call_duration_timer();
  prv_set_state(PhoneScreenOnCall);
  if (!already_on_call) {
    // Answered on the phone: the screen just changed under the user's thumb.
    prv_arm_guard();
    prv_show_hint();
  }
  prv_set_answer_window();
}

void phone_ui_handle_call_end(bool call_accepted, bool disconnected) {
  if (!s_phone_ui_data) {
    PBL_LOG_ERR("Can't handle call end, UI isn't setup");
    return;
  }

  prv_stop_ringing();

  const bool was_on_call = (s_phone_ui_data->state == PhoneScreenOnCall);
  prv_stop_call_duration_timer();
  prv_clear_note();
  s_phone_ui_data->show_hint = false;
  prv_action_bar_setup(PhoneCallActions_None);

  if (was_on_call) {
    prv_set_state(PhoneScreenEnded);
  } else if (call_accepted) {
    prv_set_state(PhoneScreenAccepted);
  } else if (disconnected) {
    prv_set_state(PhoneScreenDisconnected);
  } else {
    prv_set_state(PhoneScreenDeclined);
  }

  prv_window_pop_with_delay(CALL_END_DELAY_MS);
}

void phone_ui_handle_call_hide(void) {
  prv_window_pop();
}

void phone_ui_handle_caller_id(PebblePhoneCaller *caller) {
  if (!s_phone_ui_data) {
    PBL_LOG_ERR("Can't update caller id, UI isn't setup");
    return;
  }

  if (caller) {
    prv_set_caller(caller);
  }
}
