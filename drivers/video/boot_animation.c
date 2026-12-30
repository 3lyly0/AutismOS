#include "boot_animation.h"
#include "graphics.h"
#include "gfx.h"
#include "gfx_display.h"
#include "gfx_scene.h"
#include "gfx_compositor.h"

extern volatile uint64 g_timer_ticks;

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

static const char* const g_boot_messages[5] = {
    "starting kernel",
    "loading drivers",
    "mapping memory",
    "starting desktop",
    "ready"
};

static const uint8 g_boot_legacy_accents[5] = {
    COLOR_BLUE, COLOR_CYAN, COLOR_LIGHT_CYAN, COLOR_GREEN, COLOR_LIGHT_GREEN
};

static const gfx_color_t g_boot_accents[5] = {
    GFX_RGB(60, 130, 255),
    GFX_RGB(50, 190, 220),
    GFX_RGB(90, 220, 230),
    GFX_RGB(70, 210, 130),
    GFX_RGB(110, 235, 150)
};

/* Native retained splash state. */
static struct {
    uint8 active;
    uint8 static_ready;
    gfx_surface_t surface;
    gfx_damage_t damage;
    uint32 node_id;
    uint32 w;
    uint32 h;
    sint32 px;
    sint32 py;
    uint32 panel_w;
    uint32 panel_h;
    uint32 pad;
    uint32 scale;
    sint32 tx;
    sint32 ty;
    sint32 msg_y;
    uint32 bar_x;
    uint32 bar_y;
    uint32 bar_w;
    uint32 bar_h;
} g_boot;

static void boot_draw_static(void) {
    gfx_surface_t* s = &g_boot.surface;
    uint32 w = g_boot.w;
    uint32 h = g_boot.h;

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
    sint32 tx = px + (sint32)pad;
    sint32 ty = py + 34;
    sint32 msg_y = ty + (sint32)(gfx_text_height(scale) + 34);
    uint32 bar_x = (uint32)tx;
    uint32 bar_y = (uint32)py + panel_h - 58u;
    uint32 bar_w = panel_w - pad * 2u;
    uint32 bar_h = 14u;

    g_boot.panel_w = panel_w;
    g_boot.panel_h = panel_h;
    g_boot.px = px;
    g_boot.py = py;
    g_boot.pad = pad;
    g_boot.scale = scale;
    g_boot.tx = tx;
    g_boot.ty = ty;
    g_boot.msg_y = msg_y;
    g_boot.bar_x = bar_x;
    g_boot.bar_y = bar_y;
    g_boot.bar_w = bar_w;
    g_boot.bar_h = bar_h;

    gfx_fill(s, gfx_rect_make(px + 8, py + 8, panel_w, panel_h),
             GFX_RGB(4, 6, 10));
    gfx_fill(s, gfx_rect_make(px, py, panel_w, panel_h),
             GFX_RGB(24, 30, 44));
    gfx_stroke_rect(s, gfx_rect_make(px, py, panel_w, panel_h),
                    GFX_RGB(90, 110, 140));

    gfx_text(s, tx, ty, "AUTISMOS", GFX_RGB(255, 255, 255), scale);
    gfx_text(s, tx, ty + (sint32)(gfx_text_height(scale) + 8),
             "booting pixel desktop", GFX_RGB(170, 184, 204), 1);

    gfx_fill(s, gfx_rect_make((sint32)bar_x, (sint32)bar_y, bar_w, bar_h),
             GFX_RGB(12, 16, 24));
    gfx_stroke_rect(s, gfx_rect_make((sint32)bar_x, (sint32)bar_y,
                                     bar_w, bar_h),
                    GFX_RGB(110, 130, 160));
    gfx_text(s, tx, (sint32)(bar_y + bar_h + 12u),
             "AutismOS kernel / graphics phase", GFX_RGB(130, 146, 170), 1);
}

static void boot_draw_dynamic(const char* message, uint32 percent,
                              gfx_color_t accent) {
    if (!g_boot.active) {
        return;
    }
    gfx_surface_t* s = &g_boot.surface;
    if (!g_boot.static_ready) {
        boot_draw_static();
        g_boot.static_ready = 1;
    }
    if (percent > 100u) {
        percent = 100u;
    }

    /* Accent strip at the top of the panel. */
    gfx_fill(s, gfx_rect_make(g_boot.px, g_boot.py, g_boot.panel_w, 8), accent);

    /* Message line: clear only its band, then draw the new message. */
    uint32 line_w = g_boot.panel_w - g_boot.pad * 2u;
    uint32 line_h = gfx_text_height(1) + 8u;
    gfx_fill(s, gfx_rect_make(g_boot.tx, g_boot.msg_y, line_w, line_h),
             GFX_RGB(24, 30, 44));
    gfx_text(s, g_boot.tx, g_boot.msg_y, message, GFX_RGB(235, 240, 250), 1);

    /* Progress fill only. */
    uint32 inner_w = g_boot.bar_w - 4u;
    uint32 inner_h = g_boot.bar_h - 4u;
    gfx_fill(s, gfx_rect_make((sint32)(g_boot.bar_x + 2u),
                              (sint32)(g_boot.bar_y + 2u),
                              inner_w, inner_h), GFX_RGB(12, 16, 24));
    uint32 fill_w = (inner_w * percent) / 100u;
    if (fill_w > 0) {
        gfx_fill(s, gfx_rect_make((sint32)(g_boot.bar_x + 2u),
                                  (sint32)(g_boot.bar_y + 2u),
                                  fill_w, inner_h), accent);
    }
}

static int boot_native_init(void) {
    if (!gfx_compositor_available() || !gfx_display_available()) {
        return -1;
    }
    gfx_scene_t* scene = gfx_compositor_scene();
    if (!scene) {
        return -1;
    }
    gfx_surface_t* display = gfx_display_backbuffer();
    if (!display) {
        return -1;
    }
    uint32 w = display->width;
    uint32 h = display->height;
    if (gfx_surface_alloc(&g_boot.surface, w, h) != 0) {
        return -1;
    }
    gfx_surface_attach_damage(&g_boot.surface, &g_boot.damage);
    g_boot.w = w;
    g_boot.h = h;
    g_boot.static_ready = 0;
    g_boot.active = 1;
    boot_draw_static();
    g_boot.static_ready = 1;
    /* The node insertion records full-screen scene damage for the first frame. */
    gfx_damage_clear(&g_boot.damage);
    g_boot.node_id = gfx_scene_add_surface(scene, &g_boot.surface, 0, 0, 255, 1);
    if (g_boot.node_id == 0) {
        gfx_surface_free(&g_boot.surface);
        g_boot.active = 0;
        return -1;
    }
    return 0;
}

static void boot_native_cleanup(void) {
    if (!g_boot.active) {
        return;
    }
    gfx_scene_t* scene = gfx_compositor_scene();
    if (scene && g_boot.node_id) {
        (void)gfx_scene_remove(scene, g_boot.node_id);
    }
    gfx_surface_free(&g_boot.surface);
    g_boot.active = 0;
    g_boot.static_ready = 0;
    g_boot.node_id = 0;
}

static void boot_animation_play_native(void) {
    boot_animation_init();
    if (!g_boot.active) {
        /* Allocation unavailable: fall back to legacy direct frames. */
        for (uint32 i = 0; i < 5; i++) {
            draw_boot_frame_legacy(g_boot_messages[i],
                                   18u + i * 20u,
                                   g_boot_legacy_accents[i]);
            animation_delay(i == 4 ? 120u : 80u);
        }
        return;
    }

    uint64 flags;
    asm volatile("pushfq; popq %0" : "=r"(flags) :: "memory");
    asm volatile("sti" ::: "memory");

    const uint64 start = g_timer_ticks;
    const uint32 duration = 1200u;
    uint32 last_stage = 0xFFFFFFFFu;
    uint32 last_percent = 0xFFFFFFFFu;

    for (;;) {
        uint64 elapsed = g_timer_ticks - start;
        if (elapsed > duration) {
            elapsed = duration;
        }
        uint32 stage = (uint32)((elapsed * 5u) / duration);
        if (stage > 4u) {
            stage = 4u;
        }
        uint32 percent = (uint32)(5u + (elapsed * 95u) / duration);
        if (elapsed >= duration) {
            percent = 100u;
        }
        if (stage != last_stage || percent != last_percent) {
            boot_draw_dynamic(g_boot_messages[stage], percent,
                              g_boot_accents[stage]);
            last_stage = stage;
            last_percent = percent;
        }
        gui_pump();
        if (elapsed >= duration) {
            if (!gfx_compositor_has_damage()) {
                break;
            }
            if (g_timer_ticks - start > duration + 150u) {
                break;
            }
        }
        asm volatile("hlt");
    }

    gfx_frame_flush_stats();
    boot_native_cleanup();

    if (flags & 0x200u) {
        asm volatile("sti" ::: "memory");
    } else {
        asm volatile("cli" ::: "memory");
    }
}

void boot_animation_init(void) {
    if (g_boot.active) {
        return;
    }
    if (gfx_compositor_available() && gfx_display_available()) {
        if (boot_native_init() == 0) {
            return;
        }
    }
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

static void boot_frame(uint32 index) {
    if (g_boot.active) {
        boot_draw_dynamic(g_boot_messages[index],
                          index == 4 ? 100u : 18u + index * 20u,
                          g_boot_accents[index]);
        return;
    }
    draw_boot_frame_legacy(g_boot_messages[index],
                           index == 4 ? 100u : 18u + index * 20u,
                           g_boot_legacy_accents[index]);
}

void boot_animation_frame_1(void) { boot_frame(0); }
void boot_animation_frame_2(void) { boot_frame(1); }
void boot_animation_frame_3(void) { boot_frame(2); }
void boot_animation_frame_4(void) { boot_frame(3); }
void boot_animation_frame_5(void) { boot_frame(4); }

void boot_animation_play(void) {
    boot_animation_play_native();
}
