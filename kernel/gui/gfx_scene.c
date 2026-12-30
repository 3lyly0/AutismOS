#include "gfx_scene.h"
#include "string.h"

static int scene_rect_intersect(gfx_rect_t a, gfx_rect_t b, gfx_rect_t* out) {
    if (!out) {
        return 0;
    }
    sint64 ax0 = a.x;
    sint64 ay0 = a.y;
    sint64 ax1 = ax0 + (sint64)a.w;
    sint64 ay1 = ay0 + (sint64)a.h;
    sint64 bx0 = b.x;
    sint64 by0 = b.y;
    sint64 bx1 = bx0 + (sint64)b.w;
    sint64 by1 = by0 + (sint64)b.h;
    sint64 x0 = ax0 > bx0 ? ax0 : bx0;
    sint64 y0 = ay0 > by0 ? ay0 : by0;
    sint64 x1 = ax1 < bx1 ? ax1 : bx1;
    sint64 y1 = ay1 < by1 ? ay1 : by1;
    if (x1 <= x0 || y1 <= y0) {
        *out = gfx_rect_make(0, 0, 0, 0);
        return 0;
    }
    *out = gfx_rect_make((sint32)x0, (sint32)y0,
                         (uint32)(x1 - x0), (uint32)(y1 - y0));
    return 1;
}

static int rect_contains_point(gfx_rect_t r, sint32 x, sint32 y) {
    if (r.w == 0 || r.h == 0) {
        return 0;
    }
    sint64 px = x;
    sint64 py = y;
    sint64 rx0 = r.x;
    sint64 ry0 = r.y;
    sint64 rx1 = rx0 + (sint64)r.w;
    sint64 ry1 = ry0 + (sint64)r.h;
    return px >= rx0 && px < rx1 && py >= ry0 && py < ry1;
}

static gfx_rect_t rect_union(gfx_rect_t a, gfx_rect_t b) {
    if (a.w == 0 || a.h == 0) {
        return b;
    }
    if (b.w == 0 || b.h == 0) {
        return a;
    }
    sint64 ax0 = a.x;
    sint64 ay0 = a.y;
    sint64 ax1 = ax0 + (sint64)a.w;
    sint64 ay1 = ay0 + (sint64)a.h;
    sint64 bx0 = b.x;
    sint64 by0 = b.y;
    sint64 bx1 = bx0 + (sint64)b.w;
    sint64 by1 = by0 + (sint64)b.h;
    sint64 x0 = ax0 < bx0 ? ax0 : bx0;
    sint64 y0 = ay0 < by0 ? ay0 : by0;
    sint64 x1 = ax1 > bx1 ? ax1 : bx1;
    sint64 y1 = ay1 > by1 ? ay1 : by1;
    return gfx_rect_make((sint32)x0, (sint32)y0,
                         (uint32)(x1 - x0), (uint32)(y1 - y0));
}

static void scene_record_damage(gfx_scene_t* scene, gfx_rect_t rect) {
    if (!scene || rect.w == 0 || rect.h == 0) {
        return;
    }
    if (scene->damage_count < GFX_SCENE_MAX_DAMAGE) {
        scene->damage[scene->damage_count++] = rect;
        return;
    }
    /* Bounded accumulator: collapse into one conservative bounding rect. */
    gfx_rect_t merged = scene->damage[0];
    for (uint32 i = 1; i < scene->damage_count; i++) {
        merged = rect_union(merged, scene->damage[i]);
    }
    scene->damage[0] = rect_union(merged, rect);
    scene->damage_count = 1;
}

static gfx_scene_node_t* scene_find_index(gfx_scene_t* scene, uint32 id,
                                          uint32* out_index) {
    if (!scene || id == 0) {
        return NULL;
    }
    for (uint32 i = 0; i < scene->count; i++) {
        if (scene->nodes[i].id == id) {
            if (out_index) {
                *out_index = i;
            }
            return &scene->nodes[i];
        }
    }
    return NULL;
}

static uint32 scene_alloc_id(gfx_scene_t* scene) {
    if (scene->next_id == 0) {
        scene->next_id = 1;
    }
    uint32 id = scene->next_id++;
    if (scene->next_id == 0) {
        scene->next_id = 1;
    }
    return id;
}

static gfx_scene_node_t* scene_append(gfx_scene_t* scene) {
    if (!scene || scene->count >= GFX_SCENE_MAX_NODES) {
        return NULL;
    }
    gfx_scene_node_t* node = &scene->nodes[scene->count];
    memset(node, 0, sizeof(*node));
    node->id = scene_alloc_id(scene);
    scene->count++;
    return node;
}

void gfx_scene_init(gfx_scene_t* scene) {
    if (!scene) {
        return;
    }
    memset(scene, 0, sizeof(*scene));
    scene->next_id = 1;
}

uint32 gfx_scene_add_surface(gfx_scene_t* scene, gfx_surface_t* surface,
                             sint32 x, sint32 y, uint8 opacity, uint8 visible) {
    if (!surface || surface->width == 0 || surface->height == 0) {
        return 0;
    }
    gfx_scene_node_t* node = scene_append(scene);
    if (!node) {
        return 0;
    }
    node->kind = GFX_NODE_SURFACE;
    node->visible = visible;
    node->opacity = opacity;
    node->surface = surface;
    node->x = x;
    node->y = y;
    node->w = surface->width;
    node->h = surface->height;
    scene_record_damage(scene, gfx_scene_node_rect(node));
    return node->id;
}

uint32 gfx_scene_add_color(gfx_scene_t* scene, gfx_rect_t bounds,
                           gfx_color_t color, uint8 opacity, uint8 visible) {
    if (bounds.w == 0 || bounds.h == 0) {
        return 0;
    }
    gfx_scene_node_t* node = scene_append(scene);
    if (!node) {
        return 0;
    }
    node->kind = GFX_NODE_SOLID_COLOR;
    node->visible = visible;
    node->opacity = opacity;
    node->color = color;
    node->x = bounds.x;
    node->y = bounds.y;
    node->w = bounds.w;
    node->h = bounds.h;
    scene_record_damage(scene, gfx_scene_node_rect(node));
    return node->id;
}

gfx_scene_node_t* gfx_scene_find(gfx_scene_t* scene, uint32 id) {
    return scene_find_index(scene, id, NULL);
}

gfx_rect_t gfx_scene_node_rect(const gfx_scene_node_t* node) {
    if (!node) {
        return gfx_rect_make(0, 0, 0, 0);
    }
    return gfx_rect_make(node->x, node->y, node->w, node->h);
}

int gfx_scene_remove(gfx_scene_t* scene, uint32 id) {
    uint32 index = 0;
    gfx_scene_node_t* node = scene_find_index(scene, id, &index);
    if (!node) {
        return -1;
    }
    scene_record_damage(scene, gfx_scene_node_rect(node));
    for (uint32 i = index; i + 1 < scene->count; i++) {
        scene->nodes[i] = scene->nodes[i + 1];
    }
    scene->count--;
    memset(&scene->nodes[scene->count], 0, sizeof(scene->nodes[scene->count]));
    return 0;
}

int gfx_scene_move(gfx_scene_t* scene, uint32 id, sint32 x, sint32 y) {
    gfx_scene_node_t* node = scene_find_index(scene, id, NULL);
    if (!node) {
        return -1;
    }
    if (node->x == x && node->y == y) {
        return 0;
    }
    scene_record_damage(scene, gfx_scene_node_rect(node));
    node->x = x;
    node->y = y;
    scene_record_damage(scene, gfx_scene_node_rect(node));
    return 0;
}

int gfx_scene_resize(gfx_scene_t* scene, uint32 id, uint32 w, uint32 h) {
    if (w == 0 || h == 0) {
        return -1;
    }
    gfx_scene_node_t* node = scene_find_index(scene, id, NULL);
    if (!node) {
        return -1;
    }
    if (node->w == w && node->h == h) {
        return 0;
    }
    scene_record_damage(scene, gfx_scene_node_rect(node));
    node->w = w;
    node->h = h;
    scene_record_damage(scene, gfx_scene_node_rect(node));
    return 0;
}

int gfx_scene_set_opacity(gfx_scene_t* scene, uint32 id, uint8 opacity) {
    gfx_scene_node_t* node = scene_find_index(scene, id, NULL);
    if (!node) {
        return -1;
    }
    if (node->opacity == opacity) {
        return 0;
    }
    node->opacity = opacity;
    scene_record_damage(scene, gfx_scene_node_rect(node));
    return 0;
}

int gfx_scene_set_visible(gfx_scene_t* scene, uint32 id, uint8 visible) {
    gfx_scene_node_t* node = scene_find_index(scene, id, NULL);
    if (!node) {
        return -1;
    }
    if (node->visible == visible) {
        return 0;
    }
    node->visible = visible;
    scene_record_damage(scene, gfx_scene_node_rect(node));
    return 0;
}

int gfx_scene_restack(gfx_scene_t* scene, uint32 id, uint32 index) {
    uint32 old_index = 0;
    gfx_scene_node_t* node = scene_find_index(scene, id, &old_index);
    if (!node) {
        return -1;
    }
    if (scene->count == 0) {
        return -1;
    }
    if (index >= scene->count) {
        index = scene->count - 1;
    }
    uint32 lo = old_index < index ? old_index : index;
    uint32 hi = old_index > index ? old_index : index;
    for (uint32 i = lo; i <= hi; i++) {
        scene_record_damage(scene, gfx_scene_node_rect(&scene->nodes[i]));
    }
    if (index == old_index) {
        return 0;
    }
    gfx_scene_node_t moved = scene->nodes[old_index];
    if (index > old_index) {
        for (uint32 i = old_index; i < index; i++) {
            scene->nodes[i] = scene->nodes[i + 1];
        }
    } else {
        for (uint32 i = old_index; i > index; i--) {
            scene->nodes[i] = scene->nodes[i - 1];
        }
    }
    scene->nodes[index] = moved;
    return 0;
}

int gfx_scene_raise(gfx_scene_t* scene, uint32 id) {
    if (!scene) {
        return -1;
    }
    return gfx_scene_restack(scene, id, scene->count > 0 ? scene->count - 1 : 0);
}

int gfx_scene_lower(gfx_scene_t* scene, uint32 id) {
    return gfx_scene_restack(scene, id, 0);
}

void gfx_scene_render(const gfx_scene_t* scene, gfx_surface_t* target,
                      gfx_rect_t clip_rect) {
    if (!scene || !target || !target->pixels) {
        return;
    }
    gfx_rect_t saved_clip = target->clip;
    gfx_surface_intersect_clip(target, clip_rect);
    if (target->clip.w == 0 || target->clip.h == 0) {
        target->clip = saved_clip;
        return;
    }

    for (uint32 i = 0; i < scene->count; i++) {
        const gfx_scene_node_t* node = &scene->nodes[i];
        if (!node->visible || node->opacity == 0) {
            continue;
        }
        gfx_rect_t bounds = gfx_scene_node_rect(node);
        if (bounds.w == 0 || bounds.h == 0) {
            continue;
        }
        if (node->kind == GFX_NODE_SOLID_COLOR) {
            uint32 alpha = ((uint32)GFX_ALPHA(node->color) *
                            (uint32)node->opacity + 127u) / 255u;
            if (alpha == 0) {
                continue;
            }
            if (alpha == 255) {
                gfx_fill(target, bounds, node->color);
            } else {
                gfx_blend_fill(target, bounds,
                               GFX_ARGB(alpha, GFX_RED(node->color),
                                        GFX_GREEN(node->color),
                                        GFX_BLUE(node->color)));
            }
        } else if (node->kind == GFX_NODE_SURFACE) {
            const gfx_surface_t* src = node->surface;
            if (!src || !src->pixels || src->width == 0 || src->height == 0) {
                continue;
            }
            uint32 cw = node->w < src->width ? node->w : src->width;
            uint32 ch = node->h < src->height ? node->h : src->height;
            if (cw == 0 || ch == 0) {
                continue;
            }
            gfx_blit(target, node->x, node->y, src,
                     gfx_rect_make(0, 0, cw, ch), node->opacity);
        }
    }

    target->clip = saved_clip;
}

uint32 gfx_scene_hit_test(const gfx_scene_t* scene, sint32 x, sint32 y) {
    if (!scene) {
        return 0;
    }
    for (uint32 i = scene->count; i > 0; i--) {
        const gfx_scene_node_t* node = &scene->nodes[i - 1];
        if (!node->visible || node->opacity == 0) {
            continue;
        }
        if (rect_contains_point(gfx_scene_node_rect(node), x, y)) {
            return node->id;
        }
    }
    return 0;
}

void gfx_scene_clear_damage(gfx_scene_t* scene) {
    if (scene) {
        scene->damage_count = 0;
    }
}

uint32 gfx_scene_prepare_damage(gfx_scene_t* scene, gfx_scene_damage_t* out) {
    if (!out) {
        return 0;
    }
    out->count = 0;
    if (!scene) {
        return 0;
    }
    uint32 count = scene->damage_count;
    if (count > GFX_SCENE_MAX_DAMAGE) {
        count = GFX_SCENE_MAX_DAMAGE;
    }
    for (uint32 i = 0; i < count; i++) {
        out->rects[i] = scene->damage[i];
    }
    out->count = count;
    scene->damage_count = 0;
    return count;
}

void gfx_clip_stack_init(gfx_clip_stack_t* stack, gfx_rect_t base) {
    if (!stack) {
        return;
    }
    stack->depth = 0;
    stack->rects[0] = base;
    stack->depth = 1;
}

int gfx_clip_stack_push(gfx_clip_stack_t* stack, gfx_rect_t clip) {
    if (!stack || stack->depth == 0 || stack->depth >= GFX_CLIP_STACK_MAX) {
        return -1;
    }
    gfx_rect_t clipped;
    (void)scene_rect_intersect(stack->rects[stack->depth - 1], clip, &clipped);
    stack->rects[stack->depth++] = clipped;
    return 0;
}

int gfx_clip_stack_pop(gfx_clip_stack_t* stack) {
    if (!stack || stack->depth <= 1) {
        return -1;
    }
    stack->depth--;
    return 0;
}

gfx_rect_t gfx_clip_stack_current(const gfx_clip_stack_t* stack) {
    if (!stack || stack->depth == 0) {
        return gfx_rect_make(0, 0, 0, 0);
    }
    return stack->rects[stack->depth - 1];
}
