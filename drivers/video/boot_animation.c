#include "boot_animation.h"
#include "graphics.h"
#include "gfx.h"
#include "gfx_display.h"
#include "gfx_scene.h"
#include "gfx_compositor.h"
#include "pmm.h"

extern volatile uint64 g_timer_ticks;

#define BOOT_STATUS_LINES 6u
#define BOOT_LINE_MAX     80u

static char g_boot_lines[BOOT_STATUS_LINES][BOOT_LINE_MAX];
static uint8 g_boot_status_built = 0;

static void boot_line_copy(char* dst, uint32 cap, const char* src) {
    if (!dst || cap == 0) {
        return;
    }
    uint32 i = 0;
    if (src) {
        while (i + 1u < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void boot_line_append(char* dst, uint32 cap, const char* src) {
    if (!dst || !src || cap == 0) {
        return;
    }
    uint32 have = 0;
    while (have + 1u < cap && dst[have]) {
        have++;
    }
    while (have + 1u < cap && *src) {
        dst[have++] = *src++;
    }
    dst[have] = '\0';
}

static void boot_line_append_u64(char* dst, uint32 cap, uint64 value) {
    char rev[24];
    char out[24];
    uint32 n = 0;
    if (value == 0) {
        boot_line_append(dst, cap, "0");
        return;
    }
    while (value > 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    uint32 oi = 0;
    while (n > 0 && oi + 1u < sizeof(out)) {
        out[oi++] = rev[--n];
    }
    out[oi] = '\0';
    boot_line_append(dst, cap, out);
}

static void boot_cpuid(uint32 leaf, uint32* a, uint32* b, uint32* c, uint32* d) {
    uint32 eax = leaf;
    uint32 ebx = 0;
    uint32 ecx = 0;
    uint32 edx = 0;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (a) *a = eax;
    if (b) *b = ebx;
    if (c) *c = ecx;
    if (d) *d = edx;
}

static void boot_cpu_name(char* out, uint32 cap) {
    static const char fallback[] = "x86-64";
    uint32 a = 0, b = 0, c = 0, d = 0;

    boot_cpuid(0u, &a, &b, &c, &d);
    char vendor[13];
    uint32 vw[3] = { b, d, c };
    for (uint32 i = 0; i < 12u; i++) {
        vendor[i] = (char)((vw[i / 4u] >> ((i % 4u) * 8u)) & 0xFFu);
    }
    vendor[12] = '\0';
    for (uint32 i = 0; i < 12u; i++) {
        if (vendor[i] < 0x20 || vendor[i] > 0x7E) {
            vendor[i] = ' ';
        }
    }
    vendor[12] = '\0';

    char brand[49];
    brand[0] = '\0';
    boot_cpuid(0x80000000u, &a, &b, &c, &d);
    if (a >= 0x80000004u) {
        uint32 words[12];
        for (uint32 leaf = 0; leaf < 3u; leaf++) {
            boot_cpuid(0x80000002u + leaf, &a, &b, &c, &d);
            words[leaf * 4u + 0u] = a;
            words[leaf * 4u + 1u] = b;
            words[leaf * 4u + 2u] = c;
            words[leaf * 4u + 3u] = d;
        }
        for (uint32 i = 0; i < 48u; i++) {
            char ch = (char)((words[i / 4u] >> ((i % 4u) * 8u)) & 0xFFu);
            if (ch < 0x20 || ch > 0x7E) {
                ch = ' ';
            }
            brand[i] = ch;
        }
        brand[48] = '\0';
    }

    const char* pick = brand;
    while (*pick == ' ') {
        pick++;
    }
    if (*pick == '\0') {
        pick = vendor;
        while (*pick == ' ') {
            pick++;
        }
        if (*pick == '\0') {
            pick = fallback;
        }
    }

    boot_line_copy(out, cap, pick);
    uint32 len = 0;
    while (out[len]) {
        len++;
    }
    while (len > 0 && out[len - 1u] == ' ') {
        out[--len] = '\0';
    }
    if (len > 37u) {
        out[37] = '\0';
    }
}

static void boot_build_status_lines(void) {
    if (g_boot_status_built) {
        return;
    }
    for (uint32 i = 0; i < BOOT_STATUS_LINES; i++) {
        g_boot_lines[i][0] = '\0';
    }

    /* CPU and execution mode.  Keep the total line width within 63 chars so
     * it fits the splash panel at 640 px width and above. */
    char cpu[48];
    boot_cpu_name(cpu, sizeof(cpu));
    boot_line_copy(g_boot_lines[0], BOOT_LINE_MAX, "CPU: ");
    boot_line_append(g_boot_lines[0], BOOT_LINE_MAX, cpu);
    boot_line_append(g_boot_lines[0], BOOT_LINE_MAX, " | Long Mode (Ring 0)");

    pmm_stats_t pst = { 0 };
    pmm_get_stats(&pst);
    uint64 total_mib = pst.total_memory / 1024u;
    uint64 free_mib = pst.free_memory / 1024u;
    boot_line_copy(g_boot_lines[1], BOOT_LINE_MAX, "Memory: ");
    boot_line_append_u64(g_boot_lines[1], BOOT_LINE_MAX, total_mib);
    boot_line_append(g_boot_lines[1], BOOT_LINE_MAX, " MiB total, ");
    boot_line_append_u64(g_boot_lines[1], BOOT_LINE_MAX, free_mib);
    boot_line_append(g_boot_lines[1], BOOT_LINE_MAX, " MiB free");

    if (gfx_display_available()) {
        boot_line_copy(g_boot_lines[2], BOOT_LINE_MAX, "Display: ");
        boot_line_append_u64(g_boot_lines[2], BOOT_LINE_MAX,
                             gfx_display_width());
        boot_line_append(g_boot_lines[2], BOOT_LINE_MAX, "x");
        boot_line_append_u64(g_boot_lines[2], BOOT_LINE_MAX,
                             gfx_display_height());
        boot_line_append(g_boot_lines[2], BOOT_LINE_MAX, " @ 32bpp");
    } else if (graphics_is_framebuffer()) {
        boot_line_copy(g_boot_lines[2], BOOT_LINE_MAX, "Display: ");
        boot_line_append_u64(g_boot_lines[2], BOOT_LINE_MAX,
                             graphics_fb_get_width());
        boot_line_append(g_boot_lines[2], BOOT_LINE_MAX, "x");
        boot_line_append_u64(g_boot_lines[2], BOOT_LINE_MAX,
                             graphics_fb_get_height());
        boot_line_append(g_boot_lines[2], BOOT_LINE_MAX, " (GUI disabled)");
    } else {
        boot_line_copy(g_boot_lines[2], BOOT_LINE_MAX,
                       "Display: VGA 320x200 (GUI unavailable)");
    }

    boot_line_copy(g_boot_lines[3], BOOT_LINE_MAX, "Storage/VFS ready");
    boot_line_copy(g_boot_lines[4], BOOT_LINE_MAX, "USB/Input ready");
    boot_line_copy(g_boot_lines[5], BOOT_LINE_MAX, "Starting Desktop");
    g_boot_status_built = 1;
}

static void animation_delay(uint32 milliseconds) {
    volatile uint32 count = milliseconds * 2500;
    for (volatile uint32 i = 0; i < count; i++) {
        asm volatile("nop");
    }
}

static void boot_legacy_text_clipped(sint32 x, sint32 y, const char* text,
                                     uint8 color, uint32 max_chars) {
    char buf[64];
    uint32 i = 0;
    if (!text) {
        return;
    }
    while (i < max_chars && i + 1u < sizeof(buf) && text[i]) {
        buf[i] = text[i];
        i++;
    }
    buf[i] = '\0';
    draw_text((uint32)x, (uint32)y, buf, color);
}

static void draw_boot_frame_legacy(uint32 visible_lines, uint32 percent,
                                   uint8 accent) {
    if (visible_lines > BOOT_STATUS_LINES) {
        visible_lines = BOOT_STATUS_LINES;
    }
    if (percent > 100u) {
        percent = 100u;
    }
    graphics_clear_screen(COLOR_BLACK);
    draw_filled_rect(8, 16, 304, 168, COLOR_DARK_GRAY);
    draw_rect(8, 16, 304, 168, COLOR_WHITE);
    draw_filled_rect(8, 16, 304, 6, accent);
    draw_text_scaled(20, 26, "AUTISMOS", COLOR_WHITE, 2);
    draw_text(20, 42, "system initialization", COLOR_LIGHT_GRAY);

    for (uint32 i = 0; i < visible_lines; i++) {
        uint8 color = (i + 1u == visible_lines) ? COLOR_WHITE
                                                : COLOR_LIGHT_GRAY;
        draw_filled_rect(20, 59 + i * 13, 4, 4, accent);
        boot_legacy_text_clipped(28, 56 + (sint32)(i * 13u),
                                 g_boot_lines[i], color, 44u);
    }
    draw_progress_bar(20, 140, 280, percent, accent);
    graphics_present();
}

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

static uint32 boot_accent_index(uint32 stage) {
    if (stage >= 5u) {
        return 4u;
    }
    return stage;
}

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
    sint32 sub_y;
    sint32 status_y;
    uint32 line_h;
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

    uint32 title_scale = w >= 1100 ? 3u : 2u;
    uint32 pad = 28u;
    uint32 title_h = gfx_text_height(title_scale);
    uint32 sub_gap = 8u;
    uint32 sub_h = gfx_text_height(1u);
    uint32 status_gap = 24u;
    uint32 line_h = 22u;
    uint32 bar_gap = 24u;
    uint32 bar_h = 14u;

    uint32 panel_w = w > 80u ? w - 80u : w;
    if (panel_w > 820u) {
        panel_w = 820u;
    }
    if (panel_w < 300u) {
        panel_w = w > 300u ? 300u : w;
    }
    uint32 panel_h = pad + title_h + sub_gap + sub_h + status_gap +
                     BOOT_STATUS_LINES * line_h + bar_gap + bar_h + pad;
    if (panel_h > h) {
        panel_h = h;
    }
    sint32 px = (sint32)((w - panel_w) / 2u);
    sint32 py = (sint32)((h - panel_h) / 3u);
    uint32 inner_w = panel_w > pad * 2u ? panel_w - pad * 2u : panel_w;
    sint32 tx = px + (sint32)pad;
    sint32 ty = py + (sint32)pad;
    sint32 sub_y = ty + (sint32)(title_h + sub_gap);
    sint32 status_y = sub_y + (sint32)(sub_h + status_gap);
    uint32 bar_x = (uint32)tx;
    uint32 bar_y = (uint32)py + panel_h - pad - bar_h;
    uint32 bar_w = inner_w;
    uint32 bar_h_final = bar_h;

    g_boot.panel_w = panel_w;
    g_boot.panel_h = panel_h;
    g_boot.px = px;
    g_boot.py = py;
    g_boot.pad = pad;
    g_boot.scale = title_scale;
    g_boot.tx = tx;
    g_boot.ty = ty;
    g_boot.sub_y = sub_y;
    g_boot.status_y = status_y;
    g_boot.line_h = line_h;
    g_boot.bar_x = bar_x;
    g_boot.bar_y = bar_y;
    g_boot.bar_w = bar_w;
    g_boot.bar_h = bar_h_final;

    gfx_fill(s, gfx_rect_make(px + 8, py + 8, panel_w, panel_h),
             GFX_RGB(4, 6, 10));
    gfx_fill(s, gfx_rect_make(px, py, panel_w, panel_h),
             GFX_RGB(24, 30, 44));
    gfx_stroke_rect(s, gfx_rect_make(px, py, panel_w, panel_h),
                    GFX_RGB(90, 110, 140));

    gfx_text(s, tx, ty, "AUTISMOS", GFX_RGB(255, 255, 255), title_scale);
    gfx_text(s, tx, sub_y, "x86-64 desktop environment",
             GFX_RGB(160, 176, 200), 1);

    gfx_fill(s, gfx_rect_make((sint32)bar_x, (sint32)bar_y, bar_w, bar_h),
             GFX_RGB(12, 16, 24));
    gfx_stroke_rect(s, gfx_rect_make((sint32)bar_x, (sint32)bar_y,
                                     bar_w, bar_h),
                    GFX_RGB(110, 130, 160));
}

static void boot_draw_status(uint32 visible_lines, gfx_color_t accent) {
    if (!g_boot.active) {
        return;
    }
    if (visible_lines > BOOT_STATUS_LINES) {
        visible_lines = BOOT_STATUS_LINES;
    }
    gfx_surface_t* s = &g_boot.surface;

    /* Accent strip at the top of the panel. */
    gfx_fill(s, gfx_rect_make(g_boot.px, g_boot.py, g_boot.panel_w, 8), accent);

    /* Clear the status band, then draw each revealed status line. */
    uint32 band_w = g_boot.panel_w - g_boot.pad * 2u;
    uint32 band_h = BOOT_STATUS_LINES * g_boot.line_h;
    gfx_fill(s, gfx_rect_make(g_boot.tx, g_boot.status_y, band_w, band_h),
             GFX_RGB(24, 30, 44));

    for (uint32 i = 0; i < visible_lines; i++) {
        sint32 ly = g_boot.status_y + (sint32)(i * g_boot.line_h);
        gfx_color_t text_color = (i + 1u == visible_lines)
                                     ? GFX_RGB(248, 250, 255)
                                     : GFX_RGB(188, 202, 224);
        gfx_fill(s, gfx_rect_make(g_boot.tx, ly + 8, 6, 6), accent);
        gfx_text(s, g_boot.tx + 14, ly, g_boot_lines[i], text_color, 1);
    }
}

static void boot_draw_progress(uint32 percent, gfx_color_t accent) {
    if (!g_boot.active) {
        return;
    }
    if (percent > 100u) {
        percent = 100u;
    }
    gfx_surface_t* s = &g_boot.surface;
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
    boot_build_status_lines();
    boot_animation_init();
    if (!g_boot.active) {
        /* Allocation unavailable: fall back to legacy direct frames. */
        for (uint32 i = 0; i < BOOT_STATUS_LINES; i++) {
            uint32 accent_idx = boot_accent_index(i);
            uint32 percent = 18u + (i * 82u) / (BOOT_STATUS_LINES - 1u);
            draw_boot_frame_legacy(i + 1u, percent,
                                   g_boot_legacy_accents[accent_idx]);
            animation_delay(i + 1u == BOOT_STATUS_LINES ? 140u : 80u);
        }
        return;
    }

    uint64 flags;
    asm volatile("pushfq; popq %0" : "=r"(flags) :: "memory");
    asm volatile("sti" ::: "memory");

    const uint64 start = g_timer_ticks;
    const uint32 duration = 1500u;
    uint32 last_stage = 0xFFFFFFFFu;
    uint32 last_percent = 0xFFFFFFFFu;

    for (;;) {
        uint64 elapsed = g_timer_ticks - start;
        if (elapsed > duration) {
            elapsed = duration;
        }
        uint32 stage = (uint32)((elapsed * BOOT_STATUS_LINES) / duration);
        if (stage >= BOOT_STATUS_LINES) {
            stage = BOOT_STATUS_LINES - 1u;
        }
        uint32 percent = (uint32)(5u + (elapsed * 95u) / duration);
        if (elapsed >= duration) {
            percent = 100u;
        }
        if (stage != last_stage || percent != last_percent) {
            gfx_color_t accent = g_boot_accents[boot_accent_index(stage)];
            if (stage != last_stage) {
                boot_draw_status(stage + 1u, accent);
            }
            boot_draw_progress(percent, accent);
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
    boot_build_status_lines();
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
    if (index > 4u) {
        index = 4u;
    }
    uint32 visible = index + 1u;
    if (index == 4u) {
        visible = BOOT_STATUS_LINES;
    }
    uint32 percent = index == 4u ? 100u : 18u + index * 20u;
    uint32 accent_idx = boot_accent_index(index);
    if (g_boot.active) {
        boot_draw_status(visible, g_boot_accents[accent_idx]);
        boot_draw_progress(percent, g_boot_accents[accent_idx]);
        return;
    }
    draw_boot_frame_legacy(visible, percent, g_boot_legacy_accents[accent_idx]);
}

void boot_animation_frame_1(void) { boot_frame(0); }
void boot_animation_frame_2(void) { boot_frame(1); }
void boot_animation_frame_3(void) { boot_frame(2); }
void boot_animation_frame_4(void) { boot_frame(3); }
void boot_animation_frame_5(void) { boot_frame(4); }

void boot_animation_play(void) {
    boot_animation_play_native();
}
