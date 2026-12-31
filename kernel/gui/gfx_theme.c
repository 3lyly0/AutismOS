#include "gfx_theme.h"
#include "video.h"
#include "string.h"

static const gfx_theme_t g_themes[GFX_THEME_BUILTIN_COUNT] = {
    [GFX_THEME_DEFAULT_DARK] = {
        .name = "default-dark",
        .colors = {
            .background        = GFX_RGB(16, 20, 30),
            .surface           = GFX_RGB(28, 34, 48),
            .border            = GFX_RGB(75, 86, 110),
            .titlebar_active   = GFX_RGB(45, 75, 130),
            .titlebar_inactive = GFX_RGB(40, 46, 60),
            .text              = GFX_RGB(235, 240, 250),
            .muted_text        = GFX_RGB(150, 165, 190),
            .accent            = GFX_RGB(80, 170, 255),
            .selection         = GFX_RGB(40, 110, 190),
            .hover             = GFX_RGB(48, 66, 96),
            .pressed           = GFX_RGB(30, 48, 78),
            .disabled          = GFX_RGB(95, 104, 122),
            .cursor            = GFX_RGB(255, 255, 255),
            .success           = GFX_RGB(80, 210, 130),
            .warning           = GFX_RGB(240, 190, 70),
            .error             = GFX_RGB(225, 80, 80)
        },
        .metrics = {
            .padding            = 8,
            .padding_small      = 4,
            .padding_large      = 12,
            .border             = 1,
            .titlebar_height    = 24,
            .button_height      = 22,
            .list_row_height    = 22,
            .scrollbar_width    = 12,
            .min_window_width   = 160,
            .min_window_height  = 120,
            .font_scale         = 1,
            .display_margin     = 8,
            .shadow_size        = 4,
            .close_button_size  = 14,
            .resize_grip_size   = 12,
            .content_padding    = 8,
            .tab_height         = 22
        }
    },
    [GFX_THEME_DEFAULT_LIGHT] = {
        .name = "default-light",
        .colors = {
            .background        = GFX_RGB(232, 236, 244),
            .surface           = GFX_RGB(250, 251, 255),
            .border            = GFX_RGB(150, 160, 180),
            .titlebar_active   = GFX_RGB(70, 130, 210),
            .titlebar_inactive = GFX_RGB(190, 200, 218),
            .text              = GFX_RGB(20, 26, 38),
            .muted_text        = GFX_RGB(95, 108, 130),
            .accent            = GFX_RGB(30, 100, 210),
            .selection         = GFX_RGB(170, 205, 255),
            .hover             = GFX_RGB(218, 230, 250),
            .pressed           = GFX_RGB(180, 205, 240),
            .disabled          = GFX_RGB(150, 158, 172),
            .cursor            = GFX_RGB(10, 10, 10),
            .success           = GFX_RGB(30, 150, 80),
            .warning           = GFX_RGB(190, 130, 20),
            .error             = GFX_RGB(200, 50, 50)
        },
        .metrics = {
            .padding            = 8,
            .padding_small      = 4,
            .padding_large      = 12,
            .border             = 1,
            .titlebar_height    = 24,
            .button_height      = 22,
            .list_row_height    = 22,
            .scrollbar_width    = 12,
            .min_window_width   = 160,
            .min_window_height  = 120,
            .font_scale         = 1,
            .display_margin     = 8,
            .shadow_size        = 4,
            .close_button_size  = 14,
            .resize_grip_size   = 12,
            .content_padding    = 8,
            .tab_height         = 22
        }
    },
    [GFX_THEME_HIGH_CONTRAST] = {
        .name = "high-contrast",
        .colors = {
            .background        = GFX_RGB(0, 0, 0),
            .surface           = GFX_RGB(0, 0, 0),
            .border            = GFX_RGB(255, 255, 255),
            .titlebar_active   = GFX_RGB(255, 230, 0),
            .titlebar_inactive = GFX_RGB(50, 50, 50),
            .text              = GFX_RGB(255, 255, 255),
            .muted_text        = GFX_RGB(200, 200, 200),
            .accent            = GFX_RGB(255, 230, 0),
            .selection         = GFX_RGB(0, 160, 210),
            .hover             = GFX_RGB(0, 55, 95),
            .pressed           = GFX_RGB(0, 95, 90),
            .disabled          = GFX_RGB(130, 130, 130),
            .cursor            = GFX_RGB(255, 255, 255),
            .success           = GFX_RGB(0, 255, 110),
            .warning           = GFX_RGB(255, 230, 0),
            .error             = GFX_RGB(255, 70, 70)
        },
        .metrics = {
            .padding            = 8,
            .padding_small      = 4,
            .padding_large      = 12,
            .border             = 1,
            .titlebar_height    = 24,
            .button_height      = 22,
            .list_row_height    = 22,
            .scrollbar_width    = 12,
            .min_window_width   = 160,
            .min_window_height  = 120,
            .font_scale         = 1,
            .display_margin     = 8,
            .shadow_size        = 4,
            .close_button_size  = 14,
            .resize_grip_size   = 12,
            .content_padding    = 8,
            .tab_height         = 22
        }
    }
};

static uint32 g_theme_index = GFX_THEME_DEFAULT_DARK;

static void theme_log_current(void) {
    const gfx_theme_t* t = &g_themes[g_theme_index];
    debug_print("[gui] theme=");
    debug_print(t->name);
    debug_print("\n");
}

void gfx_theme_init(void) {
    g_theme_index = GFX_THEME_DEFAULT_DARK;
    theme_log_current();
}

uint32 gfx_theme_count(void) {
    return GFX_THEME_BUILTIN_COUNT;
}

uint32 gfx_theme_index(void) {
    return g_theme_index;
}

const gfx_theme_t* gfx_theme_get(void) {
    return &g_themes[g_theme_index];
}

const gfx_theme_t* gfx_theme_at(uint32 index) {
    if (index >= GFX_THEME_BUILTIN_COUNT) {
        return NULL;
    }
    return &g_themes[index];
}

int gfx_theme_set(uint32 index) {
    if (index >= GFX_THEME_BUILTIN_COUNT) {
        return -1;
    }
    g_theme_index = index;
    theme_log_current();
    return 0;
}

uint32 gfx_theme_cycle(void) {
    uint32 next = (g_theme_index + 1u) % GFX_THEME_BUILTIN_COUNT;
    g_theme_index = next;
    theme_log_current();
    return g_theme_index;
}

static uint32 layout_scale(uint32 base, uint32 num, uint32 den,
                           uint32 minimum) {
    uint32 value = (base * num + den - 1u) / den;
    if (value < minimum) {
        value = minimum;
    }
    return value;
}

void gfx_theme_layout(uint32 display_w, uint32 display_h, gfx_layout_t* out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_theme_metrics_t* m = &theme->metrics;
    uint32 min_dim = display_w < display_h ? display_w : display_h;
    uint32 num = 1;
    uint32 den = 1;
    uint32 bucket = 1;
    uint32 ui_scale = 1;

    if (min_dim < 480u) {
        bucket = 0;
        num = 3;
        den = 4;
    } else if (min_dim >= 1100u) {
        bucket = 2;
        num = 2;
        den = 1;
        ui_scale = 2;
    }

    out->display_w = display_w;
    out->display_h = display_h;
    out->scale_bucket = bucket;
    out->ui_scale = ui_scale;
    out->theme_index = g_theme_index;

    out->padding = layout_scale(m->padding, num, den, 1u);
    out->padding_small = layout_scale(m->padding_small, num, den, 1u);
    out->padding_large = layout_scale(m->padding_large, num, den, 1u);
    out->border = layout_scale(m->border, num, den, 1u);
    out->titlebar_height = layout_scale(m->titlebar_height, num, den, 12u);
    out->button_height = layout_scale(m->button_height, num, den, 12u);
    out->list_row_height = layout_scale(m->list_row_height, num, den, 12u);
    out->scrollbar_width = layout_scale(m->scrollbar_width, num, den, 6u);
    out->min_window_width = layout_scale(m->min_window_width, num, den, 48u);
    out->min_window_height = layout_scale(m->min_window_height, num, den, 48u);
    out->font_scale = layout_scale(m->font_scale, num, den, 1u);
    out->display_margin = layout_scale(m->display_margin, num, den, 1u);
    out->shadow_size = layout_scale(m->shadow_size, num, den, 1u);
    out->close_button_size = layout_scale(m->close_button_size, num, den, 8u);
    out->resize_grip_size = layout_scale(m->resize_grip_size, num, den, 6u);
    out->content_padding = layout_scale(m->content_padding, num, den, 1u);
    out->tab_height = layout_scale(m->tab_height, num, den, 12u);

    out->line_height = 8u * out->font_scale + out->padding_small;
    if (out->line_height < 8u) {
        out->line_height = 8u;
    }
    out->taskbar_height = out->button_height + out->padding;
    out->start_button_h = out->button_height;
    out->start_button_w = gfx_text_width("AutismOS", out->font_scale) +
                          out->padding * 2u;
    out->start_menu_w = layout_scale(228u, num, den, 120u);
    out->start_menu_h = out->titlebar_height + out->list_row_height * 3u +
                        out->padding;
    out->taskbar_button_w = layout_scale(128u, num, den, 64u);
    out->taskbar_button_spacing = layout_scale(6u, num, den, 2u);
    out->menu_item_height = out->list_row_height;
    out->controls_gap = out->padding_small;
}
