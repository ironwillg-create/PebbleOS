/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! @file grid_layer.h
//! A paged icon grid for the launcher: a fixed number of app icons per page, the highlighted
//! app's name in a strip along the bottom with its glance's second line under it, and page dots
//! below that. An app whose glance currently has a second line gets a dot on its icon's corner. UP
//! / DOWN step the highlight one app at a time and roll onto the next or previous page at the
//! edges; SELECT opens the highlighted app. On touch hardware a tap opens the app under the finger,
//! a vertical swipe turns the page and a right swipe goes back, like everywhere else in the system.

#include "app_glance_service.h"

#include <applib/graphics/gtypes.h>
#include <applib/ui/kino/kino_reel.h>
#include <applib/ui/layer.h>
#include <applib/ui/window.h>
#include <process_management/app_menu_data_source.h>

#define LAUNCHER_GRID_LAYER_COLUMNS        (3)
#define LAUNCHER_GRID_LAYER_ROWS           (3)
#define LAUNCHER_GRID_LAYER_CELLS_PER_PAGE (LAUNCHER_GRID_LAYER_COLUMNS * LAUNCHER_GRID_LAYER_ROWS)

typedef struct LauncherGridLayer {
  //! Must stay first: the update proc recovers the grid from its layer
  Layer layer;
  AppMenuDataSource *data_source;
  uint16_t selected_index;
  //! The page whose icons are loaded in \ref icons, or UINT16_MAX when none are
  uint16_t loaded_page;
  KinoReel *icons[LAUNCHER_GRID_LAYER_CELLS_PER_PAGE];
  //! Shown for an app with no usable icon; owned by the grid, shared by every such cell
  KinoReel *fallback_icon;
  AppInstallId app_to_launch_after_next_render;
  Window *window;
  //! Supplies each app's glance: the second line under the name and the corner dots
  LauncherAppGlanceService glance_service;
} LauncherGridLayer;

void launcher_grid_layer_init(LauncherGridLayer *grid, AppMenuDataSource *data_source);

void launcher_grid_layer_deinit(LauncherGridLayer *grid);

Layer *launcher_grid_layer_get_layer(LauncherGridLayer *grid);

//! Install the button handlers and, on touch hardware, the grid's own tap and swipe recognizers
void launcher_grid_layer_attach_to_window(LauncherGridLayer *grid, Window *window);

void launcher_grid_layer_reload_data(LauncherGridLayer *grid);

uint16_t launcher_grid_layer_get_selected_index(const LauncherGridLayer *grid);

void launcher_grid_layer_set_selected_index(LauncherGridLayer *grid, uint16_t index);

//! The screen rows covered by the highlighted cell, for the compositor's launch animation
void launcher_grid_layer_get_selection_vertical_range(const LauncherGridLayer *grid,
                                                      GRangeVertical *vertical_range_out);
