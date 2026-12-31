#ifndef WM_H
#define WM_H

#include "types.h"
#include "gfx.h"
#include "gfx_theme.h"
#include "gfx_widget.h"

/*
 * Retained-surface window manager.
 *
 * Each window owns a client surface sized to its client area and a transparent
 * chrome surface sized to the full outer rectangle.  Window nodes live in the
 * compositor scene between the wallpaper (index 0) and shell overlays; moving
 * and raising only edit scene geometry/z-order, while client draw callbacks run
 * only on client damage, theme changes, or resize.  All entry points are
 * main-loop code: IRQ handlers only enqueue input for the shell.
 */

#define WM_MAX_WINDOWS 16
#define WM_TITLE_MAX   32

#define WM_WINDOW_FLAG_VISIBLE    0x01u
#define WM_WINDOW_FLAG_FOCUSED    0x02u
#define WM_WINDOW_FLAG_DRAGGABLE  0x04u
#define WM_WINDOW_FLAG_RESIZABLE  0x08u
#define WM_WINDOW_FLAG_MAXIMIZED  0x10u

typedef enum {
    WM_WINDOW_STATE_NORMAL = 0,
    WM_WINDOW_STATE_MAXIMIZED = 1,
    WM_WINDOW_STATE_MINIMIZED = 2
} wm_window_state_t;

typedef enum {
    WM_HIT_NONE = 0,
    WM_HIT_CLIENT = 1,
    WM_HIT_TITLEBAR = 2,
    WM_HIT_CLOSE = 3,
    WM_HIT_MAXIMIZE = 4,
    WM_HIT_RESIZE = 5
} wm_hit_region_t;

typedef struct gfx_scene gfx_scene_t;
typedef struct wm_window_s wm_window_t;

#define WM_MAX_CLIENT_RECTS 16

typedef struct wm_stats {
    uint32 window_count;
    uint32 focused_id;
    uint32 order_count;
    uint32 order_ids[WM_MAX_WINDOWS];
} wm_stats_t;

typedef void (*wm_draw_fn)(wm_window_t* w, gfx_surface_t* client);
typedef int (*wm_event_fn)(wm_window_t* w, const gfx_event_t* event);
typedef void (*wm_resize_fn)(wm_window_t* w, uint32 client_w,
                             uint32 client_h);
typedef void (*wm_close_fn)(wm_window_t* w);
typedef void (*wm_change_fn)(void* user_data);

struct wm_window_s {
    uint32 id;
    uint32 generation;
    uint32 x, y;
    uint32 width, height;
    uint32 restore_x, restore_y;
    uint32 restore_width, restore_height;
    char title[WM_TITLE_MAX];
    uint8 visible;
    uint8 focused;
    uint8 minimized;
    uint8 close_requested;
    uint8 state;
    uint8 reserved_flags[3];
    uint8 border_color;
    uint8 title_color;
    uint32 flags;
    uint32 min_width;
    uint32 min_height;

    /* Legacy desktop callback shims. */
    void (*draw_content)(wm_window_t* w);
    void (*handle_key)(wm_window_t* w, char key);
    void (*handle_mouse)(wm_window_t* w, sint32 local_x, sint32 local_y,
                         uint8 buttons);
    void* app_data;

    /* Modern WM callbacks. */
    wm_draw_fn on_draw;
    wm_event_fn on_event;
    wm_resize_fn on_resize;
    wm_close_fn on_close;
    void* user_data;
    void* owner_app;
    gfx_widget_tree_t* widget_tree;

    /* Retained surfaces and scene nodes (owned by the WM). */
    gfx_surface_t client_surface;
    gfx_damage_t client_damage;
    gfx_surface_t chrome_surface;
    gfx_damage_t chrome_damage;
    uint32 client_node;
    uint32 chrome_node;
    uint8 client_dirty;
    uint8 chrome_dirty;
    uint8 captured_drag;
    uint8 reserved_state[1];

    gfx_window_controls_t controls;
    gfx_widget_tree_t controls_tree;

    gfx_rect_t client_rects[WM_MAX_CLIENT_RECTS];
    uint32 client_rect_count;
};

/* Lifecycle and scene integration. */
int wm_init(gfx_scene_t* scene, uint32 base_index, sint32 workspace_x,
            sint32 workspace_y, uint32 workspace_w, uint32 workspace_h,
            const gfx_layout_t* layout);
void wm_shutdown(void);
uint8 wm_available(void);
void wm_set_change_callback(wm_change_fn callback, void* user_data);
void wm_set_workspace(sint32 x, sint32 y, uint32 w, uint32 h);
void wm_set_layout(const gfx_layout_t* layout);
void wm_apply_theme(void);
void wm_reconcile(void);
void wm_tick(void);
void wm_get_stats(wm_stats_t* out);

/* Window management. */
wm_window_t* wm_create_window(const char* title, uint32 x, uint32 y,
                              uint32 w, uint32 h);
int wm_close_window(uint32 id);
wm_window_t* wm_window_by_id(uint32 id);
wm_window_t* wm_window_by_index(uint32 index);
uint32 wm_window_count(void);
uint32 wm_focused_id(void);
wm_window_t* wm_focused(void);
uint32 wm_z_index(const wm_window_t* w);
int wm_focus_window(uint32 id);
void wm_cycle_focus(int forward);
int wm_move_window(wm_window_t* w, sint32 x, sint32 y);
int wm_resize_window(wm_window_t* w, uint32 width, uint32 height);
int wm_toggle_maximize(wm_window_t* w);
int wm_minimize_window(wm_window_t* w);
void wm_taskbar_activate(uint32 id);
void wm_get_outer_rect(const wm_window_t* w, gfx_rect_t* out);
void wm_get_client_rect(const wm_window_t* w, gfx_rect_t* out);
void wm_get_client_origin(const wm_window_t* w, sint32* x, sint32* y);
uint32 wm_client_width(const wm_window_t* w);
uint32 wm_client_height(const wm_window_t* w);
void wm_invalidate_client(wm_window_t* w);
void wm_invalidate_client_rect(wm_window_t* w, gfx_rect_t rect);
void wm_invalidate_chrome(wm_window_t* w);

/* Status line and debug getters. */
const char* wm_status_text(void);
void wm_set_status_text(const char* text);

/* Hit testing and input routing (main-loop / pointer FSM context only). */
wm_hit_region_t wm_hit_test(sint32 x, sint32 y, uint32* out_id,
                            uint32* out_gen);
wm_hit_region_t wm_hit_test_window(const wm_window_t* w, sint32 x, sint32 y);
void wm_pointer_press(uint32 id, wm_hit_region_t region, sint32 x, sint32 y,
                      uint32 buttons);
void wm_pointer_move(sint32 x, sint32 y, uint32 buttons);
void wm_pointer_drag_start(sint32 x, sint32 y, uint32 buttons);
void wm_pointer_drag_move(sint32 x, sint32 y, uint32 buttons);
void wm_pointer_release(sint32 x, sint32 y, uint32 buttons);
void wm_pointer_cancel(void);
void wm_pointer_wheel(uint32 id, sint32 x, sint32 y, uint32 buttons,
                      sint32 delta);
void wm_pointer_double_click(uint32 id, sint32 x, sint32 y);
void wm_update_hover(sint32 x, sint32 y);
int wm_dispatch_key(wm_window_t* w, char key);

/* Offscreen selftest: logs "WM: selftest PASS" on success. */
int wm_selftest(void);

#endif /* WM_H */
