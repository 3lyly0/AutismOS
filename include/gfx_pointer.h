#ifndef GFX_POINTER_H
#define GFX_POINTER_H

#include "gfx.h"
#include "input_events.h"

/*
 * Phase 5 software cursor sprite and single pointer state machine.
 *
 * The cursor is a compositor overlay: it is never a scene node and never
 * persists in retained surfaces.  The pointer state machine consumes
 * normalized main-loop input events, resolves hover targets through a
 * caller-supplied hit-test callback, captures the target on press, enters drag
 * only after the movement threshold, and synthesizes click/double-click/wheel
 * events for the caller.
 */

#define GFX_CURSOR_W 12u
#define GFX_CURSOR_H 19u
#define GFX_CURSOR_MAX_SCALE 2u
#define GFX_CURSOR_MAX_W (GFX_CURSOR_W * GFX_CURSOR_MAX_SCALE)
#define GFX_CURSOR_MAX_H (GFX_CURSOR_H * GFX_CURSOR_MAX_SCALE)

#define GFX_POINTER_DRAG_THRESHOLD_DEFAULT 4u
#define GFX_POINTER_DOUBLE_CLICK_MS_DEFAULT 400u
#define GFX_POINTER_DOUBLE_CLICK_TOLERANCE_DEFAULT 4u

typedef struct gfx_cursor_sprite {
    gfx_surface_t surface;      /* ARGB pixels, internal storage */
    gfx_color_t pixels[GFX_CURSOR_MAX_W * GFX_CURSOR_MAX_H];
    uint8 mask[GFX_CURSOR_MAX_W * GFX_CURSOR_MAX_H];
    uint32 scale;
    uint8 valid;
    uint8 reserved[3];
    /* Explicit hotspot, relative to the top-left of the sprite. */
    sint32 hotspot_x;
    sint32 hotspot_y;
} gfx_cursor_sprite_t;

/* Build a 12x19 (or integer 2x) ARGB arrow with a transparent mask. */
void gfx_cursor_build(gfx_cursor_sprite_t* sprite, gfx_color_t solid,
                      gfx_color_t outline, uint32 scale);
int gfx_cursor_set_hotspot(gfx_cursor_sprite_t* sprite, sint32 x, sint32 y);
uint32 gfx_cursor_width(const gfx_cursor_sprite_t* sprite);
uint32 gfx_cursor_height(const gfx_cursor_sprite_t* sprite);
int gfx_cursor_selftest(void);

typedef enum {
    GFX_POINTER_STATE_IDLE = 0,
    GFX_POINTER_STATE_HOVER,
    GFX_POINTER_STATE_PRESSED,
    GFX_POINTER_STATE_DRAG
} gfx_pointer_state_t;

typedef enum {
    GFX_POINTER_EV_NONE = 0,
    GFX_POINTER_EV_HOVER,
    GFX_POINTER_EV_PRESS,
    GFX_POINTER_EV_MOVE,
    GFX_POINTER_EV_DRAG_START,
    GFX_POINTER_EV_DRAG_MOVE,
    GFX_POINTER_EV_RELEASE,
    GFX_POINTER_EV_CLICK,
    GFX_POINTER_EV_DOUBLE_CLICK,
    GFX_POINTER_EV_WHEEL,
    GFX_POINTER_EV_CANCEL
} gfx_pointer_event_type_t;

typedef struct gfx_pointer_event {
    gfx_pointer_event_type_t type;
    gfx_pointer_state_t state;
    uint32 target;          /* primary target (capture target while pressed) */
    uint32 hover_target;    /* current hover target */
    sint32 x;
    sint32 y;
    sint32 dx;
    sint32 dy;
    sint32 press_x;
    sint32 press_y;
    uint32 buttons;
    uint32 button;          /* button bit for press/release/click */
    uint32 button_changed;
    uint32 click_count;     /* 1 = single click, 2 = double click */
    sint32 wheel_delta;
    uint32 timestamp;
    input_source_t source;
} gfx_pointer_event_t;

typedef uint32 (*gfx_pointer_hit_test_fn)(sint32 x, sint32 y, void* user_data);
typedef void (*gfx_pointer_dispatch_fn)(const gfx_pointer_event_t* event,
                                        void* user_data);

typedef struct gfx_pointer_stats {
    sint32 x;
    sint32 y;
    gfx_pointer_state_t state;
    uint32 hover_target;
    uint32 capture_target;
    uint32 buttons;
    uint32 moves;
    uint32 hovers;
    uint32 presses;
    uint32 drags;
    uint32 releases;
    uint32 clicks;
    uint32 double_clicks;
    uint32 wheels;
    uint32 cancels;
    gfx_pointer_event_type_t last_event;
    uint32 last_target;
    uint32 last_click_count;
    uint32 last_press_tick;
} gfx_pointer_stats_t;

void gfx_pointer_init(gfx_pointer_hit_test_fn hit_test,
                      gfx_pointer_dispatch_fn dispatch,
                      void* user_data);
void gfx_pointer_set_log(uint8 enabled);

/* Consume one normalized main-loop input event (mouse events only). */
void gfx_pointer_handle_event(const input_event_t* event);

/* Focus-loss / safety cancellation: releases any capture without a click. */
void gfx_pointer_cancel(const char* reason);

void gfx_pointer_get_stats(gfx_pointer_stats_t* out);
void gfx_pointer_debug_query(void);

/* Offscreen cursor overlay + pointer FSM selftest. Logs POINTER: selftest PASS. */
int gfx_pointer_selftest(void);

#endif /* GFX_POINTER_H */
