#ifndef GFX_THEME_H
#define GFX_THEME_H

#include "gfx.h"

/*
 * Phase 5 theme and layout metrics.
 *
 * A single live theme palette/metrics table drives every widget and desktop
 * shell surface.  All colors are 32bpp 0xAARRGGBB and all metrics are integer
 * pixels derived from the theme plus the native display scale bucket.
 */

typedef enum {
    GFX_THEME_DEFAULT_DARK = 0,
    GFX_THEME_DEFAULT_LIGHT = 1,
    GFX_THEME_HIGH_CONTRAST = 2,
    GFX_THEME_BUILTIN_COUNT = 3
} gfx_theme_id_t;

typedef struct gfx_theme_colors {
    gfx_color_t background;
    gfx_color_t surface;
    gfx_color_t border;
    gfx_color_t titlebar_active;
    gfx_color_t titlebar_inactive;
    gfx_color_t text;
    gfx_color_t muted_text;
    gfx_color_t accent;
    gfx_color_t selection;
    gfx_color_t hover;
    gfx_color_t pressed;
    gfx_color_t disabled;
    gfx_color_t cursor;
    gfx_color_t success;
    gfx_color_t warning;
    gfx_color_t error;
} gfx_theme_colors_t;

typedef struct gfx_theme_metrics {
    uint32 padding;
    uint32 padding_small;
    uint32 padding_large;
    uint32 border;
    uint32 titlebar_height;
    uint32 button_height;
    uint32 list_row_height;
    uint32 scrollbar_width;
    uint32 min_window_width;
    uint32 min_window_height;
    uint32 font_scale;
    uint32 display_margin;
    uint32 shadow_size;
    uint32 close_button_size;
    uint32 resize_grip_size;
    uint32 content_padding;
    uint32 tab_height;
} gfx_theme_metrics_t;

typedef struct gfx_theme {
    const char* name;
    gfx_theme_colors_t colors;
    gfx_theme_metrics_t metrics;
} gfx_theme_t;

typedef struct gfx_layout {
    uint32 display_w;
    uint32 display_h;
    uint32 scale_bucket;        /* 0 = compact, 1 = normal, 2 = large */
    uint32 ui_scale;            /* integer UI scale multiplier */
    uint32 theme_index;

    uint32 padding;
    uint32 padding_small;
    uint32 padding_large;
    uint32 border;
    uint32 titlebar_height;
    uint32 button_height;
    uint32 list_row_height;
    uint32 scrollbar_width;
    uint32 min_window_width;
    uint32 min_window_height;
    uint32 font_scale;
    uint32 line_height;
    uint32 display_margin;
    uint32 shadow_size;
    uint32 close_button_size;
    uint32 resize_grip_size;
    uint32 content_padding;
    uint32 tab_height;

    /* Desktop shell metrics derived from the same theme/layout scale. */
    uint32 taskbar_height;
    uint32 start_button_w;
    uint32 start_button_h;
    uint32 start_menu_w;
    uint32 start_menu_h;
    uint32 taskbar_button_w;
    uint32 taskbar_button_spacing;
    uint32 menu_item_height;
    uint32 controls_gap;
} gfx_layout_t;

/* Initialize the theme subsystem to the default-dark theme. */
void gfx_theme_init(void);

uint32 gfx_theme_count(void);
uint32 gfx_theme_index(void);
const gfx_theme_t* gfx_theme_get(void);
const gfx_theme_t* gfx_theme_at(uint32 index);

/* Select a built-in theme.  Returns 0 on success, -1 for a bad index. */
int gfx_theme_set(uint32 index);
/* Select the next built-in theme, wrapping at the end; returns new index. */
uint32 gfx_theme_cycle(void);

/* Compute all integer layout metrics for a native display size. */
void gfx_theme_layout(uint32 display_w, uint32 display_h, gfx_layout_t* out);

#endif /* GFX_THEME_H */
