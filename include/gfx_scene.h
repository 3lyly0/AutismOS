#ifndef GFX_SCENE_H
#define GFX_SCENE_H

#include "gfx.h"

/*
 * Retained scene graph: a bounded, z-ordered list of nodes that reference
 * caller-owned retained surfaces (or solid colors).  Rendering is offscreen
 * and clipped; the scene never writes VRAM and never frees node surfaces.
 */

#define GFX_SCENE_MAX_NODES 64
#define GFX_SCENE_MAX_DAMAGE 32
#define GFX_CLIP_STACK_MAX 8

typedef enum {
    GFX_NODE_SOLID_COLOR = 0,
    GFX_NODE_SURFACE = 1
} gfx_node_kind_t;

typedef struct gfx_scene_node {
    uint32 id;              /* stable non-zero identifier */
    uint8 kind;             /* gfx_node_kind_t */
    uint8 visible;
    uint8 opacity;          /* 0..255 */
    uint8 reserved;
    gfx_surface_t* surface; /* GFX_NODE_SURFACE: borrowed, not owned */
    gfx_color_t color;      /* GFX_NODE_SOLID_COLOR */
    sint32 x;
    sint32 y;
    uint32 w;               /* destination bounds width */
    uint32 h;               /* destination bounds height */
} gfx_scene_node_t;

typedef struct gfx_scene_damage {
    gfx_rect_t rects[GFX_SCENE_MAX_DAMAGE];
    uint32 count;
} gfx_scene_damage_t;

typedef struct gfx_scene {
    gfx_scene_node_t nodes[GFX_SCENE_MAX_NODES]; /* index 0 = back, last = front */
    uint32 count;
    uint32 next_id;
    gfx_rect_t damage[GFX_SCENE_MAX_DAMAGE];
    uint32 damage_count;
} gfx_scene_t;

typedef struct gfx_clip_stack {
    gfx_rect_t rects[GFX_CLIP_STACK_MAX];
    uint32 depth;
} gfx_clip_stack_t;

/* Scene lifecycle and nodes. */
void gfx_scene_init(gfx_scene_t* scene);
uint32 gfx_scene_add_surface(gfx_scene_t* scene, gfx_surface_t* surface,
                             sint32 x, sint32 y, uint8 opacity, uint8 visible);
uint32 gfx_scene_add_color(gfx_scene_t* scene, gfx_rect_t bounds,
                           gfx_color_t color, uint8 opacity, uint8 visible);
gfx_scene_node_t* gfx_scene_find(gfx_scene_t* scene, uint32 id);
gfx_rect_t gfx_scene_node_rect(const gfx_scene_node_t* node);
int gfx_scene_remove(gfx_scene_t* scene, uint32 id);

/* Scene edits (bounds are the node's old and new destination rectangles). */
int gfx_scene_move(gfx_scene_t* scene, uint32 id, sint32 x, sint32 y);
int gfx_scene_resize(gfx_scene_t* scene, uint32 id, uint32 w, uint32 h);
int gfx_scene_set_opacity(gfx_scene_t* scene, uint32 id, uint8 opacity);
int gfx_scene_set_visible(gfx_scene_t* scene, uint32 id, uint8 visible);
int gfx_scene_restack(gfx_scene_t* scene, uint32 id, uint32 index);
int gfx_scene_raise(gfx_scene_t* scene, uint32 id);
int gfx_scene_lower(gfx_scene_t* scene, uint32 id);

/* Render back-to-front into target, clipped to clip_rect and target bounds. */
void gfx_scene_render(const gfx_scene_t* scene, gfx_surface_t* target,
                      gfx_rect_t clip_rect);

/* Topmost visible, non-zero-opacity node containing the point, or 0. */
uint32 gfx_scene_hit_test(const gfx_scene_t* scene, sint32 x, sint32 y);

/* Damage accumulated by scene edits. prepare_damage copies and clears it. */
void gfx_scene_clear_damage(gfx_scene_t* scene);
uint32 gfx_scene_prepare_damage(gfx_scene_t* scene, gfx_scene_damage_t* out);

/* Nested clip rectangles (each push intersects with the current clip). */
void gfx_clip_stack_init(gfx_clip_stack_t* stack, gfx_rect_t base);
int gfx_clip_stack_push(gfx_clip_stack_t* stack, gfx_rect_t clip);
int gfx_clip_stack_pop(gfx_clip_stack_t* stack);
gfx_rect_t gfx_clip_stack_current(const gfx_clip_stack_t* stack);

/* Offscreen scene selftest: returns 0 on success, logs PASS/FAIL. */
int gfx_scene_selftest(void);

#endif /* GFX_SCENE_H */
