#include "gfx_compositor.h"
#include "gfx_display.h"
#include "gfx_pointer.h"
#include "video.h"
#include "string.h"

extern volatile uint64 g_timer_ticks;

typedef struct compositor_core {
    uint8 active;
    gfx_scene_t* scene;
    gfx_surface_t* target;
    gfx_damage_t pending;
    gfx_compositor_stats_t stats;
    uint32 frame_counter;
    const gfx_cursor_sprite_t* cursor;
    sint32 cursor_x;
    sint32 cursor_y;
    uint8 cursor_visible;
    uint8 cursor_reserved[3];
} compositor_core_t;

static compositor_core_t g_comp;

int gfx_compositor_init(gfx_scene_t* scene) {
    if (!scene || !gfx_display_available()) {
        g_comp.active = 0;
        return -1;
    }
    gfx_surface_t* target = gfx_display_backbuffer();
    if (!target || !target->pixels) {
        g_comp.active = 0;
        return -1;
    }
    memset(&g_comp, 0, sizeof(g_comp));
    g_comp.scene = scene;
    g_comp.target = target;
    gfx_damage_init(&g_comp.pending,
                    gfx_rect_make(0, 0, target->width, target->height));
    gfx_scene_clear_damage(scene);
    g_comp.active = 1;
    return 0;
}

uint8 gfx_compositor_available(void) {
    return g_comp.active;
}

gfx_scene_t* gfx_compositor_scene(void) {
    return g_comp.active ? g_comp.scene : NULL;
}

void gfx_compositor_invalidate(gfx_rect_t rect) {
    if (!g_comp.active) {
        return;
    }
    gfx_damage_add(&g_comp.pending, rect);
}

void gfx_compositor_invalidate_all(void) {
    if (!g_comp.active) {
        return;
    }
    gfx_damage_mark_full(&g_comp.pending);
}

static gfx_rect_t compositor_cursor_rect(const compositor_core_t* c) {
    if (!c || !c->cursor || !c->cursor->valid || !c->cursor_visible ||
        !c->cursor->surface.pixels || c->cursor->surface.width == 0 ||
        c->cursor->surface.height == 0) {
        return gfx_rect_make(0, 0, 0, 0);
    }
    return gfx_rect_make(c->cursor_x - c->cursor->hotspot_x,
                         c->cursor_y - c->cursor->hotspot_y,
                         c->cursor->surface.width,
                         c->cursor->surface.height);
}

static void compositor_core_add_damage(compositor_core_t* c, gfx_rect_t r) {
    if (!c || r.w == 0 || r.h == 0) {
        return;
    }
    gfx_damage_add(&c->pending, r);
}

static void compositor_core_set_cursor(compositor_core_t* c,
                                       const gfx_cursor_sprite_t* sprite,
                                       sint32 x, sint32 y, uint8 visible) {
    if (!c) {
        return;
    }
    visible = visible ? 1u : 0u;
    if (c->cursor == sprite && c->cursor_x == x &&
        c->cursor_y == y && c->cursor_visible == visible) {
        return;
    }
    gfx_rect_t old_rect = compositor_cursor_rect(c);
    if (old_rect.w != 0 && old_rect.h != 0) {
        compositor_core_add_damage(c, old_rect);
    }
    c->cursor = sprite;
    c->cursor_x = x;
    c->cursor_y = y;
    c->cursor_visible = visible;
    gfx_rect_t new_rect = compositor_cursor_rect(c);
    if (new_rect.w != 0 && new_rect.h != 0) {
        compositor_core_add_damage(c, new_rect);
    }
}

void gfx_compositor_set_cursor(const gfx_cursor_sprite_t* sprite,
                               sint32 x, sint32 y, uint8 visible) {
    if (!g_comp.active) {
        return;
    }
    compositor_core_set_cursor(&g_comp, sprite, x, y, visible);
}

void gfx_compositor_refresh_cursor(void) {
    if (!g_comp.active) {
        return;
    }
    gfx_rect_t r = compositor_cursor_rect(&g_comp);
    if (r.w != 0 && r.h != 0) {
        compositor_core_add_damage(&g_comp, r);
    }
}

gfx_rect_t gfx_compositor_cursor_rect(void) {
    return compositor_cursor_rect(&g_comp);
}

static void compositor_gather_surface(compositor_core_t* c,
                                      gfx_surface_t* s,
                                      const gfx_scene_node_t* node) {
    if (!c || !s || !s->damage) {
        return;
    }
    gfx_damage_t* dmg = s->damage;
    if (!gfx_damage_empty(dmg) && node && node->visible &&
        node->opacity != 0 && s->width != 0 && s->height != 0) {
        uint32 vw = node->w < s->width ? node->w : s->width;
        uint32 vh = node->h < s->height ? node->h : s->height;
        if (vw != 0 && vh != 0) {
            if (dmg->full) {
                gfx_damage_add(&c->pending,
                               gfx_rect_make(node->x, node->y, vw, vh));
            } else {
                for (uint32 i = 0; i < dmg->count; i++) {
                    gfx_rect_t r = dmg->rects[i];
                    if (r.x < 0) {
                        uint32 cut = (uint32)(-r.x);
                        if (cut >= r.w) {
                            continue;
                        }
                        r.x = 0;
                        r.w -= cut;
                    }
                    if (r.y < 0) {
                        uint32 cut = (uint32)(-r.y);
                        if (cut >= r.h) {
                            continue;
                        }
                        r.y = 0;
                        r.h -= cut;
                    }
                    if ((uint64)r.x >= vw || (uint64)r.y >= vh) {
                        continue;
                    }
                    if ((uint64)r.x + r.w > vw) {
                        r.w = vw - (uint32)r.x;
                    }
                    if ((uint64)r.y + r.h > vh) {
                        r.h = vh - (uint32)r.y;
                    }
                    if (r.w == 0 || r.h == 0) {
                        continue;
                    }
                    r.x += node->x;
                    r.y += node->y;
                    gfx_damage_add(&c->pending, r);
                }
            }
        }
    }
    gfx_damage_clear(dmg);
}

static void compositor_gather_damage(compositor_core_t* c) {
    if (!c || !c->scene) {
        return;
    }
    /* Scene edit damage (moves, restacks, resizes, visibility). */
    gfx_scene_damage_t sd;
    uint32 n = gfx_scene_prepare_damage(c->scene, &sd);
    for (uint32 i = 0; i < n; i++) {
        gfx_damage_add(&c->pending, sd.rects[i]);
    }
    /* Per-surface raster damage, translated into screen coordinates. */
    for (uint32 i = 0; i < c->scene->count; i++) {
        const gfx_scene_node_t* node = &c->scene->nodes[i];
        if (node->kind == GFX_NODE_SURFACE) {
            compositor_gather_surface(c, node->surface, node);
        }
    }
}

int gfx_compositor_has_damage(void) {
    if (!g_comp.active) {
        return 0;
    }
    compositor_gather_damage(&g_comp);
    return !gfx_damage_empty(&g_comp.pending);
}

static void compositor_composite_rect(compositor_core_t* c, gfx_rect_t r) {
    gfx_scene_render(c->scene, c->target, r);
    gfx_rect_t cr = compositor_cursor_rect(c);
    if (cr.w == 0 || cr.h == 0) {
        return;
    }
    /* Overlay cursor is clipped to this frame's dirty rect and drawn only on
     * top of the freshly recomposited scene pixels. */
    gfx_rect_t saved_clip = c->target->clip;
    gfx_surface_intersect_clip(c->target, r);
    if (c->target->clip.w != 0 && c->target->clip.h != 0) {
        const gfx_surface_t* sprite = &c->cursor->surface;
        gfx_blit(c->target, cr.x, cr.y, sprite,
                 gfx_rect_make(0, 0, sprite->width, sprite->height), 255);
    }
    c->target->clip = saved_clip;
}

static int compositor_core_render(compositor_core_t* c, uint8 present) {
    if (!c || !c->scene || !c->target) {
        return 0;
    }
    compositor_gather_damage(c);
    if (gfx_damage_empty(&c->pending)) {
        return 0;
    }

    gfx_damage_t frame = c->pending;
    gfx_damage_clear(&c->pending);

    gfx_rect_t rects[GFX_DAMAGE_MAX_RECTS];
    uint32 rect_count = 0;
    uint8 full = 0;
    if (frame.full) {
        full = 1;
        rects[0] = frame.bounds;
        rect_count = 1;
    } else {
        for (uint32 i = 0; i < frame.count; i++) {
            if (frame.rects[i].w == 0 || frame.rects[i].h == 0) {
                continue;
            }
            rects[rect_count++] = frame.rects[i];
        }
    }
    if (rect_count == 0) {
        return 0;
    }

    uint64 composite_start = g_timer_ticks;
    uint32 composited_pixels = 0;
    for (uint32 i = 0; i < rect_count; i++) {
        gfx_rect_t r = rects[i];
        compositor_composite_rect(c, r);
        composited_pixels += r.w * r.h;
    }
    uint64 composite_end = g_timer_ticks;

    uint32 presented_pixels = 0;
    if (present) {
        for (uint32 i = 0; i < rect_count; i++) {
            gfx_rect_t r = rects[i];
            gfx_display_present_rect(r);
            presented_pixels += r.w * r.h;
        }
    }
    uint64 present_end = g_timer_ticks;

    c->frame_counter++;
    c->stats.frame = c->frame_counter;
    c->stats.rects = rect_count;
    c->stats.composited_pixels = composited_pixels;
    c->stats.presented_pixels = presented_pixels;
    c->stats.composite_ticks = (uint32)(composite_end - composite_start);
    c->stats.present_ticks = (uint32)(present_end - composite_end);
    c->stats.full = full;
    c->stats.periodic_frames++;
    if (full) {
        c->stats.full_frames++;
    } else {
        c->stats.dirty_frames++;
    }
    return 1;
}

int gfx_compositor_render_frame(void) {
    if (!g_comp.active) {
        return 0;
    }
    return compositor_core_render(&g_comp, 1u);
}

void gfx_compositor_get_stats(gfx_compositor_stats_t* out) {
    if (!out) {
        return;
    }
    *out = g_comp.stats;
}

uint32 gfx_compositor_frame_count(void) {
    return g_comp.frame_counter;
}

/* ---------------------------------------------------------------
 * Offscreen damage selftest
 * --------------------------------------------------------------- */
#define DAMAGE_ST_W 32
#define DAMAGE_ST_H 24

static gfx_color_t g_damage_st_bg_pixels[DAMAGE_ST_W * DAMAGE_ST_H];
static gfx_color_t g_damage_st_sprite_pixels[6 * 6];
static gfx_color_t g_damage_st_full_pixels[DAMAGE_ST_W * DAMAGE_ST_H];
static gfx_color_t g_damage_st_inc_pixels[DAMAGE_ST_W * DAMAGE_ST_H];
static gfx_color_t g_damage_st_front_pixels[DAMAGE_ST_W * DAMAGE_ST_H];
static gfx_color_t g_damage_st_ref_pixels[DAMAGE_ST_W * DAMAGE_ST_H];

static int damage_selftest_fail(const char* name) {
    debug_print("GUI: damage selftest FAIL ");
    debug_print(name);
    debug_print("\n");
    return -1;
}

static void damage_selftest_gather_one(gfx_surface_t* s,
                                       gfx_scene_node_t* node,
                                       gfx_damage_t* out) {
    if (!s || !s->damage) {
        return;
    }
    gfx_damage_t* d = s->damage;
    if (node) {
        if (d->full) {
            uint32 vw = node->w < s->width ? node->w : s->width;
            uint32 vh = node->h < s->height ? node->h : s->height;
            gfx_damage_add(out, gfx_rect_make(node->x, node->y, vw, vh));
        } else {
            for (uint32 i = 0; i < d->count; i++) {
                gfx_rect_t r = d->rects[i];
                r.x += node->x;
                r.y += node->y;
                gfx_damage_add(out, r);
            }
        }
    }
    gfx_damage_clear(d);
}

static void damage_selftest_gather(gfx_surface_t* bg, uint32 bg_node,
                                   gfx_surface_t* sprite, uint32 sprite_node,
                                   gfx_scene_t* scene, gfx_damage_t* out) {
    gfx_scene_damage_t sd;
    uint32 n = gfx_scene_prepare_damage(scene, &sd);
    for (uint32 i = 0; i < n; i++) {
        gfx_damage_add(out, sd.rects[i]);
    }
    damage_selftest_gather_one(bg, gfx_scene_find(scene, bg_node), out);
    damage_selftest_gather_one(sprite, gfx_scene_find(scene, sprite_node), out);
}

static int rect_inside_any(const gfx_rect_t* rects, uint32 count,
                           sint32 x, sint32 y) {
    for (uint32 i = 0; i < count; i++) {
        gfx_rect_t r = rects[i];
        if (x >= r.x && y >= r.y &&
            (uint32)(x - r.x) < r.w && (uint32)(y - r.y) < r.h) {
            return 1;
        }
    }
    return 0;
}

int gfx_compositor_selftest(void) {
    /* Damage list clipping, adjacency merge, and overflow-to-full. */
    gfx_damage_t d;
    gfx_damage_init(&d, gfx_rect_make(0, 0, 100, 80));
    gfx_damage_add(&d, gfx_rect_make(-5, -5, 15, 15));
    gfx_damage_add(&d, gfx_rect_make(10, 0, 5, 10));
    if (d.full || d.count != 1 || d.rects[0].x != 0 || d.rects[0].y != 0 ||
        d.rects[0].w != 15 || d.rects[0].h != 10) {
        return damage_selftest_fail("merge");
    }
    gfx_damage_add(&d, gfx_rect_make(60, 50, 10, 10));
    gfx_damage_add(&d, gfx_rect_make(200, 200, 10, 10)); /* clipped away */
    if (d.full || d.count != 2) {
        return damage_selftest_fail("clip");
    }
    for (uint32 i = 0; i < 40; i++) {
        gfx_damage_add(&d, gfx_rect_make((sint32)(i * 2),
                                         (sint32)((i % 7) * 10), 1, 1));
    }
    if (!d.full) {
        return damage_selftest_fail("overflow");
    }

    /* Incremental dirty-rect rendering must equal a clean full render. */
    gfx_surface_t bg;
    gfx_surface_t sprite;
    gfx_surface_t full_target;
    gfx_surface_t inc_target;
    gfx_surface_t ref_target;
    gfx_surface_t front;
    gfx_damage_t bg_damage;
    gfx_damage_t sprite_damage;
    gfx_scene_t scene;

    if (gfx_surface_init(&bg, DAMAGE_ST_W, DAMAGE_ST_H, DAMAGE_ST_W,
                         g_damage_st_bg_pixels) != 0 ||
        gfx_surface_init(&sprite, 6, 6, 6, g_damage_st_sprite_pixels) != 0 ||
        gfx_surface_init(&full_target, DAMAGE_ST_W, DAMAGE_ST_H, DAMAGE_ST_W,
                         g_damage_st_full_pixels) != 0 ||
        gfx_surface_init(&inc_target, DAMAGE_ST_W, DAMAGE_ST_H, DAMAGE_ST_W,
                         g_damage_st_inc_pixels) != 0 ||
        gfx_surface_init(&ref_target, DAMAGE_ST_W, DAMAGE_ST_H, DAMAGE_ST_W,
                         g_damage_st_ref_pixels) != 0 ||
        gfx_surface_init(&front, DAMAGE_ST_W, DAMAGE_ST_H, DAMAGE_ST_W,
                         g_damage_st_front_pixels) != 0) {
        return damage_selftest_fail("init");
    }
    gfx_surface_attach_damage(&bg, &bg_damage);
    gfx_surface_attach_damage(&sprite, &sprite_damage);

    gfx_fill(&bg, gfx_rect_make(0, 0, DAMAGE_ST_W, DAMAGE_ST_H),
             GFX_RGB(20, 30, 40));
    gfx_fill(&sprite, gfx_rect_make(0, 0, 6, 6), GFX_RGB(200, 30, 30));
    gfx_scene_init(&scene);
    uint32 bg_node = gfx_scene_add_surface(&scene, &bg, 0, 0, 255, 1);
    uint32 sprite_node = gfx_scene_add_surface(&scene, &sprite, 2, 2, 255, 1);
    if (bg_node == 0 || sprite_node == 0) {
        return damage_selftest_fail("scene-add");
    }
    gfx_surface_clear(&full_target, GFX_COLOR_BLACK);
    gfx_scene_render(&scene, &full_target,
                     gfx_rect_make(0, 0, DAMAGE_ST_W, DAMAGE_ST_H));
    gfx_scene_clear_damage(&scene);
    gfx_damage_clear(&bg_damage);
    gfx_damage_clear(&sprite_damage);

    /* Establish the incremental target with the initial full scene. */
    gfx_surface_clear(&inc_target, GFX_COLOR_BLACK);
    gfx_scene_render(&scene, &inc_target,
                     gfx_rect_make(0, 0, DAMAGE_ST_W, DAMAGE_ST_H));

    /* Mutate the sprite surface and move it; gather incremental damage. */
    gfx_fill(&sprite, gfx_rect_make(0, 0, 6, 6), GFX_RGB(30, 200, 60));
    /* Also exercise direct-write dirty notification. */
    sprite.pixels[0] = GFX_RGB(250, 250, 20);
    gfx_surface_mark_dirty(&sprite, gfx_rect_make(0, 0, 1, 1));
    if (gfx_scene_move(&scene, sprite_node, 10, 8) != 0) {
        return damage_selftest_fail("move");
    }
    gfx_damage_t pending;
    gfx_damage_init(&pending, gfx_rect_make(0, 0, DAMAGE_ST_W, DAMAGE_ST_H));
    damage_selftest_gather(&bg, bg_node, &sprite, sprite_node, &scene,
                           &pending);
    if (pending.full || pending.count == 0 || pending.count > 8) {
        return damage_selftest_fail("gather");
    }
    for (uint32 i = 0; i < pending.count; i++) {
        gfx_scene_render(&scene, &inc_target, pending.rects[i]);
    }

    /* Clean full render is the pixel-for-pixel reference. */
    gfx_surface_clear(&ref_target, GFX_COLOR_BLACK);
    gfx_scene_render(&scene, &ref_target,
                     gfx_rect_make(0, 0, DAMAGE_ST_W, DAMAGE_ST_H));
    for (uint32 y = 0; y < DAMAGE_ST_H; y++) {
        for (uint32 x = 0; x < DAMAGE_ST_W; x++) {
            uint32 idx = y * DAMAGE_ST_W + x;
            if (g_damage_st_inc_pixels[idx] != g_damage_st_ref_pixels[idx]) {
                return damage_selftest_fail("incremental-match");
            }
        }
    }

    /* Damaged present copies only dirty rects and leaves rest untouched. */
    gfx_color_t sentinel = GFX_RGB(1, 2, 3);
    gfx_fill(&front, gfx_rect_make(0, 0, DAMAGE_ST_W, DAMAGE_ST_H), sentinel);
    for (uint32 i = 0; i < pending.count; i++) {
        gfx_rect_t r = pending.rects[i];
        for (uint32 yy = (uint32)r.y;
             yy < (uint32)r.y + r.h && yy < DAMAGE_ST_H; yy++) {
            for (uint32 xx = (uint32)r.x;
                 xx < (uint32)r.x + r.w && xx < DAMAGE_ST_W; xx++) {
                uint32 idx = yy * DAMAGE_ST_W + xx;
                g_damage_st_front_pixels[idx] = g_damage_st_inc_pixels[idx];
            }
        }
    }
    for (uint32 y = 0; y < DAMAGE_ST_H; y++) {
        for (uint32 x = 0; x < DAMAGE_ST_W; x++) {
            uint32 idx = y * DAMAGE_ST_W + x;
            if (rect_inside_any(pending.rects, pending.count,
                                (sint32)x, (sint32)y)) {
                if (g_damage_st_front_pixels[idx] != g_damage_st_inc_pixels[idx]) {
                    return damage_selftest_fail("present-copy");
                }
            } else if (g_damage_st_front_pixels[idx] != sentinel) {
                return damage_selftest_fail("present-untouched");
            }
        }
    }

    debug_print("GUI: damage selftest PASS\n");
    return 0;
}

/* ---------------------------------------------------------------
 * Offscreen cursor overlay selftest (64x48 scene/target)
 * --------------------------------------------------------------- */
#define CURSOR_ST_W 64u
#define CURSOR_ST_H 48u

static gfx_color_t g_cursor_st_bg_pixels[CURSOR_ST_W * CURSOR_ST_H];
static gfx_color_t g_cursor_st_frame_pixels[CURSOR_ST_W * CURSOR_ST_H];
static gfx_color_t g_cursor_st_clean_pixels[CURSOR_ST_W * CURSOR_ST_H];
static gfx_cursor_sprite_t g_cursor_st_sprite;

static int cursor_st_damage_covers(const gfx_damage_t* d, gfx_rect_t r) {
    for (sint32 y = r.y; y < r.y + (sint32)r.h; y++) {
        for (sint32 x = r.x; x < r.x + (sint32)r.w; x++) {
            int covered = 0;
            for (uint32 i = 0; i < d->count && !d->full; i++) {
                gfx_rect_t q = d->rects[i];
                if (x >= q.x && y >= q.y &&
                    (sint32)x < q.x + (sint32)q.w &&
                    (sint32)y < q.y + (sint32)q.h) {
                    covered = 1;
                    break;
                }
            }
            if (!covered) {
                return 0;
            }
        }
    }
    return 1;
}

static int cursor_st_fail(const char* name) {
    debug_print("GUI: cursor overlay selftest FAIL ");
    debug_print(name);
    debug_print("\n");
    return -1;
}

int gfx_compositor_cursor_selftest(void) {
    gfx_surface_t bg;
    gfx_surface_t frame;
    gfx_surface_t clean;
    gfx_scene_t scene;
    compositor_core_t core;

    if (gfx_surface_init(&bg, CURSOR_ST_W, CURSOR_ST_H, CURSOR_ST_W,
                         g_cursor_st_bg_pixels) != 0 ||
        gfx_surface_init(&frame, CURSOR_ST_W, CURSOR_ST_H, CURSOR_ST_W,
                         g_cursor_st_frame_pixels) != 0 ||
        gfx_surface_init(&clean, CURSOR_ST_W, CURSOR_ST_H, CURSOR_ST_W,
                         g_cursor_st_clean_pixels) != 0) {
        return cursor_st_fail("init");
    }
    for (uint32 y = 0; y < CURSOR_ST_H; y++) {
        for (uint32 x = 0; x < CURSOR_ST_W; x++) {
            uint32 idx = y * CURSOR_ST_W + x;
            g_cursor_st_bg_pixels[idx] = GFX_RGB((uint8)(20u + x),
                                                 (uint8)(40u + y * 2u),
                                                 (uint8)(60u + ((x ^ y) & 31u)));
        }
    }
    gfx_cursor_build(&g_cursor_st_sprite, GFX_RGB(255, 255, 255),
                     GFX_RGB(0, 0, 0), 1u);
    if (!g_cursor_st_sprite.valid) {
        return cursor_st_fail("sprite");
    }
    gfx_scene_init(&scene);
    uint32 bg_node = gfx_scene_add_surface(&scene, &bg, 0, 0, 255, 1);
    if (bg_node == 0 || scene.count != 1u) {
        return cursor_st_fail("scene");
    }
    gfx_surface_clear(&clean, GFX_COLOR_BLACK);
    gfx_scene_render(&scene, &clean,
                     gfx_rect_make(0, 0, CURSOR_ST_W, CURSOR_ST_H));
    gfx_scene_clear_damage(&scene);
    gfx_surface_clear(&frame, GFX_COLOR_BLACK);

    memset(&core, 0, sizeof(core));
    core.active = 1;
    core.scene = &scene;
    core.target = &frame;
    gfx_damage_init(&core.pending,
                    gfx_rect_make(0, 0, CURSOR_ST_W, CURSOR_ST_H));
    gfx_damage_add(&core.pending,
                   gfx_rect_make(0, 0, CURSOR_ST_W, CURSOR_ST_H));
    compositor_core_set_cursor(&core, &g_cursor_st_sprite, 6, 5, 1u);
    if (compositor_core_render(&core, 0u) != 1) {
        return cursor_st_fail("initial-frame");
    }
    gfx_rect_t rect_a = compositor_cursor_rect(&core);
    if (rect_a.x != 6 || rect_a.y != 5 ||
        frame.pixels[5 * CURSOR_ST_W + 6] != GFX_RGB(255, 255, 255)) {
        return cursor_st_fail("initial-cursor");
    }

    /* Move from A to B: both old and new cursor rectangles must be dirty and
     * no full-screen fallback may be used. */
    compositor_core_set_cursor(&core, &g_cursor_st_sprite, 40, 24, 1u);
    gfx_rect_t rect_b = compositor_cursor_rect(&core);
    if (core.pending.full ||
        !cursor_st_damage_covers(&core.pending, rect_a) ||
        !cursor_st_damage_covers(&core.pending, rect_b) ||
        core.pending.bounds.w != CURSOR_ST_W ||
        core.pending.bounds.h != CURSOR_ST_H) {
        return cursor_st_fail("damage-old-new");
    }
    uint64 area = 0;
    for (uint32 i = 0; i < core.pending.count; i++) {
        area += (uint64)core.pending.rects[i].w * core.pending.rects[i].h;
    }
    if (area >= (uint64)CURSOR_ST_W * CURSOR_ST_H) {
        return cursor_st_fail("damage-full-screen");
    }
    if (compositor_core_render(&core, 0u) != 1) {
        return cursor_st_fail("move-frame");
    }

    /* Old cursor rectangle A is restored exactly to the clean scene. */
    for (sint32 y = rect_a.y; y < rect_a.y + (sint32)rect_a.h; y++) {
        for (sint32 x = rect_a.x; x < rect_a.x + (sint32)rect_a.w; x++) {
            uint32 idx = (uint32)y * CURSOR_ST_W + (uint32)x;
            if (frame.pixels[idx] != clean.pixels[idx]) {
                return cursor_st_fail("restore-a");
            }
        }
    }

    /* B contains cursor pixels, transparent mask pixels show the scene, and
     * every other pixel equals the clean frame (no trails). */
    uint32 cursor_pixels = 0;
    for (uint32 y = 0; y < CURSOR_ST_H; y++) {
        for (uint32 x = 0; x < CURSOR_ST_W; x++) {
            uint32 idx = y * CURSOR_ST_W + x;
            int in_b = x >= (uint32)rect_b.x && y >= (uint32)rect_b.y &&
                       x < (uint32)(rect_b.x + (sint32)rect_b.w) &&
                       y < (uint32)(rect_b.y + (sint32)rect_b.h);
            gfx_color_t expected = clean.pixels[idx];
            if (in_b) {
                uint32 sx = (uint32)((sint32)x - rect_b.x);
                uint32 sy = (uint32)((sint32)y - rect_b.y);
                uint32 sidx = sy * g_cursor_st_sprite.surface.stride + sx;
                if (g_cursor_st_sprite.mask[sidx]) {
                    expected = g_cursor_st_sprite.pixels[sidx];
                    if (frame.pixels[idx] != expected) {
                        return cursor_st_fail("cursor-b");
                    }
                    cursor_pixels++;
                } else if (frame.pixels[idx] != clean.pixels[idx]) {
                    return cursor_st_fail("mask-transparent");
                }
            } else if (frame.pixels[idx] != clean.pixels[idx]) {
                return cursor_st_fail("trail");
            }
        }
    }
    if (cursor_pixels == 0 ||
        frame.pixels[24 * CURSOR_ST_W + 40] != GFX_RGB(255, 255, 255)) {
        return cursor_st_fail("cursor-b-missing");
    }
    if (scene.count != 1u) {
        return cursor_st_fail("scene-cursor-node");
    }

    /* Stationary cursor: setting identical state and rendering again must not
     * produce damage or a frame. */
    uint32 frames_before = core.frame_counter;
    compositor_core_set_cursor(&core, &g_cursor_st_sprite, 40, 24, 1u);
    if (!gfx_damage_empty(&core.pending)) {
        return cursor_st_fail("stationary-damage");
    }
    if (compositor_core_render(&core, 0u) != 0 ||
        core.frame_counter != frames_before) {
        return cursor_st_fail("stationary-frame");
    }
    return 0;
}
