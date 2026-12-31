#ifndef DESKTOP_H
#define DESKTOP_H

#include "types.h"
#include "wm.h"

#define MAX_WINDOWS WM_MAX_WINDOWS

typedef struct {
    sint32 x;
    sint32 y;
    sint32 width;
    sint32 height;
} rect_t;

typedef struct {
    uint32 titlebar_height;
    uint32 border_thickness;
    uint32 shadow_size;
    uint32 close_button_size;
    uint32 resize_grip_size;
    uint32 content_padding;
} desktop_chrome_t;

typedef enum {
    DESKTOP_HIT_NONE = 0,
    DESKTOP_HIT_CLIENT = 1,
    DESKTOP_HIT_TITLEBAR = 2,
    DESKTOP_HIT_CLOSE = 3,
    DESKTOP_HIT_MAXIMIZE = 4,
    DESKTOP_HIT_RESIZE = 5
} desktop_hit_region_t;

/* Legacy shell window flags alias the WM flags. */
#define WINDOW_FLAG_VISIBLE    WM_WINDOW_FLAG_VISIBLE
#define WINDOW_FLAG_FOCUSED    WM_WINDOW_FLAG_FOCUSED
#define WINDOW_FLAG_DRAGGABLE  WM_WINDOW_FLAG_DRAGGABLE
#define WINDOW_FLAG_RESIZABLE  WM_WINDOW_FLAG_RESIZABLE
#define WINDOW_FLAG_MAXIMIZED  WM_WINDOW_FLAG_MAXIMIZED

/* The desktop shell exposes WM windows through the legacy window_t name. */
typedef wm_window_t window_t;

/* Desktop state (windows themselves are owned by the WM). */
typedef struct {
    uint32 window_count;
    uint32 focused_window;
    int mouse_x, mouse_y;
    int last_mouse_x, last_mouse_y;
    uint8 mouse_buttons;
    uint8 initialized;
    uint8 needs_redraw;
    uint8 start_menu_open;
    uint32 active_window;
    desktop_hit_region_t active_hit;
    sint32 drag_offset_x;
    sint32 drag_offset_y;
    uint32 resize_origin_width;
    uint32 resize_origin_height;
} desktop_t;

/* Initialize desktop */
void desktop_init(void);

/* Mark the desktop shell as the active interaction mode */
void desktop_activate(void);

/* Check whether keyboard/mouse input should target the desktop shell */
uint8 is_desktop_mode(void);
void desktop_set_dirty(void);
void desktop_request_theme_apply(void);
const desktop_chrome_t* desktop_get_chrome(void);

/* Get desktop state */
desktop_t* desktop_get_state(void);

/* Create a new window */
window_t* desktop_create_window(const char* title, uint32 x, uint32 y,
                                uint32 w, uint32 h);

/* Close a window */
void desktop_close_window(uint32 window_id);

/* Draw the entire desktop */
void desktop_draw(void);

/* Handle mouse event */
void desktop_handle_mouse(int x, int y, uint8 buttons);

/* Handle keyboard event */
void desktop_handle_key(char key);

/* Get focused window */
window_t* desktop_get_focused(void);

/* Focus a window */
void desktop_focus_window(uint32 window_id);
void desktop_move_window(window_t* w, sint32 x, sint32 y);
void desktop_resize_window(window_t* w, uint32 width, uint32 height);
void desktop_toggle_maximize(window_t* w);
void desktop_get_window_content_rect(const window_t* w, rect_t* rect);
desktop_hit_region_t desktop_hit_test_window(const window_t* w,
                                              sint32 x, sint32 y);

/* Draw window frame */
void desktop_draw_window(window_t* w);

/* Update mouse position */
void desktop_update_mouse(int dx, int dy, uint8 buttons);

/* Compatibility no-op: cursor is a compositor overlay, never drawn from IRQ. */
void desktop_draw_mouse_direct(void);

#endif
