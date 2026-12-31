#include "theme.h"
#include "gfx_theme.h"
#include "graphics.h"
#include "string.h"

/*
 * Legacy 8-bit theme API shim.
 *
 * The single live theme state is the Phase 5 gfx_theme table.  The old
 * theme_t views and 8-bit color accessors are derived from gfx_theme_at() so
 * there is never a second theme state.  New UI code uses gfx_theme_* directly.
 */

static const uint8 vga_rgb[16][3] = {
    {0, 0, 0},       {0, 0, 170},     {0, 170, 0},     {0, 170, 170},
    {170, 0, 0},     {170, 0, 170},   {170, 85, 0},    {170, 170, 170},
    {85, 85, 85},    {85, 85, 255},   {85, 255, 85},   {85, 255, 255},
    {255, 85, 85},   {255, 85, 255},  {255, 255, 85},  {255, 255, 255}
};

static uint8 nearest_vga(gfx_color_t color) {
    uint32 r = GFX_RED(color);
    uint32 g = GFX_GREEN(color);
    uint32 b = GFX_BLUE(color);
    uint8 best = 0;
    uint32 best_dist = 0xFFFFFFFFu;
    for (uint8 i = 0; i < 16; i++) {
        sint32 dr = (sint32)r - (sint32)vga_rgb[i][0];
        sint32 dg = (sint32)g - (sint32)vga_rgb[i][1];
        sint32 db = (sint32)b - (sint32)vga_rgb[i][2];
        uint32 dist = (uint32)(dr * dr + dg * dg + db * db);
        if (dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

static theme_t g_compat_views[GFX_THEME_BUILTIN_COUNT];
static uint8 g_views_ready = 0;

static void build_views(void) {
    for (uint32 i = 0; i < GFX_THEME_BUILTIN_COUNT; i++) {
        const gfx_theme_t* src = gfx_theme_at(i);
        theme_t* dst = &g_compat_views[i];
        memset(dst, 0, sizeof(*dst));
        if (!src) {
            continue;
        }
        dst->name = src->name;
        dst->colors[THEME_BG_PRIMARY] =
            nearest_vga(src->colors.background);
        dst->colors[THEME_BG_SECONDARY] =
            nearest_vga(src->colors.surface);
        dst->colors[THEME_BG_TERTIARY] =
            nearest_vga(src->colors.surface);
        dst->colors[THEME_BG_INPUT] =
            nearest_vga(src->colors.background);
        dst->colors[THEME_FG_PRIMARY] =
            nearest_vga(src->colors.text);
        dst->colors[THEME_FG_SECONDARY] =
            nearest_vga(src->colors.muted_text);
        dst->colors[THEME_FG_DISABLED] =
            nearest_vga(src->colors.disabled);
        dst->colors[THEME_ACCENT_PRIMARY] =
            nearest_vga(src->colors.accent);
        dst->colors[THEME_ACCENT_SECONDARY] =
            nearest_vga(src->colors.selection);
        dst->colors[THEME_ACCENT_HOVER] =
            nearest_vga(src->colors.hover);
        dst->colors[THEME_STATE_NORMAL] =
            nearest_vga(src->colors.surface);
        dst->colors[THEME_STATE_HOVERED] =
            nearest_vga(src->colors.hover);
        dst->colors[THEME_STATE_PRESSED] =
            nearest_vga(src->colors.pressed);
        dst->colors[THEME_STATE_FOCUSED] =
            nearest_vga(src->colors.accent);
        dst->colors[THEME_STATE_DISABLED] =
            nearest_vga(src->colors.disabled);
        dst->colors[THEME_STATE_ERROR] =
            nearest_vga(src->colors.error);
        dst->colors[THEME_STATE_SUCCESS] =
            nearest_vga(src->colors.success);
        dst->colors[THEME_STATE_WARNING] =
            nearest_vga(src->colors.warning);
        dst->colors[THEME_BORDER_NORMAL] =
            nearest_vga(src->colors.border);
        dst->colors[THEME_BORDER_FOCUSED] =
            nearest_vga(src->colors.accent);
        dst->colors[THEME_BORDER_DISABLED] =
            nearest_vga(src->colors.disabled);
        dst->colors[THEME_WINDOW_TITLEBAR] =
            nearest_vga(src->colors.titlebar_inactive);
        dst->colors[THEME_WINDOW_TITLEBAR_FOCUSED] =
            nearest_vga(src->colors.titlebar_active);
        dst->colors[THEME_WINDOW_BORDER] =
            nearest_vga(src->colors.border);
        dst->colors[THEME_WINDOW_CONTENT] =
            nearest_vga(src->colors.surface);

        const gfx_theme_metrics_t* m = &src->metrics;
        dst->button_height = (uint8)(m->button_height > 255u ?
                                     255u : m->button_height);
        dst->textbox_height = (uint8)(m->button_height > 255u ?
                                      255u : m->button_height);
        dst->checkbox_size = 14;
        dst->slider_height = (uint8)(m->button_height > 255u ?
                                     255u : m->button_height);
        dst->progress_height = 16;
        dst->padding_small = (uint8)(m->padding_small > 255u ?
                                     255u : m->padding_small);
        dst->padding_medium = (uint8)(m->padding > 255u ?
                                      255u : m->padding);
        dst->padding_large = (uint8)(m->padding_large > 255u ?
                                     255u : m->padding_large);
        dst->spacing_small = dst->padding_small;
        dst->spacing_medium = dst->padding_medium;
        dst->spacing_large = dst->padding_large;
        dst->border_thin = (uint8)(m->border > 255u ? 255u : m->border);
        dst->border_normal = dst->border_thin;
        dst->border_thick = (uint8)(m->border * 2u > 255u ?
                                    255u : m->border * 2u);
        dst->font_scale = (uint8)(m->font_scale > 255u ?
                                  255u : m->font_scale);
        dst->line_height = (uint8)(dst->font_scale * 8u > 255u ?
                                   255u : dst->font_scale * 8u);
    }
    g_views_ready = 1;
}

static void ensure_views(void) {
    if (!g_views_ready) {
        build_views();
    }
}

const theme_t* g_theme_default = &g_compat_views[GFX_THEME_DEFAULT_DARK];
const theme_t* g_theme_dark = &g_compat_views[GFX_THEME_DEFAULT_DARK];
const theme_t* g_theme_light = &g_compat_views[GFX_THEME_DEFAULT_LIGHT];
const theme_t* g_theme_hacker = &g_compat_views[GFX_THEME_HIGH_CONTRAST];

static const theme_t* current_view(void) {
    ensure_views();
    uint32 index = gfx_theme_index();
    if (index >= GFX_THEME_BUILTIN_COUNT) {
        index = GFX_THEME_DEFAULT_DARK;
    }
    return &g_compat_views[index];
}

static sint32 theme_pointer_index(const theme_t* theme) {
    if (!theme) {
        return -1;
    }
    ensure_views();
    for (uint32 i = 0; i < GFX_THEME_BUILTIN_COUNT; i++) {
        if (theme == &g_compat_views[i]) {
            return (sint32)i;
        }
    }
    if (theme->name) {
        for (uint32 i = 0; i < GFX_THEME_BUILTIN_COUNT; i++) {
            const gfx_theme_t* gt = gfx_theme_at(i);
            if (gt && gt->name && strcmp(gt->name, theme->name) == 0) {
                return (sint32)i;
            }
        }
    }
    return -1;
}

void theme_init(void) {
    gfx_theme_init();
    build_views();
}

const theme_t* theme_get(void) {
    return current_view();
}

void theme_set(const theme_t* theme) {
    if (!theme) {
        return;
    }
    sint32 index = theme_pointer_index(theme);
    if (index >= 0) {
        (void)gfx_theme_set((uint32)index);
    }
}

uint8 theme_color(theme_color_slot_t slot) {
    const theme_t* t = current_view();
    if (slot >= THEME_COLOR_COUNT) {
        return COLOR_WHITE;
    }
    return t->colors[slot];
}

uint8 theme_get_color(const theme_t* theme, theme_color_slot_t slot) {
    if (slot >= THEME_COLOR_COUNT) {
        return COLOR_WHITE;
    }
    const theme_t* t = current_view();
    sint32 index = theme_pointer_index(theme);
    if (index >= 0) {
        t = &g_compat_views[index];
    }
    return t->colors[slot];
}

uint8 theme_padding_small(void)  { return current_view()->padding_small; }
uint8 theme_padding_medium(void) { return current_view()->padding_medium; }
uint8 theme_padding_large(void)  { return current_view()->padding_large; }
uint8 theme_spacing_small(void)  { return current_view()->spacing_small; }
uint8 theme_spacing_medium(void) { return current_view()->spacing_medium; }
uint8 theme_spacing_large(void)  { return current_view()->spacing_large; }

uint8 theme_button_height(void)  { return current_view()->button_height; }
uint8 theme_textbox_height(void) { return current_view()->textbox_height; }
uint8 theme_checkbox_size(void)  { return current_view()->checkbox_size; }
uint8 theme_slider_height(void)  { return current_view()->slider_height; }
uint8 theme_progress_height(void){ return current_view()->progress_height; }

void theme_get_button_colors(uint8 state, uint8* bg, uint8* fg, uint8* border) {
    const theme_t* t = current_view();
    if (!bg || !fg || !border) {
        return;
    }
    switch (state) {
        case 1:
            *bg = t->colors[THEME_STATE_HOVERED];
            *fg = t->colors[THEME_FG_PRIMARY];
            *border = t->colors[THEME_ACCENT_PRIMARY];
            break;
        case 2:
            *bg = t->colors[THEME_STATE_PRESSED];
            *fg = t->colors[THEME_FG_PRIMARY];
            *border = t->colors[THEME_BORDER_NORMAL];
            break;
        case 3:
            *bg = t->colors[THEME_STATE_DISABLED];
            *fg = t->colors[THEME_FG_DISABLED];
            *border = t->colors[THEME_BORDER_DISABLED];
            break;
        case 4:
            *bg = t->colors[THEME_STATE_NORMAL];
            *fg = t->colors[THEME_FG_PRIMARY];
            *border = t->colors[THEME_BORDER_FOCUSED];
            break;
        default:
            *bg = t->colors[THEME_STATE_NORMAL];
            *fg = t->colors[THEME_FG_PRIMARY];
            *border = t->colors[THEME_BORDER_NORMAL];
            break;
    }
}

void theme_get_textbox_colors(uint8 state, uint8* bg, uint8* fg, uint8* border) {
    const theme_t* t = current_view();
    if (!bg || !fg || !border) {
        return;
    }
    *bg = t->colors[THEME_BG_INPUT];
    *fg = t->colors[THEME_FG_PRIMARY];
    if (state == 3) {
        *border = t->colors[THEME_BORDER_DISABLED];
    } else if (state == 4) {
        *border = t->colors[THEME_BORDER_FOCUSED];
    } else {
        *border = t->colors[THEME_BORDER_NORMAL];
    }
}

void theme_get_panel_colors(uint8* bg, uint8* fg, uint8* border) {
    const theme_t* t = current_view();
    if (!bg || !fg || !border) {
        return;
    }
    *bg = t->colors[THEME_BG_TERTIARY];
    *fg = t->colors[THEME_FG_PRIMARY];
    *border = t->colors[THEME_BORDER_NORMAL];
}

void theme_get_window_colors(uint8 focused, uint8* titlebar, uint8* border,
                             uint8* content) {
    const theme_t* t = current_view();
    if (!titlebar || !border || !content) {
        return;
    }
    *titlebar = focused ? t->colors[THEME_WINDOW_TITLEBAR_FOCUSED] :
                          t->colors[THEME_WINDOW_TITLEBAR];
    *border = t->colors[THEME_WINDOW_BORDER];
    *content = t->colors[THEME_WINDOW_CONTENT];
}
