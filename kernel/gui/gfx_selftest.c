#include "gfx.h"
#include "gfx_scene.h"
#include "video.h"

#define SELFTEST_W 32
#define SELFTEST_H 24
#define SCENE_TARGET_W 32
#define SCENE_TARGET_H 24
#define SCENE_CLIP_W 16
#define SCENE_CLIP_H 12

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

    if (gfx_scene_selftest() != 0) {
        return -1;
    }

    debug_print("GFX: selftest PASS\n");
    return 0;
}

static int scene_damage_has_rect(const gfx_scene_damage_t* dmg,
                                 gfx_rect_t want) {
    for (uint32 i = 0; i < dmg->count; i++) {
        gfx_rect_t r = dmg->rects[i];
        if (r.x == want.x && r.y == want.y && r.w == want.w && r.h == want.h) {
            return 1;
        }
    }
    return 0;
}

static int scene_check_pixel(const gfx_surface_t* s, sint32 x, sint32 y,
                             gfx_color_t want, const char* name) {
    gfx_color_t got = s->pixels[(uint32)y * s->stride + (uint32)x];
    if (got != want) {
        debug_print("GFX: scene selftest mismatch ");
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

int gfx_scene_selftest(void) {
    static gfx_color_t target_pixels[SCENE_TARGET_W * SCENE_TARGET_H];
    static gfx_color_t clip_pixels[SCENE_CLIP_W * SCENE_CLIP_H];
    static gfx_color_t src_a_pixels[16];
    static gfx_color_t src_b_pixels[16];
    gfx_surface_t target;
    gfx_surface_t clip_target;
    gfx_surface_t src_a;
    gfx_surface_t src_b;
    gfx_scene_t scene;
    gfx_scene_t clip_scene;
    gfx_scene_t offscreen_scene;
    gfx_clip_stack_t clips;
    gfx_scene_damage_t dmg;

    if (gfx_surface_init(&target, SCENE_TARGET_W, SCENE_TARGET_H,
                         SCENE_TARGET_W, target_pixels) != 0 ||
        gfx_surface_init(&clip_target, SCENE_CLIP_W, SCENE_CLIP_H,
                         SCENE_CLIP_W, clip_pixels) != 0 ||
        gfx_surface_init(&src_a, 4, 4, 4, src_a_pixels) != 0 ||
        gfx_surface_init(&src_b, 4, 4, 4, src_b_pixels) != 0) {
        debug_print("GFX: scene selftest FAIL init\n");
        return -1;
    }
    gfx_surface_clear(&target, GFX_RGB(10, 20, 30));
    gfx_surface_clear(&clip_target, GFX_COLOR_BLACK);
    gfx_surface_clear(&src_a, GFX_RGB(200, 0, 0));
    gfx_surface_clear(&src_b, GFX_RGB(0, 0, 200));

    /* Overlapping opaque + translucent surface nodes. */
    gfx_scene_init(&scene);
    uint32 id_a = gfx_scene_add_surface(&scene, &src_a, 2, 2, 255, 1);
    uint32 id_b = gfx_scene_add_surface(&scene, &src_b, 4, 4, 128, 1);
    if (id_a == 0 || id_b == 0 || id_a == id_b) {
        debug_print("GFX: scene selftest FAIL add\n");
        return -1;
    }
    gfx_scene_render(&scene, &target, gfx_rect_make(0, 0, SCENE_TARGET_W,
                                                   SCENE_TARGET_H));
    if (!scene_check_pixel(&target, 2, 2, GFX_RGB(200, 0, 0), "overlap-a") ||
        !scene_check_pixel(&target, 4, 4, GFX_RGB(100, 0, 100), "blend") ||
        !scene_check_pixel(&target, 6, 4, GFX_RGB(5, 10, 115), "blend-bg") ||
        !scene_check_pixel(&target, 20, 20, GFX_RGB(10, 20, 30), "bg")) {
        debug_print("GFX: scene selftest FAIL render\n");
        return -1;
    }

    /* Hit-testing follows front-to-back order and visibility/opacity. */
    if (gfx_scene_hit_test(&scene, 4, 4) != id_b ||
        gfx_scene_hit_test(&scene, 2, 2) != id_a ||
        gfx_scene_hit_test(&scene, 8, 8) != 0) {
        debug_print("GFX: scene selftest FAIL hit\n");
        return -1;
    }
    if (gfx_scene_set_visible(&scene, id_b, 0) != 0 ||
        gfx_scene_hit_test(&scene, 4, 4) != id_a ||
        gfx_scene_set_visible(&scene, id_b, 1) != 0) {
        debug_print("GFX: scene selftest FAIL visibility\n");
        return -1;
    }
    if (gfx_scene_raise(&scene, id_a) != 0 ||
        gfx_scene_hit_test(&scene, 4, 4) != id_a) {
        debug_print("GFX: scene selftest FAIL restack-hit\n");
        return -1;
    }
    gfx_surface_clear(&target, GFX_RGB(10, 20, 30));
    gfx_scene_render(&scene, &target, gfx_rect_make(0, 0, SCENE_TARGET_W,
                                                   SCENE_TARGET_H));
    if (!scene_check_pixel(&target, 4, 4, GFX_RGB(200, 0, 0), "restack-render") ||
        !scene_check_pixel(&target, 6, 4, GFX_RGB(5, 10, 115), "restack-bg")) {
        debug_print("GFX: scene selftest FAIL restack-render\n");
        return -1;
    }

    /* Move/restack/resize accumulate old and new invalidation bounds. */
    gfx_scene_clear_damage(&scene);
    if (gfx_scene_move(&scene, id_a, 10, 12) != 0) {
        debug_print("GFX: scene selftest FAIL move\n");
        return -1;
    }
    uint32 count = gfx_scene_prepare_damage(&scene, &dmg);
    if (count < 2 ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(2, 2, 4, 4)) ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(10, 12, 4, 4))) {
        debug_print("GFX: scene selftest FAIL move-damage\n");
        return -1;
    }
    gfx_scene_clear_damage(&scene);
    if (gfx_scene_lower(&scene, id_a) != 0) {
        debug_print("GFX: scene selftest FAIL lower\n");
        return -1;
    }
    count = gfx_scene_prepare_damage(&scene, &dmg);
    if (count < 2 ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(10, 12, 4, 4)) ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(4, 4, 4, 4))) {
        debug_print("GFX: scene selftest FAIL restack-damage\n");
        return -1;
    }
    gfx_scene_clear_damage(&scene);
    if (gfx_scene_resize(&scene, id_b, 6, 5) != 0) {
        debug_print("GFX: scene selftest FAIL resize\n");
        return -1;
    }
    count = gfx_scene_prepare_damage(&scene, &dmg);
    if (count < 2 ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(4, 4, 4, 4)) ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(4, 4, 6, 5))) {
        debug_print("GFX: scene selftest FAIL resize-damage\n");
        return -1;
    }
    gfx_scene_clear_damage(&scene);
    if (gfx_scene_remove(&scene, id_b) != 0 ||
        gfx_scene_find(&scene, id_b) != NULL) {
        debug_print("GFX: scene selftest FAIL remove\n");
        return -1;
    }
    count = gfx_scene_prepare_damage(&scene, &dmg);
    if (count != 1 ||
        !scene_damage_has_rect(&dmg, gfx_rect_make(4, 4, 6, 5))) {
        debug_print("GFX: scene selftest FAIL remove-damage\n");
        return -1;
    }

    /* Nested clip stack intersected with target bounds. */
    gfx_scene_init(&clip_scene);
    if (gfx_scene_add_color(&clip_scene, gfx_rect_make(0, 0, 16, 12),
                            GFX_COLOR_WHITE, 255, 1) == 0) {
        debug_print("GFX: scene selftest FAIL clip-add\n");
        return -1;
    }
    gfx_clip_stack_init(&clips, gfx_rect_make(0, 0, 16, 12));
    if (gfx_clip_stack_push(&clips, gfx_rect_make(4, 2, 8, 8)) != 0 ||
        gfx_clip_stack_push(&clips, gfx_rect_make(6, 4, 4, 4)) != 0) {
        debug_print("GFX: scene selftest FAIL clip-push\n");
        return -1;
    }
    gfx_rect_t current = gfx_clip_stack_current(&clips);
    if (current.x != 6 || current.y != 4 || current.w != 4 || current.h != 4) {
        debug_print("GFX: scene selftest FAIL clip-current\n");
        return -1;
    }
    gfx_scene_render(&clip_scene, &clip_target, current);
    if (!scene_check_pixel(&clip_target, 6, 4, GFX_COLOR_WHITE, "clip-in") ||
        !scene_check_pixel(&clip_target, 9, 7, GFX_COLOR_WHITE, "clip-in2") ||
        !scene_check_pixel(&clip_target, 5, 4, GFX_COLOR_BLACK, "clip-out") ||
        !scene_check_pixel(&clip_target, 10, 4, GFX_COLOR_BLACK, "clip-out2") ||
        !scene_check_pixel(&clip_target, 6, 8, GFX_COLOR_BLACK, "clip-out3") ||
        !scene_check_pixel(&clip_target, 9, 3, GFX_COLOR_BLACK, "clip-out4")) {
        debug_print("GFX: scene selftest FAIL clip-render\n");
        return -1;
    }
    if (gfx_clip_stack_pop(&clips) != 0 || gfx_clip_stack_pop(&clips) != 0 ||
        gfx_clip_stack_pop(&clips) != -1) {
        debug_print("GFX: scene selftest FAIL clip-pop\n");
        return -1;
    }
    current = gfx_clip_stack_current(&clips);
    if (current.x != 0 || current.y != 0 || current.w != 16 || current.h != 12) {
        debug_print("GFX: scene selftest FAIL clip-restore\n");
        return -1;
    }

    /* Partially offscreen nodes, solid colors, and zero opacity. */
    gfx_surface_clear(&clip_target, GFX_COLOR_BLACK);
    gfx_scene_init(&offscreen_scene);
    if (gfx_scene_add_color(&offscreen_scene, gfx_rect_make(-2, -2, 4, 4),
                            GFX_RGB(255, 255, 0), 255, 1) == 0 ||
        gfx_scene_add_color(&offscreen_scene, gfx_rect_make(14, 10, 4, 4),
                            GFX_RGB(0, 255, 255), 255, 1) == 0 ||
        gfx_scene_add_color(&offscreen_scene, gfx_rect_make(5, 5, 2, 2),
                            GFX_COLOR_WHITE, 0, 1) == 0) {
        debug_print("GFX: scene selftest FAIL offscreen-add\n");
        return -1;
    }
    gfx_scene_render(&offscreen_scene, &clip_target,
                     gfx_rect_make(0, 0, SCENE_CLIP_W, SCENE_CLIP_H));
    if (!scene_check_pixel(&clip_target, 0, 0, GFX_RGB(255, 255, 0), "off-tl") ||
        !scene_check_pixel(&clip_target, 1, 1, GFX_RGB(255, 255, 0), "off-tl2") ||
        !scene_check_pixel(&clip_target, 2, 2, GFX_COLOR_BLACK, "off-tl3") ||
        !scene_check_pixel(&clip_target, 14, 10, GFX_RGB(0, 255, 255), "off-br") ||
        !scene_check_pixel(&clip_target, 15, 11, GFX_RGB(0, 255, 255), "off-br2") ||
        !scene_check_pixel(&clip_target, 13, 11, GFX_COLOR_BLACK, "off-br3") ||
        !scene_check_pixel(&clip_target, 5, 5, GFX_COLOR_BLACK, "off-alpha0") ||
        gfx_scene_hit_test(&offscreen_scene, 5, 5) != 0) {
        debug_print("GFX: scene selftest FAIL offscreen\n");
        return -1;
    }

    debug_print("GFX: scene selftest PASS\n");
    return 0;
}
