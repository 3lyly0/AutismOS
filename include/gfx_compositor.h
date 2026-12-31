#ifndef GFX_COMPOSITOR_H
#define GFX_COMPOSITOR_H

#include "gfx.h"
#include "gfx_scene.h"

/*
 * Dirty-rectangle compositor and paced frame scheduler.
 *
 * The compositor owns a single scene referenced by all GUI layers.  Each
 * frame it gathers explicit invalidation, scene edit damage, and per-surface
 * raster damage, composites only those clipped rectangles into the shadow
 * backbuffer, and presents the same rectangles to the native framebuffer.
 */

typedef struct gfx_compositor_stats {
    uint32 frame;               /* last presented frame number */
    uint32 rects;               /* dirty rects in last frame */
    uint32 composited_pixels;   /* pixels composited in last frame */
    uint32 presented_pixels;    /* pixels presented in last frame */
    uint32 composite_ticks;     /* timer ticks spent compositing */
    uint32 present_ticks;       /* timer ticks spent presenting */
    uint32 periodic_frames;     /* total frames presented by the pacer */
    uint32 full_frames;         /* presented frames that used full-screen path */
    uint32 dirty_frames;        /* presented frames that used dirty rects */
    uint8 full;                 /* last frame used full-screen fallback */
    uint8 reserved[3];
} gfx_compositor_stats_t;

typedef struct gfx_frame_stats {
    uint32 fps;
    uint32 avg_ms;
    uint32 max_ms;
    uint32 last_composite_ticks;
    uint32 last_present_ticks;
    uint32 periodic_frames;
    uint32 full_frames;
    uint32 dirty_frames;
    uint32 dirty_rects;
    uint32 dirty_pixels;
    uint32 coalesced;
    uint32 full_redraws;
} gfx_frame_stats_t;

struct gfx_cursor_sprite;

int gfx_compositor_init(gfx_scene_t* scene);
uint8 gfx_compositor_available(void);
gfx_scene_t* gfx_compositor_scene(void);

/* Software cursor compositor overlay.  The cursor is never a scene node or
 * part of retained surfaces; changing its sprite/position/hotspot/visibility
 * damages both old and new cursor rectangles. */
void gfx_compositor_set_cursor(const struct gfx_cursor_sprite* sprite,
                               sint32 x, sint32 y, uint8 visible);
void gfx_compositor_refresh_cursor(void);
gfx_rect_t gfx_compositor_cursor_rect(void);

void gfx_compositor_invalidate(gfx_rect_t rect);
void gfx_compositor_invalidate_all(void);
int gfx_compositor_has_damage(void);
int gfx_compositor_render_frame(void);
void gfx_compositor_get_stats(gfx_compositor_stats_t* out);
uint32 gfx_compositor_frame_count(void);

/* Frame pacing driven by g_timer_ticks.  Called from the main loop only. */
void gfx_frame_init(void);
void gui_pump(void);
uint32 gfx_frame_fps(void);
uint32 gfx_frame_avg_ms(void);
uint32 gfx_frame_max_ms(void);
uint32 gfx_frame_coalesced(void);
void gfx_frame_get_stats(gfx_frame_stats_t* out);
void gfx_frame_flush_stats(void);

/* Offscreen selftest: returns 0 on success and logs damage selftest PASS. */
int gfx_compositor_selftest(void);
int gfx_compositor_cursor_selftest(void);

#endif /* GFX_COMPOSITOR_H */
