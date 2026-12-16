/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "grid_layer.h"

#include <pbl/kernel/compiler.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>
#include <pbl/util/uuid.h>

#include <applib/app_malloc.h>
#include <applib/fonts/fonts.h>
#include <applib/graphics/gdraw_command_transforms.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/text.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/click.h>
#include <process_management/app_manager.h>
#include <process_management/process_manager.h>
#include <resource/resource_ids.auto.h>
#include <shell/prefs.h>
#include <shell/system_theme.h>

#ifdef CONFIG_TOUCH
#include <applib/ui/recognizer/swipe.h>
#include <applib/ui/recognizer/tap.h>
#endif

#define LAUNCHER_GRID_LAYER_GENERIC_APP_ICON (RESOURCE_ID_MENU_LAYER_GENERIC_WATCHAPP_ICON)
#define LAUNCHER_GRID_LAYER_NO_PAGE          (UINT16_MAX)
//! Height of the strip along the bottom that carries the highlighted app's name and the page dots
#define LAUNCHER_GRID_LAYER_NAME_STRIP_HEIGHT (60)
#define LAUNCHER_GRID_LAYER_NAME_HEIGHT       (28)
//! The highlighted app's glance subtitle sits this far under the top of the name
#define LAUNCHER_GRID_LAYER_SUBTITLE_OFFSET_Y (25)
#define LAUNCHER_GRID_LAYER_SUBTITLE_HEIGHT   (24)
#define LAUNCHER_GRID_LAYER_BADGE_RADIUS      (4)
#define LAUNCHER_GRID_LAYER_HIGHLIGHT_INSET   (4)
#define LAUNCHER_GRID_LAYER_HIGHLIGHT_RADIUS  (8)
#define LAUNCHER_GRID_LAYER_DOT_RADIUS        (3)
#define LAUNCHER_GRID_LAYER_DOT_SPACING       (12)
#define LAUNCHER_GRID_LAYER_BUTTON_REPEAT_MS  (100)

////////////////////
// Geometry

static uint16_t prv_count(const LauncherGridLayer *grid) {
  return grid->data_source ? app_menu_data_source_get_count(grid->data_source) : (uint16_t)0;
}

static uint16_t prv_num_pages(const LauncherGridLayer *grid) {
  return PBL_MAX(1, PBL_DIV_ROUND_UP(prv_count(grid), LAUNCHER_GRID_LAYER_CELLS_PER_PAGE));
}

static uint16_t prv_page_of(uint16_t index) {
  return index / LAUNCHER_GRID_LAYER_CELLS_PER_PAGE;
}

static GRect prv_grid_area(const LauncherGridLayer *grid) {
  GRect area = grid->layer.bounds;
  area.size.h -= LAUNCHER_GRID_LAYER_NAME_STRIP_HEIGHT;
  return area;
}

//! The cell rect for slot \a slot (0..CELLS_PER_PAGE-1) of the current page. The few pixels the
//! columns and rows do not divide evenly are split onto both sides so the grid stays centred.
static GRect prv_cell_rect(const LauncherGridLayer *grid, uint16_t slot) {
  const GRect area = prv_grid_area(grid);
  const int16_t cell_w = area.size.w / LAUNCHER_GRID_LAYER_COLUMNS;
  const int16_t cell_h = area.size.h / LAUNCHER_GRID_LAYER_ROWS;
  const int16_t pad_x = (area.size.w - (cell_w * LAUNCHER_GRID_LAYER_COLUMNS)) / 2;
  const int16_t pad_y = (area.size.h - (cell_h * LAUNCHER_GRID_LAYER_ROWS)) / 2;
  const int16_t col = slot % LAUNCHER_GRID_LAYER_COLUMNS;
  const int16_t row = slot / LAUNCHER_GRID_LAYER_COLUMNS;
  return GRect(area.origin.x + pad_x + (col * cell_w), area.origin.y + pad_y + (row * cell_h),
               cell_w, cell_h);
}

////////////////////
// Icons

static void prv_unload_icons(LauncherGridLayer *grid) {
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(grid->icons); i++) {
    if (grid->icons[i] && (grid->icons[i] != grid->fallback_icon)) {
      kino_reel_destroy(grid->icons[i]);
    }
    grid->icons[i] = nullptr;
  }
  grid->loaded_page = LAUNCHER_GRID_LAYER_NO_PAGE;
}

static KinoReel *prv_create_icon(LauncherGridLayer *grid, AppMenuNode *node, GSize max_size) {
  KinoReel *icon = nullptr;
  if (node && node->icon_resource_id) {
    icon = kino_reel_create_with_resource_system(node->app_num, node->icon_resource_id);
  }
  if (icon) {
    const GSize size = kino_reel_get_size(icon);
    if ((size.w > max_size.w) || (size.h > max_size.h)) {
      kino_reel_destroy(icon);
      icon = nullptr;
    }
  }
  return icon ?: grid->fallback_icon;
}

//! Only one page of icons is resident at a time; a page holds at most CELLS_PER_PAGE of them.
static void prv_load_icons_for_page(LauncherGridLayer *grid, uint16_t page) {
  if (grid->loaded_page == page) {
    return;
  }
  prv_unload_icons(grid);

  const GRect cell = prv_cell_rect(grid, 0);
  const GSize max_size = GSize(cell.size.w - (2 * LAUNCHER_GRID_LAYER_HIGHLIGHT_INSET),
                               cell.size.h - (2 * LAUNCHER_GRID_LAYER_HIGHLIGHT_INSET));
  const uint16_t count = prv_count(grid);
  for (uint16_t slot = 0; slot < LAUNCHER_GRID_LAYER_CELLS_PER_PAGE; slot++) {
    const uint16_t index = (page * LAUNCHER_GRID_LAYER_CELLS_PER_PAGE) + slot;
    if (index >= count) {
      break;
    }
    AppMenuNode *node = app_menu_data_source_get_node_at_index(grid->data_source, index);
    grid->icons[slot] = prv_create_icon(grid, node, max_size);
  }
  grid->loaded_page = page;
}

// Launcher icons are drawn as one tone, the same luminance tint the list launcher applies
// (app_glance_structured.c), so dark mode and the accent colour behave identically in both.

typedef struct GridIconDrawCommandProcessor {
  GDrawCommandProcessor draw_command_processor;
  GColor8 *luminance_tint_lookup_table;
} GridIconDrawCommandProcessor;

static void prv_icon_draw_command_process(GDrawCommandProcessor *processor,
                                          GDrawCommand *processed_command,
                                          [[maybe_unused]] size_t processed_command_max_size,
                                          [[maybe_unused]] const GDrawCommandList *list,
                                          [[maybe_unused]] const GDrawCommand *command) {
  GridIconDrawCommandProcessor *data = (GridIconDrawCommandProcessor *)processor;
  const GColor fill_color = gdraw_command_get_fill_color(processed_command);
  const GColor tinted_fill_color = gcolor_perform_lookup_using_color_luminance_and_multiply_alpha(
      fill_color, data->luminance_tint_lookup_table);
  gdraw_command_replace_color(processed_command, fill_color, tinted_fill_color);
  gdraw_command_set_fill_color(processed_command, tinted_fill_color);

  const GColor stroke_color = gdraw_command_get_stroke_color(processed_command);
  gdraw_command_set_stroke_color(processed_command,
                                 gcolor_perform_lookup_using_color_luminance_and_multiply_alpha(
                                     stroke_color, data->luminance_tint_lookup_table));
}

typedef struct GridIconBitmapProcessor {
  GBitmapProcessor bitmap_processor;
  GCompOp saved_compositing_mode;
  GColor saved_tint_color;
  GColor desired_tint_color;
} GridIconBitmapProcessor;

static void prv_icon_bitmap_pre(GBitmapProcessor *processor, GContext *ctx,
                                [[maybe_unused]] const GBitmap **bitmap_to_use,
                                [[maybe_unused]] GRect *global_grect_to_use) {
  GridIconBitmapProcessor *data = (GridIconBitmapProcessor *)processor;
  data->saved_compositing_mode = ctx->draw_state.compositing_mode;
  data->saved_tint_color = ctx->draw_state.tint_color;
  ctx->draw_state.compositing_mode = GCompOpTintLuminance;
  ctx->draw_state.tint_color = data->desired_tint_color;
}

static void prv_icon_bitmap_post(GBitmapProcessor *processor, GContext *ctx,
                                 [[maybe_unused]] const GBitmap *bitmap_used,
                                 [[maybe_unused]] const GRect *global_clipped_grect_used) {
  GridIconBitmapProcessor *data = (GridIconBitmapProcessor *)processor;
  ctx->draw_state.compositing_mode = data->saved_compositing_mode;
  ctx->draw_state.tint_color = data->saved_tint_color;
}

static void prv_draw_icon(GContext *ctx, KinoReel *icon, GPoint origin, GColor tint) {
  GridIconBitmapProcessor bitmap_processor = {
    .bitmap_processor = {.pre = prv_icon_bitmap_pre, .post = prv_icon_bitmap_post},
    .desired_tint_color = tint,
  };
  GColor8 lookup_table[GCOLOR8_COMPONENT_NUM_VALUES] = {};
  gcolor_tint_luminance_lookup_table_init(tint, lookup_table);
  GridIconDrawCommandProcessor draw_command_processor = {
    .draw_command_processor.command = prv_icon_draw_command_process,
    .luminance_tint_lookup_table = lookup_table,
  };
  KinoReelProcessor processor = {
    .bitmap_processor = &bitmap_processor.bitmap_processor,
    .draw_command_processor = &draw_command_processor.draw_command_processor,
  };
  kino_reel_draw_processed(icon, ctx, origin, &processor);
}

////////////////////
// Glances

//! Apps whose subtitle is always there (Settings' battery level, the current watchface's name), so
//! a dot on them would never mean anything; they still show the subtitle when highlighted
static bool prv_node_has_permanent_subtitle(const AppMenuNode *node) {
  static const Uuid s_permanent_subtitle_apps[] = {
    // Settings
    {0x07, 0xe0, 0xd9, 0xcb, 0x89, 0x57, 0x4b, 0xf7, 0x9d, 0x42, 0x35, 0xbf, 0x47, 0xca, 0xad,
     0xfe},
    // Watchfaces
    {0x18, 0xe4, 0x43, 0xce, 0x38, 0xfd, 0x47, 0xc8, 0x84, 0xd5, 0x6d, 0x0c, 0x77, 0x5f, 0xbe,
     0x55},
  };
  for (unsigned int i = 0; i < PBL_ARRAY_SIZE(s_permanent_subtitle_apps); i++) {
    if (uuid_equal(&s_permanent_subtitle_apps[i], &node->uuid)) {
      return true;
    }
  }
  return false;
}

static bool prv_node_has_subtitle(LauncherGridLayer *grid, GContext *ctx, AppMenuNode *node) {
  if (!node || prv_node_has_permanent_subtitle(node)) {
    return false;
  }
  const GRect box = GRect(0, 0, grid->layer.bounds.size.w, LAUNCHER_GRID_LAYER_SUBTITLE_HEIGHT);
  GSize size;
  launcher_app_glance_service_draw_subtitle_for_app_node(&grid->glance_service, ctx, &box, node,
                                                         false, &size);
  return size.w > 0;
}

static void prv_glance_changed(void *context) {
  LauncherGridLayer *grid = context;
  layer_mark_dirty(&grid->layer);
}

////////////////////
// Drawing

static void prv_launch_app_cb(void *data) {
  app_manager_put_launch_app_event(&(AppLaunchEventConfig){
    .id = (AppInstallId)(intptr_t)data,
    .common.reason = APP_LAUNCH_USER,
    .common.button = BUTTON_ID_SELECT,
  });
}

static void prv_draw_page_dots(LauncherGridLayer *grid, GContext *ctx, uint16_t page,
                               uint16_t num_pages, GColor color) {
  if (num_pages < 2) {
    return;
  }
  const GRect bounds = grid->layer.bounds;
  const int16_t width = (int16_t)((num_pages - 1) * LAUNCHER_GRID_LAYER_DOT_SPACING);
  const int16_t start_x = (bounds.size.w - width) / 2;
  const int16_t y = bounds.size.h - (2 * LAUNCHER_GRID_LAYER_DOT_RADIUS) - 2;
  graphics_context_set_fill_color(ctx, color);
  graphics_context_set_stroke_color(ctx, color);
  for (uint16_t i = 0; i < num_pages; i++) {
    const GPoint center = GPoint(start_x + (i * LAUNCHER_GRID_LAYER_DOT_SPACING), y);
    if (i == page) {
      graphics_fill_circle(ctx, center, LAUNCHER_GRID_LAYER_DOT_RADIUS);
    } else {
      graphics_draw_circle(ctx, center, LAUNCHER_GRID_LAYER_DOT_RADIUS);
    }
  }
}

static void prv_update_proc(Layer *layer, GContext *ctx) {
  LauncherGridLayer *grid = (LauncherGridLayer *)layer;
  const GRect bounds = layer->bounds;
  const GColor bg_color = system_theme_get_bg_color();
  const GColor fg_color = system_theme_get_fg_color();
  const GColor highlight_color = shell_prefs_get_theme_highlight_color();

  graphics_context_set_fill_color(ctx, bg_color);
  graphics_fill_rect(ctx, &bounds);

  const uint16_t count = prv_count(grid);
  const uint16_t page = prv_page_of(grid->selected_index);
  prv_load_icons_for_page(grid, page);

  for (uint16_t slot = 0; slot < LAUNCHER_GRID_LAYER_CELLS_PER_PAGE; slot++) {
    const uint16_t index = (page * LAUNCHER_GRID_LAYER_CELLS_PER_PAGE) + slot;
    if (index >= count) {
      break;
    }
    const GRect cell = prv_cell_rect(grid, slot);
    const bool is_highlighted = (index == grid->selected_index);
    GColor tint = fg_color;
    if (is_highlighted) {
      const GRect highlight = grect_inset(cell, GEdgeInsets(LAUNCHER_GRID_LAYER_HIGHLIGHT_INSET));
      graphics_context_set_fill_color(ctx, highlight_color);
      graphics_fill_round_rect(ctx, &highlight, LAUNCHER_GRID_LAYER_HIGHLIGHT_RADIUS, GCornersAll);
      tint = PBL_IF_COLOR_ELSE(gcolor_legible_over(highlight_color), bg_color);
    }
    KinoReel *icon = grid->icons[slot];
    if (icon) {
      const GSize size = kino_reel_get_size(icon);
      const GPoint origin = GPoint(cell.origin.x + ((cell.size.w - size.w) / 2),
                                   cell.origin.y + ((cell.size.h - size.h) / 2));
      prv_draw_icon(ctx, icon, origin, tint);

      // A dot on the icon's top right corner when the app's glance has a second line to show,
      // except for the apps whose second line is always there
      AppMenuNode *node = app_menu_data_source_get_node_at_index(grid->data_source, index);
      if (prv_node_has_subtitle(grid, ctx, node)) {
        const GPoint center = GPoint(origin.x + size.w, origin.y);
        graphics_context_set_fill_color(ctx, is_highlighted ? highlight_color : bg_color);
        graphics_fill_circle(ctx, center, LAUNCHER_GRID_LAYER_BADGE_RADIUS + 1);
        graphics_context_set_fill_color(ctx, is_highlighted ? tint : highlight_color);
        graphics_fill_circle(ctx, center, LAUNCHER_GRID_LAYER_BADGE_RADIUS);
      }
    }
  }

  // The highlighted app's name, then the page dots under it
  if (count > 0) {
    AppMenuNode *node =
        app_menu_data_source_get_node_at_index(grid->data_source, grid->selected_index);
    const GRect name_rect = GRect(4, bounds.size.h - LAUNCHER_GRID_LAYER_NAME_STRIP_HEIGHT,
                                  bounds.size.w - 8, LAUNCHER_GRID_LAYER_NAME_HEIGHT);
    graphics_context_set_text_color(ctx, fg_color);
    graphics_draw_text(ctx, (node && node->name) ? node->name : "",
                       fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD), name_rect,
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);

    // Its glance's second line, the same live text the list shows under the name
    const GRect subtitle_rect =
        GRect(name_rect.origin.x, name_rect.origin.y + LAUNCHER_GRID_LAYER_SUBTITLE_OFFSET_Y,
              name_rect.size.w, LAUNCHER_GRID_LAYER_SUBTITLE_HEIGHT);
    launcher_app_glance_service_draw_subtitle_for_app_node(&grid->glance_service, ctx,
                                                           &subtitle_rect, node, true, nullptr);
  }
  prv_draw_page_dots(grid, ctx, page, prv_num_pages(grid), fg_color);

  // Launch only after the frame showing the final highlight is drawn, as the list launcher does,
  // because the compositor's transition animation starts from what is on the display.
  if (grid->app_to_launch_after_next_render != INSTALL_ID_INVALID) {
    const AppInstallId install_id = grid->app_to_launch_after_next_render;
    grid->app_to_launch_after_next_render = INSTALL_ID_INVALID;
    process_manager_send_callback_event_to_process(PebbleTask_App, prv_launch_app_cb,
                                                   (void *)(uintptr_t)install_id);
  }
}

////////////////////
// Selection and launch

static void prv_set_selection(LauncherGridLayer *grid, uint16_t index) {
  const uint16_t count = prv_count(grid);
  grid->selected_index = (count == 0) ? 0 : PBL_MIN(index, (uint16_t)(count - 1));
  layer_mark_dirty(&grid->layer);
}

static void prv_launch_selected(LauncherGridLayer *grid) {
  if (prv_count(grid) == 0 || (grid->app_to_launch_after_next_render != INSTALL_ID_INVALID)) {
    return;
  }
  AppMenuNode *node =
      app_menu_data_source_get_node_at_index(grid->data_source, grid->selected_index);
  if (!node) {
    return;
  }
  // No more input once a launch is under way
  if (grid->window) {
    window_set_click_config_provider(grid->window, nullptr);
  }
  grid->app_to_launch_after_next_render = node->install_id;
  layer_mark_dirty(&grid->layer);
}

static void prv_step(LauncherGridLayer *grid, int delta) {
  const uint16_t count = prv_count(grid);
  if (count == 0) {
    return;
  }
  int next = (int)grid->selected_index + delta;
  if ((next < 0) || (next >= count)) {
    if (!shell_prefs_get_menu_scroll_wrap_around_enable()) {
      return;
    }
    next = (next < 0) ? (count - 1) : 0;
  }
  prv_set_selection(grid, (uint16_t)next);
}

//! Turn the page, keeping the highlight in the same slot when the new page has one there
static void prv_turn_page(LauncherGridLayer *grid, int delta) {
  const int page = (int)prv_page_of(grid->selected_index) + delta;
  if ((page < 0) || (page >= prv_num_pages(grid))) {
    return;
  }
  const uint16_t slot = grid->selected_index % LAUNCHER_GRID_LAYER_CELLS_PER_PAGE;
  prv_set_selection(grid, (uint16_t)((page * LAUNCHER_GRID_LAYER_CELLS_PER_PAGE) + slot));
}

////////////////////
// Buttons

static void prv_up_click(ClickRecognizerRef recognizer, void *context) {
  prv_step(context, -1);
}

static void prv_down_click(ClickRecognizerRef recognizer, void *context) {
  prv_step(context, 1);
}

static void prv_select_click(ClickRecognizerRef recognizer, void *context) {
  prv_launch_selected(context);
}

static void prv_click_config(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, LAUNCHER_GRID_LAYER_BUTTON_REPEAT_MS,
                                          prv_up_click);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, LAUNCHER_GRID_LAYER_BUTTON_REPEAT_MS,
                                          prv_down_click);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select_click);
}

////////////////////
// Touch

#ifdef CONFIG_TOUCH
static void prv_tap_cb(const Recognizer *recognizer, RecognizerEvent event) {
  if (event != RecognizerEvent_Completed) {
    return;
  }
  LauncherGridLayer *grid = recognizer_get_user_data(recognizer);
  const GPoint point = tap_recognizer_get_tap_point(recognizer);
  const uint16_t page = prv_page_of(grid->selected_index);
  for (uint16_t slot = 0; slot < LAUNCHER_GRID_LAYER_CELLS_PER_PAGE; slot++) {
    const GRect cell = prv_cell_rect(grid, slot);
    if (!grect_contains_point(&cell, &point)) {
      continue;
    }
    const uint16_t index = (page * LAUNCHER_GRID_LAYER_CELLS_PER_PAGE) + slot;
    if (index < prv_count(grid)) {
      prv_set_selection(grid, index);
      prv_launch_selected(grid);
    }
    return;
  }
}

static void prv_swipe_cb(const Recognizer *recognizer, RecognizerEvent event) {
  if (event != RecognizerEvent_Completed) {
    return;
  }
  LauncherGridLayer *grid = recognizer_get_user_data(recognizer);
  if (grid->app_to_launch_after_next_render != INSTALL_ID_INVALID) {
    return;
  }
  switch (swipe_recognizer_get_direction(recognizer)) {
    case SwipeDirection_Up:
      prv_turn_page(grid, 1);
      break;
    case SwipeDirection_Down:
      prv_turn_page(grid, -1);
      break;
    case SwipeDirection_Right:
      // Back, the same gesture as every other window
      app_window_stack_pop(true);
      break;
    default:
      break;
  }
}
#endif

////////////////////
// Public API

void launcher_grid_layer_init(LauncherGridLayer *grid, AppMenuDataSource *data_source) {
  if (!grid) {
    return;
  }
  *grid = (LauncherGridLayer){
    .data_source = data_source,
    .loaded_page = LAUNCHER_GRID_LAYER_NO_PAGE,
    .app_to_launch_after_next_render = INSTALL_ID_INVALID,
  };
  layer_init(&grid->layer, &DISP_FRAME);
  layer_set_update_proc(&grid->layer, prv_update_proc);
  grid->fallback_icon = kino_reel_create_with_resource(LAUNCHER_GRID_LAYER_GENERIC_APP_ICON);
  launcher_app_glance_service_init(&grid->glance_service, LAUNCHER_GRID_LAYER_GENERIC_APP_ICON);
  launcher_app_glance_service_set_handlers(
      &grid->glance_service,
      &(LauncherAppGlanceServiceHandlers){.glance_changed = prv_glance_changed}, grid);
}

void launcher_grid_layer_deinit(LauncherGridLayer *grid) {
  if (!grid) {
    return;
  }
  prv_unload_icons(grid);
  kino_reel_destroy(grid->fallback_icon);
  grid->fallback_icon = nullptr;
  launcher_app_glance_service_deinit(&grid->glance_service);
  layer_deinit(&grid->layer);
}

Layer *launcher_grid_layer_get_layer(LauncherGridLayer *grid) {
  return grid ? &grid->layer : nullptr;
}

void launcher_grid_layer_attach_to_window(LauncherGridLayer *grid, Window *window) {
  if (!grid || !window) {
    return;
  }
  grid->window = window;
  window_set_click_config_provider_with_context(window, prv_click_config, grid);
#ifdef CONFIG_TOUCH
  // The grid reads taps by position, so it takes the touch stream itself rather than letting the
  // system turn every tap into SELECT on whatever is highlighted
  window_set_touch_bridge_disabled(window, true);
  window_attach_recognizer(window, tap_recognizer_create(prv_tap_cb, grid));
  window_attach_recognizer(window, swipe_recognizer_create(prv_swipe_cb, grid,
                                                           SwipeDirection_Up | SwipeDirection_Down |
                                                               SwipeDirection_Right));
#endif
}

void launcher_grid_layer_reload_data(LauncherGridLayer *grid) {
  if (!grid) {
    return;
  }
  prv_unload_icons(grid);
  prv_set_selection(grid, grid->selected_index);
}

uint16_t launcher_grid_layer_get_selected_index(const LauncherGridLayer *grid) {
  return grid ? grid->selected_index : 0;
}

void launcher_grid_layer_set_selected_index(LauncherGridLayer *grid, uint16_t index) {
  if (grid) {
    prv_set_selection(grid, index);
  }
}

void launcher_grid_layer_get_selection_vertical_range(const LauncherGridLayer *grid,
                                                      GRangeVertical *vertical_range_out) {
  if (!grid || !vertical_range_out) {
    return;
  }
  const GRect cell = prv_cell_rect(grid, grid->selected_index % LAUNCHER_GRID_LAYER_CELLS_PER_PAGE);
  *vertical_range_out = (GRangeVertical){
    .origin_y = cell.origin.y,
    .size_h = cell.size.h,
  };
}
