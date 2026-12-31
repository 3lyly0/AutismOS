#ifndef APP_H
#define APP_H

#include "types.h"
#include "gfx.h"
#include "wm.h"

/*
 * Phase 5.9 in-kernel application contract and registry.
 *
 * An app exposes a stable id/name/icon hint plus init/launch callbacks and the
 * window client callbacks (draw, event, resize, destroy).  launch() creates a
 * WM window (or focuses/returns the existing instance) and prepares its
 * per-window user_data and widget tree.  app_launch() wires the generic
 * callbacks onto the returned window before marking it dirty; all calls are
 * main-loop only.
 */

#define APP_MAX 8u

typedef void (*app_draw_fn)(wm_window_t* w, gfx_surface_t* client);
typedef int (*app_event_fn)(wm_window_t* w, const gfx_event_t* event);
typedef void (*app_resize_fn)(wm_window_t* w, uint32 client_w, uint32 client_h);
typedef void (*app_destroy_fn)(wm_window_t* w);

typedef struct app {
    const char* id;
    const char* name;
    const char* icon_hint;
    int (*init)(void);
    wm_window_t* (*launch)(void);
    app_draw_fn draw;
    app_event_fn event;
    app_resize_fn resize;
    app_destroy_fn destroy;
} app_t;

/* Reset the registry and register the built-in apps (idempotent). */
int app_registry_init(void);
int app_register(const app_t* app);

uint32 app_count(void);
const app_t* app_at(uint32 index);
const app_t* app_find(const char* id);

wm_window_t* app_launch(uint32 index);
wm_window_t* app_launch_id(const char* id);

#endif /* APP_H */
