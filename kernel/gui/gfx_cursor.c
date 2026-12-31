#include "gfx_pointer.h"
#include "string.h"

/*
 * Software cursor sprite data.
 *
 * The arrow is stored as an explicit 12x19 mask with a 1px outline derived
 * from the solid cursor color chosen by the active theme.  Pixels outside the
 * mask are fully transparent ARGB zero.  The sprite can be built at integer
 * 1x or 2x scale for high-resolution/large-scale themes; the hotspot is
 * scaled with the bitmap.
 */

static const char* const g_cursor_pattern[GFX_CURSOR_H] = {
    "X...........",
    "XX..........",
    "X.X.........",
    "X..X........",
    "X...X.......",
    "X....X......",
    "X.....X.....",
    "X......X....",
    "X.......X...",
    "X........X..",
    "X.........X.",
    "X..........X",
    "X......XXXXX",
    "X...X..X....",
    "X..XX..X....",
    "X.X.X..X....",
    "XX..X..X....",
    "X....X..X...",
    ".....X..X..."
};

static int cursor_pattern_solid(uint32 x, uint32 y) {
    if (x >= GFX_CURSOR_W || y >= GFX_CURSOR_H) {
        return 0;
    }
    return g_cursor_pattern[y][x] == 'X';
}

static int cursor_pattern_edge(uint32 x, uint32 y) {
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            sint32 nx = (sint32)x + dx;
            sint32 ny = (sint32)y + dy;
            if (nx < 0 || ny < 0 ||
                nx >= (sint32)GFX_CURSOR_W || ny >= (sint32)GFX_CURSOR_H) {
                continue;
            }
            if (cursor_pattern_solid((uint32)nx, (uint32)ny)) {
                return 1;
            }
        }
    }
    return 0;
}

void gfx_cursor_build(gfx_cursor_sprite_t* sprite, gfx_color_t solid,
                      gfx_color_t outline, uint32 scale) {
    if (!sprite) {
        return;
    }
    memset(sprite, 0, sizeof(*sprite));
    if (scale < 1u) {
        scale = 1u;
    }
    if (scale > GFX_CURSOR_MAX_SCALE) {
        scale = GFX_CURSOR_MAX_SCALE;
    }
    uint32 w = GFX_CURSOR_W * scale;
    uint32 h = GFX_CURSOR_H * scale;
    if (gfx_surface_init(&sprite->surface, w, h, w, sprite->pixels) != 0) {
        return;
    }
    sprite->scale = scale;
    sprite->hotspot_x = 0;
    sprite->hotspot_y = 0;
    sprite->valid = 1;

    for (uint32 y = 0; y < h; y++) {
        for (uint32 x = 0; x < w; x++) {
            uint32 sx = x / scale;
            uint32 sy = y / scale;
            uint32 idx = y * w + x;
            if (cursor_pattern_solid(sx, sy)) {
                sprite->pixels[idx] = solid | 0xFF000000u;
                sprite->mask[idx] = 1;
            } else if (cursor_pattern_edge(sx, sy)) {
                sprite->pixels[idx] = outline | 0xFF000000u;
                sprite->mask[idx] = 1;
            } else {
                sprite->pixels[idx] = 0;
                sprite->mask[idx] = 0;
            }
        }
    }
    gfx_surface_reset_clip(&sprite->surface);
}

int gfx_cursor_set_hotspot(gfx_cursor_sprite_t* sprite, sint32 x, sint32 y) {
    if (!sprite || !sprite->valid) {
        return -1;
    }
    if (x < 0 || y < 0 ||
        (uint32)x >= sprite->surface.width ||
        (uint32)y >= sprite->surface.height) {
        return -1;
    }
    sprite->hotspot_x = x;
    sprite->hotspot_y = y;
    return 0;
}

uint32 gfx_cursor_width(const gfx_cursor_sprite_t* sprite) {
    return (sprite && sprite->valid) ? sprite->surface.width : 0u;
}

uint32 gfx_cursor_height(const gfx_cursor_sprite_t* sprite) {
    return (sprite && sprite->valid) ? sprite->surface.height : 0u;
}

int gfx_cursor_selftest(void) {
    static gfx_cursor_sprite_t sprite;
    gfx_color_t solid = GFX_RGB(255, 255, 255);
    gfx_color_t outline = GFX_RGB(0, 0, 0);
    gfx_cursor_build(&sprite, solid, outline, 1u);
    if (!sprite.valid || sprite.surface.width != GFX_CURSOR_W ||
        sprite.surface.height != GFX_CURSOR_H ||
        sprite.hotspot_x != 0 || sprite.hotspot_y != 0 ||
        sprite.mask[0] != 1u || sprite.pixels[0] != solid ||
        sprite.mask[GFX_CURSOR_W - 1] != 0u ||
        sprite.pixels[GFX_CURSOR_W - 1] != 0u ||
        GFX_ALPHA(sprite.pixels[0]) != 0xFFu) {
        return -1;
    }
    if (gfx_cursor_set_hotspot(&sprite, 2, 3) != 0 ||
        sprite.hotspot_x != 2 || sprite.hotspot_y != 3 ||
        gfx_cursor_set_hotspot(&sprite, -1, 0) == 0 ||
        gfx_cursor_set_hotspot(&sprite, (sint32)sprite.surface.width, 0) == 0) {
        return -1;
    }
    /* Restore the explicit default hotspot for the 1x sprite. */
    sprite.hotspot_x = 0;
    sprite.hotspot_y = 0;

    gfx_cursor_build(&sprite, solid, outline, 2u);
    if (!sprite.valid || sprite.surface.width != GFX_CURSOR_W * 2u ||
        sprite.surface.height != GFX_CURSOR_H * 2u ||
        sprite.scale != 2u || sprite.hotspot_x != 0 || sprite.hotspot_y != 0 ||
        sprite.mask[0] != 1u ||
        sprite.mask[(GFX_CURSOR_H * 2u - 1u) * (GFX_CURSOR_W * 2u) +
                    (GFX_CURSOR_W * 2u - 1u)] != 0u) {
        return -1;
    }
    return 0;
}
