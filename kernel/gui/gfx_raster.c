#include "gfx.h"
#include "string.h"

extern const uint8* gfx_font_glyph(char ch);

static int gfx_blend_channel(uint32 src, uint32 dst, uint32 sa) {
    uint32 v = src * sa + dst * (255u - sa) + 127u;
    return (int)(v / 255u);
}

static gfx_color_t gfx_blend_pixel(gfx_color_t src, gfx_color_t dst) {
    uint32 sa = GFX_ALPHA(src);
    if (sa == 0) {
        return dst;
    }
    if (sa == 255) {
        return src | 0xFF000000u;
    }
    uint32 r = (uint32)gfx_blend_channel(GFX_RED(src), GFX_RED(dst), sa);
    uint32 g = (uint32)gfx_blend_channel(GFX_GREEN(src), GFX_GREEN(dst), sa);
    uint32 b = (uint32)gfx_blend_channel(GFX_BLUE(src), GFX_BLUE(dst), sa);
    return GFX_ARGB(255, r, g, b);
}

static int rect_clip(const gfx_surface_t* s, gfx_rect_t* r, sint64* x0,
                     sint64* y0, sint64* x1, sint64* y1) {
    if (!s || !s->pixels || !r) {
        return 0;
    }
    sint64 ax0 = r->x;
    sint64 ay0 = r->y;
    sint64 ax1 = ax0 + (sint64)r->w;
    sint64 ay1 = ay0 + (sint64)r->h;
    sint64 cx0 = s->clip.x;
    sint64 cy0 = s->clip.y;
    sint64 cx1 = cx0 + (sint64)s->clip.w;
    sint64 cy1 = cy0 + (sint64)s->clip.h;
    sint64 rx0 = ax0 > cx0 ? ax0 : cx0;
    sint64 ry0 = ay0 > cy0 ? ay0 : cy0;
    sint64 rx1 = ax1 < cx1 ? ax1 : cx1;
    sint64 ry1 = ay1 < cy1 ? ay1 : cy1;
    if (rx1 <= rx0 || ry1 <= ry0) {
        return 0;
    }
    *x0 = rx0;
    *y0 = ry0;
    *x1 = rx1;
    *y1 = ry1;
    return 1;
}

static void mark_clipped(gfx_surface_t* s, sint64 x0, sint64 y0,
                         sint64 x1, sint64 y1) {
    if (!s || !s->damage || x1 <= x0 || y1 <= y0) {
        return;
    }
    gfx_surface_mark_dirty(s, gfx_rect_make((sint32)x0, (sint32)y0,
                                            (uint32)(x1 - x0),
                                            (uint32)(y1 - y0)));
}

static void fill_clipped_raw(gfx_surface_t* s, sint64 x0, sint64 y0,
                             sint64 x1, sint64 y1, gfx_color_t color) {
    color |= 0xFF000000u;
    for (sint64 y = y0; y < y1; y++) {
        gfx_color_t* row = s->pixels + (uint64)y * s->stride;
        for (sint64 x = x0; x < x1; x++) {
            row[x] = color;
        }
    }
}

static void fill_no_mark(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color) {
    sint64 x0, y0, x1, y1;
    if (!rect_clip(s, &r, &x0, &y0, &x1, &y1)) {
        return;
    }
    fill_clipped_raw(s, x0, y0, x1, y1, color);
}

void gfx_fill(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color) {
    sint64 x0, y0, x1, y1;
    if (!rect_clip(s, &r, &x0, &y0, &x1, &y1)) {
        return;
    }
    mark_clipped(s, x0, y0, x1, y1);
    fill_clipped_raw(s, x0, y0, x1, y1, color);
}

void gfx_blend_fill(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color) {
    uint32 sa = GFX_ALPHA(color);
    if (sa == 0) {
        return;
    }
    if (sa == 255) {
        gfx_fill(s, r, color);
        return;
    }
    sint64 x0, y0, x1, y1;
    if (!rect_clip(s, &r, &x0, &y0, &x1, &y1)) {
        return;
    }
    mark_clipped(s, x0, y0, x1, y1);
    for (sint64 y = y0; y < y1; y++) {
        gfx_color_t* row = s->pixels + (uint64)y * s->stride;
        for (sint64 x = x0; x < x1; x++) {
            row[x] = gfx_blend_pixel(color, row[x]);
        }
    }
}

void gfx_surface_clear(gfx_surface_t* s, gfx_color_t color) {
    if (!s) {
        return;
    }
    gfx_rect_t old_clip = s->clip;
    gfx_surface_reset_clip(s);
    gfx_fill(s, gfx_rect_make(0, 0, s->width, s->height), color);
    s->clip = old_clip;
}

void gfx_stroke_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t color) {
    if (!s || r.w == 0 || r.h == 0) {
        return;
    }
    gfx_hline(s, r.x, r.y, r.w, color);
    if (r.h > 1) {
        gfx_hline(s, r.x, r.y + (sint32)r.h - 1, r.w, color);
    }
    gfx_vline(s, r.x, r.y, r.h, color);
    if (r.w > 1) {
        gfx_vline(s, r.x + (sint32)r.w - 1, r.y, r.h, color);
    }
}

void gfx_hline(gfx_surface_t* s, sint32 x, sint32 y, uint32 w, gfx_color_t color) {
    gfx_fill(s, gfx_rect_make(x, y, w, 1), color);
}

void gfx_vline(gfx_surface_t* s, sint32 x, sint32 y, uint32 h, gfx_color_t color) {
    gfx_fill(s, gfx_rect_make(x, y, 1, h), color);
}

void gfx_pixel(gfx_surface_t* s, sint32 x, sint32 y, gfx_color_t color) {
    gfx_fill(s, gfx_rect_make(x, y, 1, 1), color);
}

static void pixel_no_mark(gfx_surface_t* s, sint32 x, sint32 y,
                          gfx_color_t color) {
    if (!s || !s->pixels) {
        return;
    }
    sint64 cx1 = (sint64)s->clip.x + s->clip.w;
    sint64 cy1 = (sint64)s->clip.y + s->clip.h;
    if ((sint64)x < s->clip.x || (sint64)y < s->clip.y ||
        (sint64)x >= cx1 || (sint64)y >= cy1) {
        return;
    }
    s->pixels[(uint64)y * s->stride + (uint64)x] = color | 0xFF000000u;
}

void gfx_line(gfx_surface_t* s, sint32 x0, sint32 y0, sint32 x1, sint32 y1,
                   gfx_color_t color) {
    if (!s || !s->pixels) {
        return;
    }
    sint32 minx = x0 < x1 ? x0 : x1;
    sint32 maxx = x0 > x1 ? x0 : x1;
    sint32 miny = y0 < y1 ? y0 : y1;
    sint32 maxy = y0 > y1 ? y0 : y1;
    gfx_rect_t bounds = gfx_rect_make(minx, miny,
                                      (uint32)((sint64)maxx - minx + 1),
                                      (uint32)((sint64)maxy - miny + 1));
    sint64 bx0, by0, bx1, by1;
    if (rect_clip(s, &bounds, &bx0, &by0, &bx1, &by1)) {
        mark_clipped(s, bx0, by0, bx1, by1);
    }
    sint64 dx = x1 >= x0 ? (sint64)x1 - x0 : (sint64)x0 - x1;
    sint64 dy = y1 >= y0 ? (sint64)y1 - y0 : (sint64)y0 - y1;
    sint32 sx = x0 < x1 ? 1 : -1;
    sint32 sy = y0 < y1 ? 1 : -1;
    sint64 err = dx - dy;
    for (;;) {
        pixel_no_mark(s, x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        sint64 e2 = err * 2;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void gfx_blit(gfx_surface_t* s, sint32 dx, sint32 dy,
              const gfx_surface_t* src, gfx_rect_t src_rect, uint8 opacity) {
    if (!s || !src || !src->pixels || opacity == 0) {
        return;
    }
    gfx_rect_t sr = src_rect;
    /* Clip source rect to the source surface without changing its clip. */
    if (sr.w == 0 || sr.h == 0) {
        return;
    }
    if (sr.x < 0) {
        uint32 cut = (uint32)(-sr.x);
        if (cut >= sr.w) {
            return;
        }
        sr.x += (sint32)cut;
        sr.w -= cut;
        dx += (sint32)cut;
    }
    if (sr.y < 0) {
        uint32 cut = (uint32)(-sr.y);
        if (cut >= sr.h) {
            return;
        }
        sr.y += (sint32)cut;
        sr.h -= cut;
        dy += (sint32)cut;
    }
    if ((uint64)sr.x + sr.w > src->width) {
        if ((uint64)sr.x >= src->width) {
            return;
        }
        sr.w = src->width - (uint32)sr.x;
    }
    if ((uint64)sr.y + sr.h > src->height) {
        if ((uint64)sr.y >= src->height) {
            return;
        }
        sr.h = src->height - (uint32)sr.y;
    }

    gfx_rect_t dst = gfx_rect_make(dx, dy, sr.w, sr.h);
    sint64 x0, y0, x1, y1;
    if (!rect_clip(s, &dst, &x0, &y0, &x1, &y1)) {
        return;
    }
    mark_clipped(s, x0, y0, x1, y1);
    sint64 off_x = x0 - dx;
    sint64 off_y = y0 - dy;

    for (sint64 y = y0; y < y1; y++) {
        const gfx_color_t* srow = src->pixels +
            (uint64)(sr.y + off_y + (y - y0)) * src->stride + sr.x + off_x;
        gfx_color_t* drow = s->pixels + (uint64)y * s->stride;
        for (sint64 x = x0; x < x1; x++) {
            gfx_color_t sc = srow[x - x0];
            uint32 sa = GFX_ALPHA(sc);
            if (opacity != 255) {
                sa = (sa * opacity + 127u) / 255u;
            }
            if (sa == 0) {
                continue;
            }
            if (sa == 255 && opacity == 255) {
                drow[x] = sc | 0xFF000000u;
            } else {
                gfx_color_t blended = GFX_ARGB(sa, GFX_RED(sc), GFX_GREEN(sc), GFX_BLUE(sc));
                drow[x] = gfx_blend_pixel(blended, drow[x]);
            }
        }
    }
}

static void char_no_mark(gfx_surface_t* s, sint32 x, sint32 y, char ch,
                         gfx_color_t color, uint32 scale) {
    const uint8* glyph = gfx_font_glyph(ch);
    for (uint32 col = 0; col < 5; col++) {
        uint8 bits = glyph[col];
        for (uint32 row = 0; row < 7; row++) {
            if (bits & (1u << row)) {
                fill_no_mark(s, gfx_rect_make(x + (sint32)(col * scale),
                                              y + (sint32)(row * scale),
                                              scale, scale), color);
            }
        }
    }
}

void gfx_char(gfx_surface_t* s, sint32 x, sint32 y, char ch,
                   gfx_color_t color, uint32 scale) {
    if (!s || !s->pixels || scale == 0) {
        return;
    }
    gfx_surface_mark_dirty(s, gfx_rect_make(x, y, 5u * scale, 7u * scale));
    char_no_mark(s, x, y, ch, color, scale);
}

void gfx_text(gfx_surface_t* s, sint32 x, sint32 y, const char* text,
                   gfx_color_t color, uint32 scale) {
    if (!s || !s->pixels || !text || scale == 0) {
        return;
    }
    uint32 len = 0;
    while (text[len]) {
        len++;
    }
    if (len == 0) {
        return;
    }
    gfx_surface_mark_dirty(s, gfx_rect_make(x, y, len * 8u * scale,
                                            8u * scale));
    sint32 cx = x;
    while (*text) {
        char_no_mark(s, cx, y, *text++, color, scale);
        cx += (sint32)(8 * scale);
    }
}

void gfx_text_clipped(gfx_surface_t* s, gfx_rect_t bounds, sint32 x, sint32 y,
                           const char* text, gfx_color_t color, uint32 scale) {
    if (!s || !text || scale == 0 || bounds.w == 0 || bounds.h == 0) {
        return;
    }
    gfx_rect_t old_clip = s->clip;
    gfx_surface_intersect_clip(s, bounds);
    gfx_text(s, x, y, text, color, scale);
    s->clip = old_clip;
}
