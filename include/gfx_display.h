#ifndef GFX_DISPLAY_H
#define GFX_DISPLAY_H

#include "gfx.h"

/* Native 32bpp linear framebuffer backend with a full-screen shadow surface. */

int gfx_display_init(void);
uint8 gfx_display_available(void);
uint32 gfx_display_width(void);
uint32 gfx_display_height(void);
uint32 gfx_display_pitch(void);
uint32 gfx_display_bpp(void);
uint64 gfx_display_fb_base(void);
gfx_surface_t* gfx_display_backbuffer(void);

typedef struct gfx_display_stats {
    uint32 width;
    uint32 height;
    uint32 pitch;
    uint32 bpp;
    uint64 fb_base;
    uint8 gui_enabled;
    uint8 reserved[3];
} gfx_display_stats_t;

void gfx_display_get_stats(gfx_display_stats_t* out);

void gfx_display_present_rect(gfx_rect_t rect);
void gfx_display_present_all(void);
int gfx_display_selftest(void);

#endif /* GFX_DISPLAY_H */
