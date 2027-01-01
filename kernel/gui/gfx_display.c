#include "gfx_display.h"
#include "gfx_alloc.h"
#include "graphics.h"
#include "video.h"
#include "string.h"

static struct {
    uint8 active;
    volatile uint8* fb;
    uint32 pitch;
    uint32 width;
    uint32 height;
    uint32 bpp;
    uint32 red_pos;
    uint32 green_pos;
    uint32 blue_pos;
    uint64 fb_base;
    gfx_surface_t backbuffer;
} g_display;

static void debug_print_u32(uint32 v) {
    char rev[10];
    char out[11];
    uint32 n = 0;
    if (v == 0) {
        debug_print("0");
        return;
    }
    while (v > 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (uint32 i = 0; i < n; i++) {
        out[i] = rev[n - 1u - i];
    }
    out[n] = '\0';
    debug_print(out);
}

static void debug_print_u64(uint64 v) {
    char rev[24];
    char out[25];
    uint32 n = 0;
    if (v == 0) {
        debug_print("0");
        return;
    }
    while (v > 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (uint32 i = 0; i < n; i++) {
        out[i] = rev[n - 1u - i];
    }
    out[n] = '\0';
    debug_print(out);
}

static int rect_clip_screen(gfx_rect_t* r, uint32* x0, uint32* y0,
                            uint32* x1, uint32* y1) {
    if (!r || r->w == 0 || r->h == 0) {
        return 0;
    }
    sint64 ax0 = r->x;
    sint64 ay0 = r->y;
    sint64 ax1 = ax0 + (sint64)r->w;
    sint64 ay1 = ay0 + (sint64)r->h;
    if (ax0 < 0) ax0 = 0;
    if (ay0 < 0) ay0 = 0;
    if (ax1 > (sint64)g_display.width) ax1 = g_display.width;
    if (ay1 > (sint64)g_display.height) ay1 = g_display.height;
    if (ax1 <= ax0 || ay1 <= ay0) {
        return 0;
    }
    *x0 = (uint32)ax0;
    *y0 = (uint32)ay0;
    *x1 = (uint32)ax1;
    *y1 = (uint32)ay1;
    return 1;
}

int gfx_display_init(void) {
    if (g_display.active) {
        return 0;
    }
    if (!graphics_is_framebuffer()) {
        debug_print("[gfx] no linear framebuffer; GUI disabled\n");
        return -1;
    }
    uint32 bpp = graphics_fb_get_bpp();
    uint32 width = graphics_fb_get_width();
    uint32 height = graphics_fb_get_height();
    uint32 pitch = graphics_fb_get_pitch();
    uint64 base = graphics_fb_get_base();
    if (bpp != 32 || width == 0 || height == 0 || pitch < width * 4u ||
        base == 0 || graphics_fb_get_size() == 0) {
        debug_print("[gfx] unusable framebuffer format; GUI disabled\n");
        return -1;
    }
    gfx_alloc_init();
    gfx_surface_t bb;
    if (gfx_surface_alloc(&bb, width, height) != 0) {
        gfx_alloc_stats_t fail_st;
        gfx_alloc_get_stats(&fail_st);
        uint64 need = (uint64)width * (uint64)height * 4u;
        debug_print("[gfx] backbuffer allocation failed width=");
        debug_print_u32(width);
        debug_print(" height=");
        debug_print_u32(height);
        debug_print(" bytes=");
        debug_print_u64(need);
        debug_print(" budget=");
        debug_print_u64(fail_st.budget);
        debug_print("; GUI disabled\n");
        gfx_alloc_log("backbuffer-failed");
        return -1;
    }
    g_display.fb = (volatile uint8*)(uintptr)base;
    g_display.pitch = pitch;
    g_display.width = width;
    g_display.height = height;
    g_display.bpp = bpp;
    g_display.red_pos = graphics_fb_get_red_pos();
    g_display.green_pos = graphics_fb_get_green_pos();
    g_display.blue_pos = graphics_fb_get_blue_pos();
    g_display.fb_base = base;
    g_display.backbuffer = bb;
    g_display.active = 1;

    gfx_alloc_stats_t st;
    gfx_alloc_get_stats(&st);
    debug_print("[gfx] display ");
    debug_print_u32(width);
    debug_print("x");
    debug_print_u32(height);
    debug_print(" pitch=");
    debug_print_u32(pitch);
    debug_print(" bpp=32 framebuffer=yes budget=");
    debug_print_u64(st.budget);
    debug_print(" backbuffer=");
    debug_print_hex64((uint64)(uintptr)bb.pixels);
    debug_print(" bytes=");
    debug_print_hex64(st.current);
    debug_print("\n");
    return 0;
}

uint8 gfx_display_available(void) { return g_display.active; }
uint32 gfx_display_width(void) { return g_display.active ? g_display.width : 0; }
uint32 gfx_display_height(void) { return g_display.active ? g_display.height : 0; }
uint32 gfx_display_pitch(void) { return g_display.active ? g_display.pitch : 0; }
uint32 gfx_display_bpp(void) { return g_display.active ? g_display.bpp : 0; }
uint64 gfx_display_fb_base(void) { return g_display.fb_base; }
gfx_surface_t* gfx_display_backbuffer(void) {
    return g_display.active ? &g_display.backbuffer : NULL;
}

void gfx_display_present_rect(gfx_rect_t rect) {
    if (!g_display.active) {
        return;
    }
    uint32 x0, y0, x1, y1;
    if (!rect_clip_screen(&rect, &x0, &y0, &x1, &y1)) {
        return;
    }
    const gfx_color_t* src = g_display.backbuffer.pixels;
    uint32 stride = g_display.backbuffer.stride;
    int fast_standard = (g_display.red_pos == 16 && g_display.green_pos == 8 &&
                         g_display.blue_pos == 0);
    for (uint32 y = y0; y < y1; y++) {
        const gfx_color_t* srow = src + (uint64)y * stride;
        volatile uint8* drow = g_display.fb + (uint64)y * g_display.pitch;
        if (fast_standard) {
            /* XRGB8888: batch 4 masked pixels into two 64-bit VRAM stores
             * with 8-byte destination alignment and scalar head/tail edges. */
            const uint32 mask = 0x00FFFFFFu;
            uint32 x = x0;
            volatile uint8* dst = drow + (uint64)x0 * 4u;
            while (x < x1 && (((uintptr)dst) & 7u) != 0) {
                *(volatile uint32*)dst = srow[x] & mask;
                dst += 4;
                x++;
            }
            while (x1 - x >= 4u) {
                uint64 lo = (uint64)(srow[x] & mask) |
                            ((uint64)(srow[x + 1u] & mask) << 32);
                uint64 hi = (uint64)(srow[x + 2u] & mask) |
                            ((uint64)(srow[x + 3u] & mask) << 32);
                volatile uint64* q = (volatile uint64*)dst;
                q[0] = lo;
                q[1] = hi;
                dst += 16;
                x += 4u;
            }
            while (x < x1) {
                *(volatile uint32*)dst = srow[x] & mask;
                dst += 4;
                x++;
            }
        } else {
            for (uint32 x = x0; x < x1; x++) {
                gfx_color_t c = srow[x];
                uint32 p = ((uint32)GFX_RED(c) << g_display.red_pos) |
                           ((uint32)GFX_GREEN(c) << g_display.green_pos) |
                           ((uint32)GFX_BLUE(c) << g_display.blue_pos);
                *(volatile uint32*)(drow + (uint64)x * 4u) = p;
            }
        }
    }
}

void gfx_display_present_all(void) {
    if (!g_display.active) {
        return;
    }
    gfx_display_present_rect(gfx_rect_make(0, 0, g_display.width, g_display.height));
}

void gfx_display_get_stats(gfx_display_stats_t* out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->width = g_display.width;
    out->height = g_display.height;
    out->pitch = g_display.pitch;
    out->bpp = g_display.bpp;
    out->fb_base = g_display.fb_base;
    out->gui_enabled = g_display.active ? 1u : 0u;
}

int gfx_display_selftest(void) {
    if (!g_display.active) {
        debug_print("GFX: backend selftest SKIP (no 32bpp display)\n");
        return 0;
    }
    gfx_alloc_stats_t st;
    gfx_alloc_get_stats(&st);
    debug_print("GFX: backend display=");
    debug_print_u32(g_display.width);
    debug_print("x");
    debug_print_u32(g_display.height);
    debug_print(" pitch=");
    debug_print_u32(g_display.pitch);
    debug_print(" masks=R@");
    debug_print_u32(g_display.red_pos);
    debug_print(" G@");
    debug_print_u32(g_display.green_pos);
    debug_print(" B@");
    debug_print_u32(g_display.blue_pos);
    debug_print(" lfb=");
    debug_print_hex64(g_display.fb_base);
    debug_print(" backbuffer=");
    debug_print_hex64((uint64)(uintptr)g_display.backbuffer.pixels);
    debug_print(" alloc_bytes=");
    debug_print_hex64(st.current);
    debug_print("\n");
    gfx_surface_t* s = &g_display.backbuffer;
    gfx_surface_clear(s, GFX_RGB(12, 16, 24));
    gfx_stroke_rect(s, gfx_rect_make(0, 0, s->width, s->height), GFX_RGB(255, 255, 255));
    gfx_stroke_rect(s, gfx_rect_make(1, 1, s->width - 2, s->height - 2), GFX_RGB(255, 160, 40));
    /* Fine 1px checkerboard proves native-resolution output. */
    uint32 y0 = s->height / 2 - 16;
    uint32 x0 = 24;
    for (uint32 y = 0; y < 32; y++) {
        for (uint32 x = 0; x < 64; x++) {
            gfx_color_t c = ((x ^ y) & 1u) ? GFX_RGB(230, 230, 230) : GFX_RGB(20, 20, 20);
            gfx_fill(s, gfx_rect_make((sint32)(x0 + x), (sint32)(y0 + y), 1, 1), c);
        }
    }
    /* Native color bars at the top. */
    const gfx_color_t bars[6] = {
        GFX_RGB(255, 0, 0), GFX_RGB(0, 255, 0), GFX_RGB(0, 0, 255),
        GFX_RGB(255, 255, 0), GFX_RGB(255, 0, 255), GFX_RGB(0, 255, 255)
    };
    uint32 bw = s->width / 6u;
    for (uint32 i = 0; i < 6; i++) {
        gfx_rect_t r = gfx_rect_make((sint32)(i * bw), 16, bw, 32);
        gfx_fill(s, r, bars[i]);
    }
    gfx_text(s, 24, 72, "AutismOS native 32bpp framebuffer selftest", GFX_RGB(255, 255, 255), 2);
    gfx_display_present_all();
    debug_print("GFX: backend selftest PASS\n");
    return 0;
}
