#include "boot_animation.h"
#include "graphics.h"
#include "gfx.h"
#include "gfx_display.h"

static void animation_delay(uint32 milliseconds) {
    volatile uint32 count = milliseconds * 2500;
    for (volatile uint32 i = 0; i < count; i++) {
        asm volatile("nop");
    }
}

static void draw_boot_frame_legacy(const char* message, uint32 percent, uint8 accent) {
    graphics_clear_screen(COLOR_BLACK);
    draw_filled_rect(32, 36, 256, 118, COLOR_DARK_GRAY);
    draw_rect(32, 36, 256, 118, COLOR_WHITE);
    draw_filled_rect(32, 36, 256, 22, accent);
    draw_text_scaled(78, 52, "AUTISMOS", COLOR_WHITE, 2);
    draw_text(78, 82, "booting pixel desktop", COLOR_LIGHT_GRAY);
    draw_text(78, 106, message, COLOR_WHITE);
    draw_progress_bar(78, 124, 164, percent, accent);
    graphics_present();
}

static void draw_boot_frame_native(const char* message, uint32 percent, gfx_color_t accent) {
    gfx_surface_t* s = gfx_display_backbuffer();
    if (!s) {
        return;
    }
    uint32 w = s->width;
    uint32 h = s->height;
    gfx_surface_clear(s, GFX_RGB(10, 14, 22));

    /* Subtle native-resolution background grid. */
    gfx_color_t grid = GFX_RGB(18, 26, 38);
    for (uint32 y = 0; y < h; y += 32) {
        gfx_hline(s, 0, (sint32)y, w, grid);
    }
    for (uint32 x = 0; x < w; x += 32) {
        gfx_vline(s, (sint32)x, 0, h, grid);
    }

    uint32 panel_w = w > 640 ? (w * 5u) / 12u : w - 40u;
    if (panel_w > 640) panel_w = 640;
    if (panel_w < 280) panel_w = w > 280 ? 280 : w;
    uint32 panel_h = h > 700 ? 280u : 220u;
    sint32 px = (sint32)((w - panel_w) / 2u);
    sint32 py = (sint32)((h - panel_h) / 3u);
    uint32 scale = w >= 1100 ? 3u : 2u;
    uint32 pad = 28u;

    gfx_fill(s, gfx_rect_make(px + 8, py + 8, panel_w, panel_h), GFX_RGB(4, 6, 10));
    gfx_fill(s, gfx_rect_make(px, py, panel_w, panel_h), GFX_RGB(24, 30, 44));
    gfx_stroke_rect(s, gfx_rect_make(px, py, panel_w, panel_h), GFX_RGB(90, 110, 140));
    gfx_fill(s, gfx_rect_make(px, py, panel_w, 8), accent);

    sint32 tx = px + (sint32)pad;
    sint32 ty = py + 34;
    gfx_text(s, tx, ty, "AUTISMOS", GFX_RGB(255, 255, 255), scale);
    gfx_text(s, tx, ty + (sint32)(gfx_text_height(scale) + 8),
             "booting pixel desktop", GFX_RGB(170, 184, 204), 1);
    gfx_text(s, tx, ty + (sint32)(gfx_text_height(scale) + 34), message,
             GFX_RGB(235, 240, 250), 1);

    uint32 bar_x = (uint32)tx;
    uint32 bar_y = py + panel_h - 58u;
    uint32 bar_w = panel_w - pad * 2u;
    uint32 bar_h = 14u;
    gfx_fill(s, gfx_rect_make((sint32)bar_x, (sint32)bar_y, bar_w, bar_h), GFX_RGB(12, 16, 24));
    gfx_stroke_rect(s, gfx_rect_make((sint32)bar_x, (sint32)bar_y, bar_w, bar_h),
                    GFX_RGB(110, 130, 160));
    uint32 fill_w = ((bar_w - 4u) * (percent > 100u ? 100u : percent)) / 100u;
    if (fill_w > 0) {
        gfx_fill(s, gfx_rect_make((sint32)(bar_x + 2), (sint32)(bar_y + 2),
                                  fill_w, bar_h - 4u), accent);
    }
    gfx_text(s, tx, (sint32)(bar_y + bar_h + 12u), "AutismOS kernel / graphics phase",
             GFX_RGB(130, 146, 170), 1);

    gfx_display_present_all();
}

static void draw_boot_frame(const char* message, uint32 percent, uint8 accent_idx,
                            gfx_color_t accent) {
    if (gfx_display_available()) {
        draw_boot_frame_native(message, percent, accent);
    } else {
        draw_boot_frame_legacy(message, percent, accent_idx);
    }
}

void boot_animation_init(void) {
    if (gfx_display_available()) {
        gfx_surface_t* s = gfx_display_backbuffer();
        if (s) {
            gfx_surface_clear(s, GFX_RGB(10, 14, 22));
            gfx_display_present_all();
        }
        return;
    }
    graphics_clear_screen(COLOR_BLACK);
    graphics_present();
}

void boot_animation_frame_1(void) {
    draw_boot_frame("starting kernel", 18, COLOR_BLUE, GFX_RGB(60, 130, 255));
}

void boot_animation_frame_2(void) {
    draw_boot_frame("loading drivers", 38, COLOR_CYAN, GFX_RGB(50, 190, 220));
}

void boot_animation_frame_3(void) {
    draw_boot_frame("mapping memory", 58, COLOR_LIGHT_CYAN, GFX_RGB(90, 220, 230));
}

void boot_animation_frame_4(void) {
    draw_boot_frame("starting desktop", 82, COLOR_GREEN, GFX_RGB(70, 210, 130));
}

void boot_animation_frame_5(void) {
    draw_boot_frame("ready", 100, COLOR_LIGHT_GREEN, GFX_RGB(110, 235, 150));
}

void boot_animation_play(void) {
    boot_animation_init();
    boot_animation_frame_1();
    animation_delay(80);
    boot_animation_frame_2();
    animation_delay(80);
    boot_animation_frame_3();
    animation_delay(80);
    boot_animation_frame_4();
    animation_delay(80);
    boot_animation_frame_5();
    animation_delay(120);
}
