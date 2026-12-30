#include "gfx.h"
#include "video.h"

#define SELFTEST_W 32
#define SELFTEST_H 24

static int check_eq(const char* name, gfx_color_t got, gfx_color_t want) {
    if (got != want) {
        debug_print("GFX: selftest mismatch ");
        debug_print(name);
        debug_print(" got=");
        debug_print_hex(got);
        debug_print(" want=");
        debug_print_hex(want);
        debug_print("\n");
        return 0;
    }
    return 1;
}

int gfx_selftest(void) {
    static gfx_color_t pixels[SELFTEST_W * SELFTEST_H];
    static gfx_color_t src_pixels[8 * 8];
    gfx_surface_t s;
    gfx_surface_t src;

    if (gfx_surface_init(&s, SELFTEST_W, SELFTEST_H, SELFTEST_W, pixels) != 0) {
        debug_print("GFX: selftest FAIL init\n");
        return -1;
    }

    gfx_surface_clear(&s, GFX_RGB(10, 20, 30));
    if (!check_eq("clear", pixels[0], GFX_RGB(10, 20, 30))) {
        debug_print("GFX: selftest FAIL\n");
        return -1;
    }

    /* Fill, clipping at negative and beyond-surface coordinates. */
    gfx_fill(&s, gfx_rect_make(-4, -3, 10, 8), GFX_RGB(200, 100, 50));
    if (!check_eq("fill-in", pixels[0], GFX_RGB(200, 100, 50)) ||
        !check_eq("fill-edge", pixels[4 * SELFTEST_W + 5], GFX_RGB(200, 100, 50)) ||
        !check_eq("fill-out", pixels[5 * SELFTEST_W + 5], GFX_RGB(10, 20, 30))) {
        debug_print("GFX: selftest FAIL clip\n");
        return -1;
    }
    gfx_fill(&s, gfx_rect_make(20, 20, 50, 50), GFX_RGB(1, 2, 3));
    if (!check_eq("fill-br", pixels[23 * SELFTEST_W + 31], GFX_RGB(1, 2, 3)) ||
        !check_eq("fill-oob", pixels[0], GFX_RGB(200, 100, 50))) {
        debug_print("GFX: selftest FAIL bounds\n");
        return -1;
    }

    /* Clip rectangle intersection. */
    gfx_surface_set_clip(&s, gfx_rect_make(8, 8, 4, 4));
    gfx_fill(&s, gfx_rect_make(0, 0, 32, 32), GFX_RGB(77, 88, 99));
    if (!check_eq("clip-in", pixels[8 * SELFTEST_W + 8], GFX_RGB(77, 88, 99)) ||
        !check_eq("clip-out", pixels[7 * SELFTEST_W + 7], GFX_RGB(10, 20, 30)) ||
        !check_eq("clip-out2", pixels[12 * SELFTEST_W + 12], GFX_RGB(10, 20, 30))) {
        debug_print("GFX: selftest FAIL cliprect\n");
        return -1;
    }
    gfx_surface_reset_clip(&s);

    /* Alpha blend: 50% white over black -> 128-ish. */
    gfx_fill(&s, gfx_rect_make(16, 0, 4, 4), GFX_RGB(0, 0, 0));
    gfx_blend_fill(&s, gfx_rect_make(16, 0, 4, 4), GFX_ARGB(128, 255, 255, 255));
    if (!check_eq("blend", pixels[16], GFX_RGB(128, 128, 128))) {
        debug_print("GFX: selftest FAIL blend\n");
        return -1;
    }

    /* Line endpoints. */
    gfx_line(&s, 2, 18, 14, 18, GFX_RGB(255, 0, 0));
    if (!check_eq("line-a", pixels[18 * SELFTEST_W + 2], GFX_RGB(255, 0, 0)) ||
        !check_eq("line-b", pixels[18 * SELFTEST_W + 14], GFX_RGB(255, 0, 0))) {
        debug_print("GFX: selftest FAIL line\n");
        return -1;
    }

    /* Text bounds: 'A' draws inside its 5x7 glyph, not past 8x8 cell. */
    gfx_fill(&s, gfx_rect_make(0, 20, 16, 4), GFX_RGB(0, 0, 0));
    gfx_text(&s, 0, 20, "A", GFX_RGB(255, 255, 255), 1);
    if (!check_eq("text-bg", pixels[20 * SELFTEST_W + 7], GFX_RGB(0, 0, 0)) ||
        gfx_text_width("AB", 1) != 16 || gfx_text_height(2) != 16) {
        debug_print("GFX: selftest FAIL text\n");
        return -1;
    }
    int text_lit = 0;
    for (uint32 y = 20; y < 27; y++) {
        for (uint32 x = 0; x < 5; x++) {
            if (pixels[y * SELFTEST_W + x] == GFX_RGB(255, 255, 255)) {
                text_lit++;
            }
        }
    }
    if (text_lit == 0) {
        debug_print("GFX: selftest FAIL text-empty\n");
        return -1;
    }

    /* Blit with transparent source pixels. */
    for (uint32 i = 0; i < 8 * 8; i++) {
        src_pixels[i] = GFX_ARGB(0, 0, 0, 0);
    }
    gfx_surface_init(&src, 8, 8, 8, src_pixels);
    src_pixels[9] = GFX_RGB(11, 22, 33);
    src_pixels[10] = GFX_ARGB(128, 255, 0, 0);
    gfx_fill(&s, gfx_rect_make(20, 10, 4, 4), GFX_RGB(0, 0, 0));
    gfx_blit(&s, 20, 10, &src, gfx_rect_make(0, 0, 8, 8), 255);
    if (!check_eq("blit-copy", pixels[11 * SELFTEST_W + 21], GFX_RGB(11, 22, 33)) ||
        !check_eq("blit-alpha", pixels[11 * SELFTEST_W + 22], GFX_RGB(128, 0, 0)) ||
        !check_eq("blit-transparent", pixels[10 * SELFTEST_W + 20], GFX_RGB(0, 0, 0))) {
        debug_print("GFX: selftest FAIL blit\n");
        return -1;
    }

    /* Framebuffer channel packing for non-default masks. */
    gfx_color_t packed = gfx_pack_fb(GFX_RGB(0x12, 0x34, 0x56), 8, 16, 24);
    if (!check_eq("pack", packed, 0x56341200u)) {
        debug_print("GFX: selftest FAIL pack\n");
        return -1;
    }

    debug_print("GFX: selftest PASS\n");
    return 0;
}
