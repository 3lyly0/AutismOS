#ifndef GFX_H
#define GFX_H

#include "types.h"

/*
 * Phase 5 graphics foundation.
 *
 * All CPU-side pixels are 32bpp 0xAARRGGBB.  Framebuffer packing is a backend
 * concern; rendering never writes VRAM directly.
 */

typedef uint32 gfx_color_t;

#define GFX_ALPHA_OPAQUE 0xFFu
#define GFX_ARGB(a, r, g, b) \
    (((gfx_color_t)(a) << 24) | ((gfx_color_t)(r) << 16) | \
     ((gfx_color_t)(g) << 8) | (gfx_color_t)(b))
#define GFX_RGB(r, g, b) GFX_ARGB(GFX_ALPHA_OPAQUE, (r), (g), (b))
#define GFX_ALPHA(c) ((uint8)(((gfx_color_t)(c)) >> 24))
#define GFX_RED(c)   ((uint8)(((gfx_color_t)(c)) >> 16))
#define GFX_GREEN(c) ((uint8)(((gfx_color_t)(c)) >> 8))
#define GFX_BLUE(c)  ((uint8)((gfx_color_t)(c)))

#define GFX_COLOR_BLACK       GFX_RGB(0, 0, 0)
#define GFX_COLOR_WHITE       GFX_RGB(255, 255, 255)

typedef struct gfx_rect {
    sint32 x;
    sint32 y;
    uint32 w;
    uint32 h;
} gfx_rect_t;

#define GFX_DAMAGE_MAX_RECTS 32

typedef struct gfx_damage {
    gfx_rect_t bounds;      /* coordinate space bounds for rects */
    gfx_rect_t rects[GFX_DAMAGE_MAX_RECTS];
    uint32 count;
    uint8 full;             /* full bounds must be treated dirty */
    uint8 reserved[3];
} gfx_damage_t;

typedef struct gfx_surface {
    uint32 width;
    uint32 height;
    uint32 stride;          /* pixels per row */
    gfx_color_t* pixels;
    gfx_rect_t clip;        /* current clip rectangle, surface coordinates */
    uint32 flags;
    uint32 alloc_pages;     /* owned PMM pages, 0 for caller storage */
    gfx_damage_t* damage;   /* optional attached damage tracker */
} gfx_surface_t;

static inline gfx_rect_t gfx_rect_make(sint32 x, sint32 y, uint32 w, uint32 h) {
    gfx_rect_t r;
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    return r;
}

static inline int gfx_rect_empty(gfx_rect_t r) {
    return r.w == 0 || r.h == 0;
}

/* Surface lifecycle. */
int gfx_surface_init(gfx_surface_t* s, uint32 width, uint32 height,
                     uint32 stride, gfx_color_t* pixels);
int gfx_surface_alloc(gfx_surface_t* s, uint32 width, uint32 height);
void gfx_surface_free(gfx_surface_t* s);
void gfx_surface_reset_clip(gfx_surface_t* s);
int gfx_surface_set_clip(gfx_surface_t* s, gfx_rect_t clip);
void gfx_surface_intersect_clip(gfx_surface_t* s, gfx_rect_t clip);

/* Damage tracking: fixed-capacity clipped/merged rectangle list. */
void gfx_damage_init(gfx_damage_t* d, gfx_rect_t bounds);
void gfx_damage_clear(gfx_damage_t* d);
int gfx_damage_empty(const gfx_damage_t* d);
void gfx_damage_mark_full(gfx_damage_t* d);
void gfx_damage_add(gfx_damage_t* d, gfx_rect_t r);
void gfx_surface_attach_damage(gfx_surface_t* s, gfx_damage_t* d);
void gfx_surface_mark_dirty(gfx_surface_t* s, gfx_rect_t r);
void gfx_surface_mark_all_dirty(gfx_surface_t* s);

/* Raster primitives (all clipped to the surface clip rectangle). */
void gfx_surface_clear(gfx_surface_t* s, gfx_color_t color);
void gfx_fill(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color);
void gfx_blend_fill(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color);
void gfx_stroke_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color);
void gfx_hline(gfx_surface_t* s, sint32 x, sint32 y, uint32 w, gfx_color_t color);
void gfx_vline(gfx_surface_t* s, sint32 x, sint32 y, uint32 h, gfx_color_t color);
void gfx_pixel(gfx_surface_t* s, sint32 x, sint32 y, gfx_color_t color);
void gfx_line(gfx_surface_t* s, sint32 x0, sint32 y0, sint32 x1, sint32 y1,
                   gfx_color_t color);
void gfx_blit(gfx_surface_t* s, sint32 dx, sint32 dy,
              const gfx_surface_t* src, gfx_rect_t src_rect, uint8 opacity);

/* Bitmap text. Glyphs are 5x7 in an 8x8 cell; scale is an integer >= 1. */
uint32 gfx_font_char_width(void);
uint32 gfx_font_char_height(void);
uint32 gfx_text_width(const char* text, uint32 scale);
uint32 gfx_text_height(uint32 scale);
void gfx_char(gfx_surface_t* s, sint32 x, sint32 y, char ch,
                   gfx_color_t color, uint32 scale);
void gfx_text(gfx_surface_t* s, sint32 x, sint32 y, const char* text,
                   gfx_color_t color, uint32 scale);
void gfx_text_clipped(gfx_surface_t* s, gfx_rect_t bounds, sint32 x, sint32 y,
                           const char* text, gfx_color_t color, uint32 scale);

/* Framebuffer channel packing (used by the display backend and selftest). */
gfx_color_t gfx_pack_fb(gfx_color_t color, uint32 red_pos, uint32 green_pos,
                        uint32 blue_pos);

/* Boot selftest: returns 0 on success. */
int gfx_selftest(void);

#endif /* GFX_H */
