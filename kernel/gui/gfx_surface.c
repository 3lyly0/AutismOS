#include "gfx.h"
#include "gfx_alloc.h"
#include "string.h"

#define GFX_SURFACE_FLAG_OWNED 0x1u

static gfx_rect_t rect_intersect(gfx_rect_t a, gfx_rect_t b) {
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
    gfx_rect_t out;
    if (x1 <= x0 || y1 <= y0) {
        return gfx_rect_make(0, 0, 0, 0);
    }
    out.x = (sint32)x0;
    out.y = (sint32)y0;
    out.w = (uint32)(x1 - x0);
    out.h = (uint32)(y1 - y0);
    return out;
}

int gfx_surface_init(gfx_surface_t* s, uint32 width, uint32 height,
                     uint32 stride, gfx_color_t* pixels) {
    if (!s || !pixels || width == 0 || height == 0) {
        return -1;
    }
    if (stride == 0) {
        stride = width;
    }
    if (stride < width) {
        return -1;
    }
    s->width = width;
    s->height = height;
    s->stride = stride;
    s->pixels = pixels;
    s->flags = 0;
    s->alloc_pages = 0;
    s->damage = NULL;
    s->clip = gfx_rect_make(0, 0, width, height);
    return 0;
}

int gfx_surface_alloc(gfx_surface_t* s, uint32 width, uint32 height) {
    if (!s || width == 0 || height == 0) {
        return -1;
    }
    uint64 pixels = (uint64)width * (uint64)height;
    if (pixels > 0x1FFFFFFFu) {
        return -1;
    }
    uint64 bytes = pixels * 4u;
    gfx_color_t* mem = (gfx_color_t*)gfx_alloc_pages(bytes);
    if (!mem) {
        return -1;
    }
    if (gfx_surface_init(s, width, height, width, mem) != 0) {
        gfx_free_pages(mem, bytes);
        return -1;
    }
    s->flags |= GFX_SURFACE_FLAG_OWNED;
    s->alloc_pages = (uint32)((bytes + 4095u) / 4096u);
    return 0;
}

void gfx_surface_free(gfx_surface_t* s) {
    if (!s) {
        return;
    }
    if ((s->flags & GFX_SURFACE_FLAG_OWNED) && s->pixels && s->alloc_pages) {
        uint64 bytes = (uint64)s->alloc_pages * 4096u;
        gfx_free_pages(s->pixels, bytes);
    }
    memset(s, 0, sizeof(*s));
}

void gfx_surface_reset_clip(gfx_surface_t* s) {
    if (!s) {
        return;
    }
    s->clip = gfx_rect_make(0, 0, s->width, s->height);
}

int gfx_surface_set_clip(gfx_surface_t* s, gfx_rect_t clip) {
    if (!s) {
        return -1;
    }
    gfx_rect_t full = gfx_rect_make(0, 0, s->width, s->height);
    s->clip = rect_intersect(clip, full);
    return 0;
}

void gfx_surface_intersect_clip(gfx_surface_t* s, gfx_rect_t clip) {
    if (!s) {
        return;
    }
    s->clip = rect_intersect(s->clip, clip);
}

gfx_color_t gfx_pack_fb(gfx_color_t color, uint32 red_pos, uint32 green_pos,
                        uint32 blue_pos) {
    uint32 r = GFX_RED(color);
    uint32 g = GFX_GREEN(color);
    uint32 b = GFX_BLUE(color);
    return (gfx_color_t)((r << red_pos) | (g << green_pos) | (b << blue_pos));
}
