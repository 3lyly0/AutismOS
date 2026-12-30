#include "graphics.h"
#include "string.h"
#include "video.h"
#include "desktop.h"
#include "input_manager.h"
#include "theme.h"
#include "widget.h"
#include "vfs.h"
#include "gfx.h"
#include "gfx_compositor.h"
#include "gfx_display.h"
#include "ux.h"
#include "xhci.h"

/*
 * Desktop Shell - AutismOS (Refactored)
 * 
 * Uses the new input_manager for mouse/keyboard events,
 * theme system for colors, and widget system for UI components.
 *
 * Phase 5.4: the native backend runs the shell entirely on retained surfaces
 * and scene nodes.  Input handlers only mutate state and set dirty flags; the
 * main loop reconciles surfaces/scene and the paced compositor presents
 * damaged rectangles.  A legacy direct-draw path remains for fallback boots
 * without a native display.
 */

// ============================================================================
// Constants
// ============================================================================

#define TASKBAR_HEIGHT 20
#define START_BUTTON_W 58
#define START_BUTTON_H 14
#define START_MENU_W 154
#define START_MENU_H 84
#define WINDOW_MIN_WIDTH 96
#define WINDOW_MIN_HEIGHT 72
#define TASKBAR_BUTTON_W 68
#define TASKBAR_BUTTON_SPACING 6

#define NATIVE_WIN_BASE_INDEX 3u
#define VFS_OVERLAY_W 200u
#define VFS_OVERLAY_H 96u
#define CURSOR_W 12u
#define CURSOR_H 19u

// ============================================================================
// Desktop State
// ============================================================================

static const desktop_chrome_t g_chrome = {
    18, /* titlebar_height */
    1,  /* border_thickness */
    4,  /* shadow_size */
    12, /* close_button_size */
    12, /* resize_grip_size */
    8   /* content_padding */
};

static desktop_t g_desktop;
static uint32 next_window_id = 1;
static volatile uint8 g_desktop_mode = 0;

typedef struct {
    uint32 id;
    gfx_surface_t surface;
    gfx_damage_t damage;
    uint32 node_id;
    uint8 surface_valid;
    uint8 dirty;
    uint32 cached_w;
    uint32 cached_h;
    uint8 cached_focused;
    uint8 cached_border;
    uint8 cached_title_color;
    char cached_title[32];
} native_window_res_t;

static struct {
    uint8 active;
    uint32 screen_w;
    uint32 screen_h;
    uint8 taskbar_dirty;
    uint8 menu_visible;
    uint8 usb_initialized;
    uint32 usb_version;
    uint32 pause_generation;
    int cursor_x;
    int cursor_y;
    uint8 cursor_position_valid;

    gfx_surface_t wallpaper;
    gfx_damage_t wallpaper_damage;
    uint32 wallpaper_node;

    gfx_surface_t taskbar;
    gfx_damage_t taskbar_damage;
    uint32 taskbar_node;

    gfx_surface_t menu;
    gfx_damage_t menu_damage;
    uint32 menu_node;

    gfx_surface_t vfs_overlay;
    gfx_damage_t vfs_damage;
    uint32 vfs_node;

    gfx_surface_t usb_overlay;
    gfx_damage_t usb_damage;
    uint32 usb_node;

    uint32 pause_bg_node;
    gfx_surface_t pause_label;
    gfx_damage_t pause_label_damage;
    uint32 pause_label_node;

    gfx_surface_t cursor;
    gfx_damage_t cursor_damage;
    uint32 cursor_node;

    native_window_res_t windows[MAX_WINDOWS];
} g_native;

// ============================================================================
// Forward Declarations (only for static functions)
// ============================================================================

static void desktop_cycle_focus(void);
static void desktop_close_focused(void);
static void desktop_toggle_launcher(void);
static void desktop_bring_to_front(uint32 index);
static void desktop_draw_wallpaper(void);
static void desktop_draw_taskbar(void);
static void desktop_draw_menu(void);
static void desktop_draw_resize_grip(const window_t* w);
static void desktop_draw_maximize_button(const window_t* w);
static void desktop_draw_window_direct(window_t* w);
static int point_in_rect(sint32 x, sint32 y, sint32 rx, sint32 ry, sint32 rw, sint32 rh);
static window_t* desktop_find_window_by_id(uint32 window_id);
static void desktop_get_workspace_rect(rect_t* rect);
static void desktop_mark_taskbar_dirty(void);
static void desktop_mark_window_dirty(window_t* w);
static native_window_res_t* native_find_window_res(uint32 id);
static int native_shell_init(void);
static void native_shell_fail(void);
static void native_sync_windows(gfx_scene_t* scene);
static void desktop_native_reconcile(void);

// ============================================================================
// Helper Functions
// ============================================================================

static int point_in_rect(sint32 x, sint32 y, sint32 rx, sint32 ry, sint32 rw, sint32 rh) {
    return x >= rx && x < (rx + rw) && y >= ry && y < (ry + rh);
}

static window_t* desktop_find_window_by_id(uint32 window_id) {
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        if (g_desktop.windows[i].id == window_id) {
            return &g_desktop.windows[i];
        }
    }
    return NULL;
}

static uint32 desktop_screen_width(void) {
    if (g_native.active && g_native.screen_w != 0) {
        return g_native.screen_w;
    }
    return SCREEN_WIDTH;
}

static uint32 desktop_screen_height(void) {
    if (g_native.active && g_native.screen_h != 0) {
        return g_native.screen_h;
    }
    return SCREEN_HEIGHT;
}

static void desktop_get_workspace_rect(rect_t* rect) {
    if (!rect) return;
    rect->x = 0;
    rect->y = 0;
    rect->width = (sint32)desktop_screen_width();
    rect->height = (sint32)desktop_screen_height() - TASKBAR_HEIGHT;
}

static void desktop_mark_taskbar_dirty(void) {
    if (g_native.active) {
        g_native.taskbar_dirty = 1;
    }
    g_desktop.needs_redraw = 1;
}

static void desktop_mark_window_dirty(window_t* w) {
    if (!w) return;
    if (g_native.active) {
        native_window_res_t* res = native_find_window_res(w->id);
        if (res) {
            res->dirty = 1;
        }
    }
    g_desktop.needs_redraw = 1;
}

static void desktop_cycle_focus(void) {
    if (g_desktop.window_count == 0) return;
    
    if (g_desktop.focused_window == 0) {
        desktop_focus_window(g_desktop.windows[g_desktop.window_count - 1].id);
        return;
    }
    
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        if (g_desktop.windows[i].id == g_desktop.focused_window) {
            if (i == 0) {
                desktop_focus_window(g_desktop.windows[g_desktop.window_count - 1].id);
            } else {
                desktop_focus_window(g_desktop.windows[i - 1].id);
            }
            return;
        }
    }
}

static void desktop_close_focused(void) {
    if (g_desktop.focused_window != 0) {
        desktop_close_window(g_desktop.focused_window);
    }
}

static void desktop_toggle_launcher(void) {
    g_desktop.start_menu_open = !g_desktop.start_menu_open;
    desktop_mark_taskbar_dirty();
}

static void desktop_bring_to_front(uint32 index) {
    if (index >= g_desktop.window_count || index == g_desktop.window_count - 1) return;
    
    window_t moved = g_desktop.windows[index];
    for (uint32 i = index; i + 1 < g_desktop.window_count; i++) {
        g_desktop.windows[i] = g_desktop.windows[i + 1];
    }
    g_desktop.windows[g_desktop.window_count - 1] = moved;
}

// ============================================================================
// Input Event Handler (registered with input_manager)
// ============================================================================

static void desktop_input_handler(const input_event_t* event, void* user_data) {
    (void)user_data;
    
    if (!g_desktop_mode) return;
    
    switch (event->type) {
        case INPUT_EVENT_MOUSE_MOVE: {
            sint32 new_x = event->data.mouse.x;
            sint32 new_y = event->data.mouse.y;
            
            if (new_x != g_desktop.mouse_x || new_y != g_desktop.mouse_y) {
                g_desktop.mouse_x = new_x;
                g_desktop.mouse_y = new_y;
                g_desktop.mouse_buttons = event->data.mouse.buttons;
                
                if (g_desktop.active_window != 0 && (event->data.mouse.buttons & MOUSE_BUTTON_LEFT)) {
                    window_t* w = desktop_find_window_by_id(g_desktop.active_window);
                    if (w) {
                        if (g_desktop.active_hit == DESKTOP_HIT_TITLEBAR && (w->flags & WINDOW_FLAG_DRAGGABLE)) {
                            desktop_move_window(w, new_x - g_desktop.drag_offset_x, new_y - g_desktop.drag_offset_y);
                        } else if (g_desktop.active_hit == DESKTOP_HIT_RESIZE && (w->flags & WINDOW_FLAG_RESIZABLE)) {
                            uint32 new_width = (uint32)(new_x - (sint32)w->x + 4);
                            uint32 new_height = (uint32)(new_y - (sint32)w->y + 4);
                            desktop_resize_window(w, new_width, new_height);
                        }
                    }
                }
                
                desktop_set_dirty();
            }
            break;
        }
            
        case INPUT_EVENT_MOUSE_PRESS: {
            g_desktop.mouse_x = event->data.mouse.x;
            g_desktop.mouse_y = event->data.mouse.y;
            g_desktop.mouse_buttons = event->data.mouse.buttons;
            
            uint32 sh = desktop_screen_height();
            uint32 sw = desktop_screen_width();
            if (event->data.mouse.button_changed == MOUSE_BUTTON_LEFT) {
                if (point_in_rect(g_desktop.mouse_x, g_desktop.mouse_y, 8, (sint32)sh - TASKBAR_HEIGHT + 3, START_BUTTON_W, START_BUTTON_H)) {
                    g_desktop.start_menu_open = !g_desktop.start_menu_open;
                    desktop_mark_taskbar_dirty();
                    return;
                }
                
                if (g_desktop.start_menu_open) {
                    g_desktop.start_menu_open = 0;
                    desktop_mark_taskbar_dirty();
                    return;
                }
                
                sint32 button_x = 74;
                for (uint32 i = 0; i < g_desktop.window_count; i++) {
                    if (button_x + TASKBAR_BUTTON_W < (sint32)sw &&
                        point_in_rect(g_desktop.mouse_x, g_desktop.mouse_y, button_x, (sint32)sh - TASKBAR_HEIGHT + 2, TASKBAR_BUTTON_W, 15)) {
                        desktop_focus_window(g_desktop.windows[i].id);
                        desktop_set_dirty();
                        return;
                    }
                    button_x += TASKBAR_BUTTON_W + TASKBAR_BUTTON_SPACING;
                }
                
                for (sint32 i = (sint32)g_desktop.window_count - 1; i >= 0; i--) {
                    window_t* w = &g_desktop.windows[i];
                    desktop_hit_region_t hit = desktop_hit_test_window(w, g_desktop.mouse_x, g_desktop.mouse_y);
                    if (hit == DESKTOP_HIT_NONE) continue;
                    
                    if (hit == DESKTOP_HIT_CLOSE) {
                        desktop_close_window(w->id);
                        desktop_set_dirty();
                        return;
                    }
                    
                    desktop_focus_window(w->id);
                    w = desktop_get_focused();
                    
                    if (hit == DESKTOP_HIT_MAXIMIZE) {
                        desktop_toggle_maximize(w);
                        desktop_set_dirty();
                        return;
                    }
                    
                    g_desktop.active_window = w->id;
                    g_desktop.active_hit = hit;
                    g_desktop.drag_offset_x = g_desktop.mouse_x - (sint32)w->x;
                    g_desktop.drag_offset_y = g_desktop.mouse_y - (sint32)w->y;
                    
                    if (hit == DESKTOP_HIT_CLIENT && w && w->handle_mouse) {
                        rect_t content;
                        desktop_get_window_content_rect(w, &content);
                        w->handle_mouse(w, g_desktop.mouse_x - content.x, g_desktop.mouse_y - content.y, g_desktop.mouse_buttons);
                        desktop_mark_window_dirty(w);
                    }
                    
                    desktop_set_dirty();
                    return;
                }
            }
            break;
        }
            
        case INPUT_EVENT_MOUSE_RELEASE: {
            g_desktop.mouse_buttons = event->data.mouse.buttons;
            
            if (event->data.mouse.button_changed == MOUSE_BUTTON_LEFT) {
                g_desktop.active_window = 0;
                g_desktop.active_hit = DESKTOP_HIT_NONE;
            }
            break;
        }
            
        case INPUT_EVENT_KEY_PRESS: {
            if (event->data.key.keycode == KEY_ESCAPE) {
                if (g_desktop.start_menu_open) {
                    g_desktop.start_menu_open = 0;
                    desktop_mark_taskbar_dirty();
                    return;
                }
            } else if (event->data.key.keycode == KEY_TAB && event->data.key.ctrl) {
                desktop_cycle_focus();
                desktop_set_dirty();
                return;
            }
            
            if (event->data.key.character) {
                desktop_handle_key(event->data.key.character);
            }
            break;
        }
            
        default:
            break;
    }
}

// ============================================================================
// Legacy / fallback drawing functions (also used to paint retained surfaces)
// ============================================================================

static void desktop_draw_wallpaper(void) {
    uint8 bg_primary = theme_color(THEME_BG_PRIMARY);
    uint8 bg_secondary = theme_color(THEME_BG_SECONDARY);
    uint8 accent = theme_color(THEME_ACCENT_PRIMARY);
    uint32 sw = desktop_screen_width();
    uint32 sh = desktop_screen_height();
    
    for (sint32 y = 0; y < (sint32)sh - TASKBAR_HEIGHT; y++) {
        uint8 color = bg_primary;
        if (y > 46 && y < 108) {
            color = bg_secondary;
        } else if (y >= 108) {
            color = accent;
        }
        draw_line(0, y, (sint32)sw - 1, y, color);
    }
    
    for (sint32 y = 10; y < (sint32)sh - TASKBAR_HEIGHT; y += 18) {
        for (sint32 x = 8; x < (sint32)sw; x += 22) {
            draw_pixel(x, y, theme_color(THEME_FG_PRIMARY));
            draw_pixel(x + 1, y + 1, theme_color(THEME_ACCENT_SECONDARY));
        }
    }
    
    uint8 logo_bg = theme_color(THEME_ACCENT_SECONDARY);
    uint8 logo_fg = theme_color(THEME_FG_PRIMARY);
    sint32 logo_x = (sint32)sw - 124;
    if (logo_x < 8) logo_x = 8;
    
    draw_filled_rect((uint32)logo_x, 18, 100, 54, logo_bg);
    draw_rect((uint32)logo_x, 18, 100, 54, theme_color(THEME_BORDER_NORMAL));
    draw_text((uint32)logo_x + 12, 30, "AutismOS", logo_fg);
    draw_text((uint32)logo_x + 12, 44, "Pixel desktop", logo_fg);
}

static void desktop_draw_taskbar(void) {
    uint8 taskbar_bg = theme_color(THEME_BG_SECONDARY);
    uint8 taskbar_border = theme_color(THEME_BORDER_NORMAL);
    uint8 text_color = theme_color(THEME_FG_PRIMARY);
    uint32 sw = desktop_screen_width();
    uint32 sh = desktop_screen_height();
    sint32 bar_y = (sint32)sh - TASKBAR_HEIGHT;
    
    draw_filled_rect(0, (uint32)bar_y, sw, TASKBAR_HEIGHT, taskbar_bg);
    draw_line(0, bar_y, (sint32)sw - 1, bar_y, taskbar_border);
    
    uint8 start_bg = g_desktop.start_menu_open ? 
                     theme_color(THEME_ACCENT_PRIMARY) : 
                     theme_color(THEME_STATE_NORMAL);
    uint8 start_fg = theme_color(THEME_FG_PRIMARY);
    
    draw_filled_rect(8, (uint32)(bar_y + 3), START_BUTTON_W, START_BUTTON_H, start_bg);
    draw_rect(8, (uint32)(bar_y + 3), START_BUTTON_W, START_BUTTON_H, taskbar_border);
    draw_text(18, (uint32)(bar_y + 7), "AutismOS", start_fg);
    
    sint32 x = 74;
    for (uint32 i = 0; i < g_desktop.window_count && x + TASKBAR_BUTTON_W < (sint32)sw - 8; i++) {
        window_t* w = &g_desktop.windows[i];
        
        uint8 btn_bg = w->focused ? 
                       theme_color(THEME_ACCENT_SECONDARY) : 
                       theme_color(THEME_STATE_NORMAL);
        uint8 btn_fg = w->focused ? 
                       theme_color(THEME_BG_PRIMARY) : 
                       theme_color(THEME_FG_PRIMARY);
        
        draw_filled_rect((uint32)x, (uint32)(bar_y + 2), TASKBAR_BUTTON_W, 15, btn_bg);
        draw_rect((uint32)x, (uint32)(bar_y + 2), TASKBAR_BUTTON_W, 15, taskbar_border);
        draw_text((uint32)x + 4, (uint32)(bar_y + 6), w->title, btn_fg);
        x += TASKBAR_BUTTON_W + TASKBAR_BUTTON_SPACING;
    }
    
    if (sw > 70) {
        draw_text(sw - 64, (uint32)sh - 13, "GUI shell", text_color);
    }
}

static void desktop_draw_menu(void) {
    if (!g_desktop.start_menu_open) return;
    
    uint8 menu_bg = theme_color(THEME_BG_TERTIARY);
    uint8 menu_border = theme_color(THEME_BORDER_NORMAL);
    uint8 header_bg = theme_color(THEME_ACCENT_PRIMARY);
    uint8 text_color = theme_color(THEME_FG_PRIMARY);
    uint32 sh = desktop_screen_height();
    
    sint32 menu_x = 8;
    sint32 menu_y = (sint32)sh - TASKBAR_HEIGHT - START_MENU_H;
    
    draw_filled_rect(menu_x, menu_y, START_MENU_W, START_MENU_H, menu_bg);
    draw_rect(menu_x, menu_y, START_MENU_W, START_MENU_H, menu_border);
    
    draw_filled_rect(menu_x, menu_y, START_MENU_W, 18, header_bg);
    draw_text(menu_x + 8, menu_y + 6, "AutismOS", text_color);
    
    sint32 item_y = menu_y + 24;
    draw_text(menu_x + 12, item_y + 2, "Status: Online", text_color);
    item_y += 18;
    draw_text(menu_x + 12, item_y + 2, "Mode: Protected (Ring 0)", theme_color(THEME_FG_SECONDARY));
    item_y += 18;
    draw_text(menu_x + 12, item_y + 2, "Press ESC to close", theme_color(THEME_FG_SECONDARY));
}

static void desktop_draw_resize_grip(const window_t* w) {
    sint32 grip_x = (sint32)(w->x + w->width - g_chrome.resize_grip_size - 3);
    sint32 grip_y = (sint32)(w->y + w->height - g_chrome.resize_grip_size - 3);
    uint8 grip_color = theme_color(THEME_BORDER_NORMAL);
    
    for (sint32 i = 0; i < 4; i++) {
        draw_line(grip_x + i * 3, grip_y + g_chrome.resize_grip_size - 1, 
                  grip_x + g_chrome.resize_grip_size - 1, grip_y + i * 3, grip_color);
    }
}

static void desktop_draw_maximize_button(const window_t* w) {
    uint32 x = w->x + w->width - g_chrome.close_button_size - 22;
    uint8 fill = (w->flags & WINDOW_FLAG_MAXIMIZED) ? 
                 theme_color(THEME_STATE_SUCCESS) : 
                 theme_color(THEME_STATE_NORMAL);
    
    draw_filled_rect(x, w->y + 3, g_chrome.close_button_size, g_chrome.close_button_size, fill);
    draw_rect(x, w->y + 3, g_chrome.close_button_size, g_chrome.close_button_size, 
              theme_color(THEME_BORDER_NORMAL));
    draw_rect(x + 3, w->y + 6, g_chrome.close_button_size - 6, g_chrome.close_button_size - 6, 
              theme_color(THEME_FG_PRIMARY));
}

static void desktop_draw_window_direct(window_t* w) {
    rect_t content;
    if (!w || !w->visible) return;
    
    desktop_get_window_content_rect(w, &content);
    
    uint8 titlebar_color, border_color, content_color;
    theme_get_window_colors(w->focused, &titlebar_color, &border_color, &content_color);
    
    draw_filled_rect(w->x + g_chrome.shadow_size, w->y + g_chrome.shadow_size, 
                    w->width, w->height, theme_color(THEME_BG_SECONDARY));
    
    draw_filled_rect(w->x, w->y, w->width, w->height, content_color);
    draw_rect(w->x, w->y, w->width, w->height, border_color);
    
    draw_filled_rect(w->x, w->y, w->width, g_chrome.titlebar_height, titlebar_color);
    draw_line((sint32)w->x, (sint32)(w->y + g_chrome.titlebar_height), 
              (sint32)(w->x + w->width - 1), (sint32)(w->y + g_chrome.titlebar_height), 
              theme_color(THEME_BORDER_NORMAL));
    
    draw_text(w->x + 6, w->y + 5, w->title, w->title_color);
    
    desktop_draw_maximize_button(w);
    
    draw_filled_rect(w->x + w->width - g_chrome.close_button_size - 6, w->y + 3, 
                    g_chrome.close_button_size, g_chrome.close_button_size, 
                    theme_color(THEME_STATE_ERROR));
    draw_rect(w->x + w->width - g_chrome.close_button_size - 6, w->y + 3, 
             g_chrome.close_button_size, g_chrome.close_button_size, 
             theme_color(THEME_BORDER_NORMAL));
    draw_text(w->x + w->width - g_chrome.close_button_size - 3, w->y + 6, "X", 
              theme_color(THEME_FG_PRIMARY));
    
    draw_filled_rect((uint32)content.x - 1, (uint32)content.y - 1, 
                    (uint32)content.width + 2, (uint32)content.height + 2, 
                    theme_color(THEME_BG_PRIMARY));
    
    if (w->flags & WINDOW_FLAG_RESIZABLE) {
        desktop_draw_resize_grip(w);
    }
    
    if (w->draw_content) {
        w->draw_content(w);
    }
}

// ============================================================================
// Native retained-surface helpers
// ============================================================================

static native_window_res_t* native_find_window_res(uint32 id) {
    if (id == 0) return NULL;
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        if (g_native.windows[i].id == id) {
            return &g_native.windows[i];
        }
    }
    return NULL;
}

static native_window_res_t* native_alloc_window_res(uint32 id) {
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        if (g_native.windows[i].id == 0) {
            memset(&g_native.windows[i], 0, sizeof(native_window_res_t));
            g_native.windows[i].id = id;
            return &g_native.windows[i];
        }
    }
    return NULL;
}

static int native_layer_alloc(gfx_surface_t* s, gfx_damage_t* d,
                              uint32 w, uint32 h) {
    if (w == 0 || h == 0) return -1;
    if (gfx_surface_alloc(s, w, h) != 0) return -1;
    gfx_surface_attach_damage(s, d);
    return 0;
}

static void native_clear_transparent(gfx_surface_t* s) {
    memset(s->pixels, 0, (size_t)s->width * (size_t)s->height * sizeof(gfx_color_t));
    gfx_surface_mark_all_dirty(s);
}

static void native_draw_wallpaper_surface(void) {
    uint32 w = g_native.screen_w;
    uint32 h = g_native.screen_h;
    uint8 bg_primary = theme_color(THEME_BG_PRIMARY);
    uint8 bg_secondary = theme_color(THEME_BG_SECONDARY);
    uint8 accent = theme_color(THEME_ACCENT_PRIMARY);
    uint8 dot_a = theme_color(THEME_FG_PRIMARY);
    uint8 dot_b = theme_color(THEME_ACCENT_SECONDARY);
    uint8 logo_bg = theme_color(THEME_ACCENT_SECONDARY);
    uint8 logo_fg = theme_color(THEME_FG_PRIMARY);
    uint8 border = theme_color(THEME_BORDER_NORMAL);

    graphics_set_target(&g_native.wallpaper, 0, 0);
    uint32 band1 = (h * 42u) / 100u;
    uint32 band2 = (h * 62u) / 100u;
    draw_filled_rect(0, 0, w, band1, bg_primary);
    draw_filled_rect(0, band1, w, band2 > band1 ? band2 - band1 : 0, bg_secondary);
    if (band2 < h) {
        draw_filled_rect(0, band2, w, h - band2, accent);
    }

    for (sint32 y = 24; y < (sint32)h - TASKBAR_HEIGHT; y += 32) {
        for (sint32 x = 16; x < (sint32)w; x += 32) {
            draw_pixel(x, y, dot_a);
            draw_pixel(x + 1, y + 1, dot_b);
        }
    }

    uint32 logo_w = 180;
    uint32 logo_h = 68;
    uint32 logo_x = w > logo_w + 24 ? w - logo_w - 24 : 8;
    uint32 logo_y = 24;
    draw_filled_rect(logo_x, logo_y, logo_w, logo_h, logo_bg);
    draw_rect(logo_x, logo_y, logo_w, logo_h, border);
    draw_text_scaled(logo_x + 12, logo_y + 12, "AutismOS", logo_fg, 2);
    draw_text(logo_x + 12, logo_y + 40, "Pixel desktop", logo_fg);
    graphics_reset_target();
}

static void native_draw_taskbar_surface(void) {
    uint32 w = g_native.screen_w;
    uint8 taskbar_bg = theme_color(THEME_BG_SECONDARY);
    uint8 taskbar_border = theme_color(THEME_BORDER_NORMAL);
    uint8 text_color = theme_color(THEME_FG_PRIMARY);
    uint8 start_bg = g_desktop.start_menu_open ?
                     theme_color(THEME_ACCENT_PRIMARY) :
                     theme_color(THEME_STATE_NORMAL);
    uint8 start_fg = theme_color(THEME_FG_PRIMARY);

    graphics_set_target(&g_native.taskbar, 0, 0);
    draw_filled_rect(0, 0, w, TASKBAR_HEIGHT, taskbar_bg);
    draw_line(0, 0, (sint32)w - 1, 0, taskbar_border);

    draw_filled_rect(8, 3, START_BUTTON_W, START_BUTTON_H, start_bg);
    draw_rect(8, 3, START_BUTTON_W, START_BUTTON_H, taskbar_border);
    draw_text(18, 7, "AutismOS", start_fg);

    sint32 x = 74;
    for (uint32 i = 0; i < g_desktop.window_count &&
                       x + TASKBAR_BUTTON_W < (sint32)w - 8; i++) {
        window_t* win = &g_desktop.windows[i];
        uint8 btn_bg = win->focused ?
                       theme_color(THEME_ACCENT_SECONDARY) :
                       theme_color(THEME_STATE_NORMAL);
        uint8 btn_fg = win->focused ?
                       theme_color(THEME_BG_PRIMARY) :
                       theme_color(THEME_FG_PRIMARY);
        draw_filled_rect((uint32)x, 2, TASKBAR_BUTTON_W, 15, btn_bg);
        draw_rect((uint32)x, 2, TASKBAR_BUTTON_W, 15, taskbar_border);
        draw_text((uint32)x + 4, 6, win->title, btn_fg);
        x += TASKBAR_BUTTON_W + TASKBAR_BUTTON_SPACING;
    }

    if (w > 70) {
        draw_text(w - 64, 7, "GUI shell", text_color);
    }
    graphics_reset_target();
}

static void native_draw_menu_surface(void) {
    uint8 menu_bg = theme_color(THEME_BG_TERTIARY);
    uint8 menu_border = theme_color(THEME_BORDER_NORMAL);
    uint8 header_bg = theme_color(THEME_ACCENT_PRIMARY);
    uint8 text_color = theme_color(THEME_FG_PRIMARY);

    graphics_set_target(&g_native.menu, 0, 0);
    draw_filled_rect(0, 0, START_MENU_W, START_MENU_H, menu_bg);
    draw_rect(0, 0, START_MENU_W, START_MENU_H, menu_border);
    draw_filled_rect(0, 0, START_MENU_W, 18, header_bg);
    draw_text(8, 6, "AutismOS", text_color);
    draw_text(12, 26, "Status: Online", text_color);
    draw_text(12, 44, "Mode: Protected (Ring 0)", theme_color(THEME_FG_SECONDARY));
    draw_text(12, 62, "Press ESC to close", theme_color(THEME_FG_SECONDARY));
    graphics_reset_target();
}

static void native_draw_vfs_surface(void) {
    native_clear_transparent(&g_native.vfs_overlay);
    graphics_set_target(&g_native.vfs_overlay, 0, 0);
    vfs_demo_draw_overlay();
    graphics_reset_target();
}

static void native_draw_usb_overlay_surface(void) {
    gfx_surface_t* s = &g_native.usb_overlay;
    native_clear_transparent(s);
    const char* text = usb_get_status_text();
    if (!text) return;
    gfx_color_t color = GFX_RGB(0x40, 0xFF, 0xE0);
    gfx_rect_t bounds = gfx_rect_make(0, 0, s->width, s->height);
    uint32 line = 0;
    const char* p = text;
    while (*p && line < 32) {
        char tmp[160];
        uint32 n = 0;
        while (*p && *p != '\n') {
            if (n + 1 < sizeof(tmp)) tmp[n++] = *p;
            p++;
        }
        tmp[n] = '\0';
        if (*p == '\n') p++;
        if (n > 0) {
            gfx_text_clipped(s, bounds, 0, (sint32)(line * 18u), tmp, color, 2);
        }
        line++;
    }
}

static const char* const g_cursor_pattern[CURSOR_H] = {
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

static void native_draw_cursor_surface(void) {
    gfx_surface_t* s = &g_native.cursor;
    memset(s->pixels, 0, (size_t)s->width * (size_t)s->height * sizeof(gfx_color_t));
    gfx_color_t white = GFX_COLOR_WHITE;
    gfx_color_t black = GFX_RGB(0, 0, 0);
    for (uint32 y = 0; y < CURSOR_H; y++) {
        for (uint32 x = 0; x < CURSOR_W; x++) {
            int solid = g_cursor_pattern[y][x] == 'X';
            if (solid) {
                s->pixels[y * s->stride + x] = white;
                continue;
            }
            int edge = 0;
            for (int dy = -1; dy <= 1 && !edge; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (dy == 0 && dx == 0) continue;
                    sint32 nx = (sint32)x + dx;
                    sint32 ny = (sint32)y + dy;
                    if (nx < 0 || ny < 0 ||
                        nx >= (sint32)CURSOR_W || ny >= (sint32)CURSOR_H) {
                        continue;
                    }
                    if (g_cursor_pattern[ny][nx] == 'X') {
                        edge = 1;
                        break;
                    }
                }
            }
            if (edge) {
                s->pixels[y * s->stride + x] = black;
            }
        }
    }
    gfx_surface_mark_all_dirty(s);
}

static void native_draw_pause_label_surface(void) {
    gfx_surface_t* s = &g_native.pause_label;
    native_clear_transparent(s);
    gfx_text(s, 8, 6, "Desktop paused", GFX_RGB(0xFF, 0xFF, 0x55), 3);
    gfx_surface_mark_all_dirty(s);
}

static void native_draw_window_surface(native_window_res_t* res, window_t* w) {
    gfx_surface_t* s = &res->surface;
    if (!s->pixels || !w) return;
    if (s->damage != &res->damage) {
        gfx_surface_attach_damage(s, &res->damage);
    }
    native_clear_transparent(s);
    graphics_set_target(s, (sint32)w->x, (sint32)w->y);
    desktop_draw_window_direct(w);
    graphics_reset_target();
}

static void native_release_surface(gfx_surface_t* s) {
    if (s && s->pixels) {
        gfx_surface_free(s);
    }
}

static void native_shell_fail(void) {
    graphics_reset_target();
    gfx_scene_t* scene = gfx_compositor_available() ? gfx_compositor_scene() : NULL;
    if (scene) {
        uint32 nodes[8] = {
            g_native.wallpaper_node, g_native.taskbar_node, g_native.menu_node,
            g_native.vfs_node, g_native.usb_node, g_native.pause_bg_node,
            g_native.pause_label_node, g_native.cursor_node
        };
        for (uint32 i = 0; i < 8; i++) {
            if (nodes[i] != 0) {
                (void)gfx_scene_remove(scene, nodes[i]);
            }
        }
        for (uint32 i = 0; i < MAX_WINDOWS; i++) {
            if (g_native.windows[i].node_id != 0) {
                (void)gfx_scene_remove(scene, g_native.windows[i].node_id);
            }
        }
    }
    native_release_surface(&g_native.wallpaper);
    native_release_surface(&g_native.taskbar);
    native_release_surface(&g_native.menu);
    native_release_surface(&g_native.vfs_overlay);
    native_release_surface(&g_native.usb_overlay);
    native_release_surface(&g_native.pause_label);
    native_release_surface(&g_native.cursor);
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        native_release_surface(&g_native.windows[i].surface);
    }
    memset(&g_native, 0, sizeof(g_native));
}

static int native_shell_init(void) {
    if (!gfx_compositor_available() || !gfx_display_available()) {
        return -1;
    }
    gfx_scene_t* scene = gfx_compositor_scene();
    gfx_surface_t* fb = gfx_display_backbuffer();
    if (!scene || !fb || fb->width == 0 || fb->height == 0) {
        return -1;
    }

    memset(&g_native, 0, sizeof(g_native));
    g_native.screen_w = fb->width;
    g_native.screen_h = fb->height;
    uint32 sw = g_native.screen_w;
    uint32 sh = g_native.screen_h;

    /* Base layer order: wallpaper, taskbar, menu, [windows], VFS, USB,
     * pause overlay, cursor.  Windows are restacked into index 3.. later. */
    if (native_layer_alloc(&g_native.wallpaper, &g_native.wallpaper_damage,
                           sw, sh) != 0) {
        goto fail;
    }
    native_draw_wallpaper_surface();
    g_native.wallpaper_node = gfx_scene_add_surface(scene, &g_native.wallpaper,
                                                    0, 0, 255, 1);
    if (g_native.wallpaper_node == 0) goto fail;

    if (native_layer_alloc(&g_native.taskbar, &g_native.taskbar_damage,
                           sw, TASKBAR_HEIGHT) != 0) {
        goto fail;
    }
    native_draw_taskbar_surface();
    g_native.taskbar_node = gfx_scene_add_surface(scene, &g_native.taskbar,
                                                 0, (sint32)sh - TASKBAR_HEIGHT,
                                                 255, 1);
    if (g_native.taskbar_node == 0) goto fail;

    if (native_layer_alloc(&g_native.menu, &g_native.menu_damage,
                           START_MENU_W, START_MENU_H) != 0) {
        goto fail;
    }
    native_draw_menu_surface();
    g_native.menu_node = gfx_scene_add_surface(scene, &g_native.menu,
                                               8,
                                               (sint32)sh - TASKBAR_HEIGHT - START_MENU_H,
                                               255, 0);
    if (g_native.menu_node == 0) goto fail;
    g_native.menu_visible = 0;

    if (native_layer_alloc(&g_native.vfs_overlay, &g_native.vfs_damage,
                           VFS_OVERLAY_W, VFS_OVERLAY_H) != 0) {
        goto fail;
    }
    native_draw_vfs_surface();
    g_native.vfs_node = gfx_scene_add_surface(scene, &g_native.vfs_overlay,
                                              0, 0, 255, 1);
    if (g_native.vfs_node == 0) goto fail;

    uint32 usb_w = sw > 16 ? sw - 16 : sw;
    uint32 usb_h = sh > 16 ? sh - 16 : sh;
    if (usb_h > 576) usb_h = 576;
    if (usb_w == 0) usb_w = 1;
    if (usb_h == 0) usb_h = 1;
    if (native_layer_alloc(&g_native.usb_overlay, &g_native.usb_damage,
                           usb_w, usb_h) != 0) {
        goto fail;
    }
    native_clear_transparent(&g_native.usb_overlay);
    g_native.usb_node = gfx_scene_add_surface(scene, &g_native.usb_overlay,
                                              8, 8, 255, 1);
    if (g_native.usb_node == 0) goto fail;

    g_native.pause_bg_node = gfx_scene_add_color(
        scene, gfx_rect_make(0, 0, sw, sh), GFX_COLOR_BLACK, 255, 0);
    if (g_native.pause_bg_node == 0) goto fail;

    const char* pause_text = "Desktop paused";
    uint32 pscale = 3;
    uint32 ptw = gfx_text_width(pause_text, pscale);
    uint32 pth = gfx_text_height(pscale);
    uint32 plw = ptw + 16;
    uint32 plh = pth + 12;
    if (native_layer_alloc(&g_native.pause_label, &g_native.pause_label_damage,
                           plw, plh) != 0) {
        goto fail;
    }
    native_draw_pause_label_surface();
    g_native.pause_label_node = gfx_scene_add_surface(
        scene, &g_native.pause_label,
        (sint32)((sw > plw ? sw - plw : 0u) / 2u),
        (sint32)((sh > plh ? sh - plh : 0u) / 2u),
        255, 0);
    if (g_native.pause_label_node == 0) goto fail;

    if (native_layer_alloc(&g_native.cursor, &g_native.cursor_damage,
                           CURSOR_W, CURSOR_H) != 0) {
        goto fail;
    }
    native_draw_cursor_surface();
    g_native.cursor_node = gfx_scene_add_surface(scene, &g_native.cursor,
                                                 g_desktop.mouse_x,
                                                 g_desktop.mouse_y, 255, 1);
    if (g_native.cursor_node == 0) goto fail;
    g_native.cursor_x = g_desktop.mouse_x;
    g_native.cursor_y = g_desktop.mouse_y;
    g_native.cursor_position_valid = 1;

    g_native.pause_generation = ux_pause_generation();
    g_native.usb_initialized = 0;
    g_native.usb_version = 0;
    g_native.taskbar_dirty = 0;
    g_native.active = 1;
    gfx_compositor_invalidate_all();
    return 0;

fail:
    native_shell_fail();
    return -1;
}

static void native_sync_windows(gfx_scene_t* scene) {
    /* Drop resources whose windows no longer exist. */
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        native_window_res_t* res = &g_native.windows[i];
        if (res->id == 0) continue;
        if (!desktop_find_window_by_id(res->id)) {
            if (res->node_id != 0) {
                (void)gfx_scene_remove(scene, res->node_id);
                res->node_id = 0;
            }
            native_release_surface(&res->surface);
            memset(res, 0, sizeof(*res));
        }
    }

    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        window_t* w = &g_desktop.windows[i];
        native_window_res_t* res = native_find_window_res(w->id);
        if (!res) {
            res = native_alloc_window_res(w->id);
            if (!res) continue;
            res->dirty = 1;
        }

        uint32 sw = w->width + g_chrome.shadow_size;
        uint32 sh = w->height + g_chrome.shadow_size;
        if (sw == 0 || sh == 0) continue;

        if (!res->surface_valid || res->surface.width != sw ||
            res->surface.height != sh) {
            gfx_surface_t ns;
            if (gfx_surface_alloc(&ns, sw, sh) == 0) {
                gfx_surface_attach_damage(&ns, &res->damage);
                native_release_surface(&res->surface);
                res->surface = ns;
                res->surface_valid = 1;
                res->dirty = 1;
                if (res->node_id != 0) {
                    (void)gfx_scene_resize(scene, res->node_id, sw, sh);
                }
            } else if (!res->surface_valid) {
                continue;
            }
        }

        if (res->node_id == 0) {
            res->node_id = gfx_scene_add_surface(scene, &res->surface,
                                                 (sint32)w->x, (sint32)w->y,
                                                 255, w->visible ? 1u : 0u);
            if (res->node_id == 0) continue;
        } else {
            gfx_scene_node_t* node = gfx_scene_find(scene, res->node_id);
            if (node) {
                if (node->x != (sint32)w->x || node->y != (sint32)w->y) {
                    (void)gfx_scene_move(scene, res->node_id,
                                         (sint32)w->x, (sint32)w->y);
                }
                uint8 vis = w->visible ? 1u : 0u;
                if (node->visible != vis) {
                    (void)gfx_scene_set_visible(scene, res->node_id, vis);
                }
                if (node->w != res->surface.width ||
                    node->h != res->surface.height) {
                    (void)gfx_scene_resize(scene, res->node_id,
                                           res->surface.width,
                                           res->surface.height);
                }
            }
        }

        uint8 need = res->dirty;
        if (res->cached_w != w->width || res->cached_h != w->height ||
            res->cached_focused != w->focused ||
            res->cached_border != w->border_color ||
            res->cached_title_color != w->title_color ||
            strncmp(res->cached_title, w->title, sizeof(res->cached_title)) != 0) {
            need = 1;
        }
        if (need) {
            native_draw_window_surface(res, w);
            res->cached_w = w->width;
            res->cached_h = w->height;
            res->cached_focused = w->focused;
            res->cached_border = w->border_color;
            res->cached_title_color = w->title_color;
            uint32 k = 0;
            while (k + 1 < sizeof(res->cached_title) && w->title[k]) {
                res->cached_title[k] = w->title[k];
                k++;
            }
            res->cached_title[k] = '\0';
            res->dirty = 0;
        }
    }

    /* Window nodes occupy scene indices 3..3+count-1 in window order. */
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        native_window_res_t* res = native_find_window_res(g_desktop.windows[i].id);
        if (!res || res->node_id == 0) continue;
        uint32 cur = scene->count;
        for (uint32 j = 0; j < scene->count; j++) {
            if (scene->nodes[j].id == res->node_id) {
                cur = j;
                break;
            }
        }
        uint32 target = NATIVE_WIN_BASE_INDEX + i;
        if (cur != target) {
            (void)gfx_scene_restack(scene, res->node_id, target);
        }
    }
}

static void desktop_native_reconcile(void) {
    if (!g_native.active) return;
    gfx_scene_t* scene = gfx_compositor_scene();
    if (!scene) return;

    g_desktop.mouse_x = input_get_mouse_x();
    g_desktop.mouse_y = input_get_mouse_y();

    if (g_native.taskbar_dirty) {
        native_draw_taskbar_surface();
        g_native.taskbar_dirty = 0;
    }

    uint8 want_menu = g_desktop.start_menu_open ? 1u : 0u;
    if (want_menu != g_native.menu_visible) {
        (void)gfx_scene_set_visible(scene, g_native.menu_node, want_menu);
        g_native.menu_visible = want_menu;
    }

    uint32 usb_ver = usb_get_status_version();
    if (!g_native.usb_initialized || usb_ver != g_native.usb_version) {
        native_draw_usb_overlay_surface();
        g_native.usb_version = usb_ver;
        g_native.usb_initialized = 1;
    }

    uint32 pgen = ux_pause_generation();
    if (pgen != g_native.pause_generation) {
        uint8 paused = ux_is_paused() ? 1u : 0u;
        (void)gfx_scene_set_visible(scene, g_native.pause_bg_node, paused);
        (void)gfx_scene_set_visible(scene, g_native.pause_label_node, paused);
        g_native.pause_generation = pgen;
    }

    native_sync_windows(scene);

    int mx = g_desktop.mouse_x;
    int my = g_desktop.mouse_y;
    if (!g_native.cursor_position_valid ||
        mx != g_native.cursor_x || my != g_native.cursor_y) {
        (void)gfx_scene_move(scene, g_native.cursor_node, mx, my);
        g_native.cursor_x = mx;
        g_native.cursor_y = my;
        g_native.cursor_position_valid = 1;
    }

    g_desktop.last_mouse_x = g_desktop.mouse_x;
    g_desktop.last_mouse_y = g_desktop.mouse_y;
    g_desktop.needs_redraw = 0;
}

// ============================================================================
// Desktop API
// ============================================================================

void desktop_init(void) {
    memset(&g_desktop, 0, sizeof(desktop_t));
    memset(&g_native, 0, sizeof(g_native));
    
    g_desktop.mouse_x = input_get_mouse_x();
    g_desktop.mouse_y = input_get_mouse_y();
    g_desktop.last_mouse_x = g_desktop.mouse_x;
    g_desktop.last_mouse_y = g_desktop.mouse_y;
    g_desktop.initialized = 1;
    g_desktop.needs_redraw = 1;

    if (native_shell_init() != 0) {
        graphics_reset_target();
    }
    
    input_add_listener("desktop", desktop_input_handler, NULL, 10);
}

void desktop_activate(void) {
    g_desktop_mode = 1;
}

uint8 is_desktop_mode(void) {
    return g_desktop_mode;
}

void desktop_set_dirty(void) {
    g_desktop.needs_redraw = 1;
}

const desktop_chrome_t* desktop_get_chrome(void) {
    return &g_chrome;
}

desktop_t* desktop_get_state(void) {
    return &g_desktop;
}

// ============================================================================
// Window Management
// ============================================================================

void desktop_move_window(window_t* w, sint32 x, sint32 y) {
    rect_t workspace;
    desktop_get_workspace_rect(&workspace);
    
    if (!w || (w->flags & WINDOW_FLAG_MAXIMIZED)) return;
    
    if (x < workspace.x) x = workspace.x;
    if (y < workspace.y) y = workspace.y;
    if (x + (sint32)w->width > workspace.width) x = workspace.width - (sint32)w->width;
    if (y + (sint32)g_chrome.titlebar_height > workspace.height) y = workspace.height - (sint32)g_chrome.titlebar_height;
    
    w->x = (uint32)x;
    w->y = (uint32)y;
}

void desktop_resize_window(window_t* w, uint32 width, uint32 height) {
    rect_t workspace;
    desktop_get_workspace_rect(&workspace);
    
    if (!w || (w->flags & WINDOW_FLAG_MAXIMIZED)) return;
    
    if (width < w->min_width) width = w->min_width;
    if (height < w->min_height) height = w->min_height;
    
    if ((sint32)(w->x + width) > workspace.width) width = (uint32)(workspace.width - (sint32)w->x);
    if ((sint32)(w->y + height) > workspace.height) height = (uint32)(workspace.height - (sint32)w->y);
    
    if (width < w->min_width) width = w->min_width;
    if (height < w->min_height) height = w->min_height;
    
    w->width = width;
    w->height = height;
}

void desktop_toggle_maximize(window_t* w) {
    rect_t workspace;
    desktop_get_workspace_rect(&workspace);
    
    if (!w) return;
    
    if (w->flags & WINDOW_FLAG_MAXIMIZED) {
        w->flags &= ~WINDOW_FLAG_MAXIMIZED;
        w->x = w->restore_x;
        w->y = w->restore_y;
        w->width = w->restore_width;
        w->height = w->restore_height;
    } else {
        w->restore_x = w->x;
        w->restore_y = w->y;
        w->restore_width = w->width;
        w->restore_height = w->height;
        w->flags |= WINDOW_FLAG_MAXIMIZED;
        w->x = 6;
        w->y = 6;
        w->width = (uint32)(workspace.width - 12);
        w->height = (uint32)(workspace.height - 12);
    }
    desktop_set_dirty();
}

void desktop_get_window_content_rect(const window_t* w, rect_t* rect) {
    if (!w || !rect) return;
    
    rect->x = (sint32)w->x + (sint32)g_chrome.content_padding;
    rect->y = (sint32)w->y + (sint32)g_chrome.titlebar_height + (sint32)g_chrome.content_padding;
    rect->width = (sint32)w->width - (sint32)(g_chrome.content_padding * 2);
    rect->height = (sint32)w->height - (sint32)g_chrome.titlebar_height - (sint32)(g_chrome.content_padding * 2);
}

desktop_hit_region_t desktop_hit_test_window(const window_t* w, sint32 x, sint32 y) {
    if (!w || !w->visible || !point_in_rect(x, y, (sint32)w->x, (sint32)w->y, (sint32)w->width, (sint32)w->height)) {
        return DESKTOP_HIT_NONE;
    }
    
    if (point_in_rect(x, y, (sint32)(w->x + w->width - g_chrome.close_button_size - 6), (sint32)(w->y + 3),
        (sint32)g_chrome.close_button_size, (sint32)g_chrome.close_button_size)) {
        return DESKTOP_HIT_CLOSE;
    }
    
    if (point_in_rect(x, y, (sint32)(w->x + w->width - g_chrome.close_button_size - 22), (sint32)(w->y + 3),
        (sint32)g_chrome.close_button_size, (sint32)g_chrome.close_button_size)) {
        return DESKTOP_HIT_MAXIMIZE;
    }
    
    if ((w->flags & WINDOW_FLAG_RESIZABLE) &&
        point_in_rect(x, y, (sint32)(w->x + w->width - g_chrome.resize_grip_size - 4), 
                     (sint32)(w->y + w->height - g_chrome.resize_grip_size - 4),
                     (sint32)(g_chrome.resize_grip_size + 4), (sint32)(g_chrome.resize_grip_size + 4))) {
        return DESKTOP_HIT_RESIZE;
    }
    
    if (point_in_rect(x, y, (sint32)w->x, (sint32)w->y, (sint32)w->width, (sint32)g_chrome.titlebar_height)) {
        return DESKTOP_HIT_TITLEBAR;
    }
    
    return DESKTOP_HIT_CLIENT;
}

window_t* desktop_create_window(const char* title, uint32 x, uint32 y, uint32 w, uint32 h) {
    if (g_desktop.window_count >= MAX_WINDOWS) return NULL;
    
    window_t* win = &g_desktop.windows[g_desktop.window_count++];
    memset(win, 0, sizeof(window_t));
    
    win->id = next_window_id++;
    win->x = x;
    win->y = y;
    win->width = w;
    win->height = h;
    win->visible = 1;
    win->focused = 0;
    win->flags = WINDOW_FLAG_VISIBLE | WINDOW_FLAG_DRAGGABLE | WINDOW_FLAG_RESIZABLE;
    win->min_width = WINDOW_MIN_WIDTH;
    win->min_height = WINDOW_MIN_HEIGHT;
    win->border_color = theme_color(THEME_ACCENT_PRIMARY);
    win->title_color = theme_color(THEME_FG_PRIMARY);
    
    if (title) {
        strncpy(win->title, title, sizeof(win->title) - 1);
    }
    
    desktop_resize_window(win, w, h);
    desktop_focus_window(win->id);
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
    return win;
}

void desktop_close_window(uint32 window_id) {
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        if (g_desktop.windows[i].id == window_id) {
            for (uint32 j = i; j + 1 < g_desktop.window_count; j++) {
                g_desktop.windows[j] = g_desktop.windows[j + 1];
            }
            g_desktop.window_count--;
            break;
        }
    }
    
    if (g_desktop.active_window == window_id) {
        g_desktop.active_window = 0;
        g_desktop.active_hit = DESKTOP_HIT_NONE;
    }
    
    g_desktop.focused_window = 0;
    if (g_desktop.window_count > 0) {
        desktop_focus_window(g_desktop.windows[g_desktop.window_count - 1].id);
    }
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
}

void desktop_focus_window(uint32 window_id) {
    uint32 found_index = MAX_WINDOWS;
    
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        if (g_desktop.windows[i].id == window_id) {
            found_index = i;
            break;
        }
    }
    
    if (found_index == MAX_WINDOWS) return;
    
    desktop_bring_to_front(found_index);
    
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        window_t* win = &g_desktop.windows[i];
        win->focused = (i == g_desktop.window_count - 1);
        win->border_color = win->focused ? 
                           theme_color(THEME_BORDER_FOCUSED) : 
                           theme_color(THEME_BORDER_NORMAL);
        if (win->focused) {
            g_desktop.focused_window = win->id;
        }
    }
    
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
}

window_t* desktop_get_focused(void) {
    return desktop_find_window_by_id(g_desktop.focused_window);
}

// ============================================================================
// Drawing
// ============================================================================

void desktop_draw_window(window_t* w) {
    if (!w) return;
    if (g_native.active) {
        desktop_mark_window_dirty(w);
        return;
    }
    desktop_draw_window_direct(w);
}

void desktop_draw_mouse_direct(void) {
    desktop_set_dirty();
}

void desktop_draw(void) {
    if (!g_desktop.initialized) return;

    if (g_native.active) {
        desktop_native_reconcile();
        return;
    }

    if (!g_desktop.needs_redraw) return;
    
    g_desktop.needs_redraw = 0;
    
    g_desktop.mouse_x = input_get_mouse_x();
    g_desktop.mouse_y = input_get_mouse_y();
    
    graphics_reset_target();
    desktop_draw_wallpaper();
    desktop_draw_taskbar();
    desktop_draw_menu();
    
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        desktop_draw_window_direct(&g_desktop.windows[i]);
    }

    vfs_demo_draw_overlay();

    draw_cursor((uint32)g_desktop.mouse_x, (uint32)g_desktop.mouse_y, 1);
    graphics_present();
    
    g_desktop.last_mouse_x = g_desktop.mouse_x;
    g_desktop.last_mouse_y = g_desktop.mouse_y;
}

// ============================================================================
// Legacy Functions (kept for compatibility)
// ============================================================================

void desktop_update_mouse(int dx, int dy, uint8 buttons) {
    (void)dx;
    (void)dy;
    (void)buttons;
}

void desktop_handle_mouse(int x, int y, uint8 buttons) {
    (void)x;
    (void)y;
    (void)buttons;
}

void desktop_handle_key(char key) {
    if (g_desktop.start_menu_open) {
        if (key == 27) {
            g_desktop.start_menu_open = 0;
            desktop_mark_taskbar_dirty();
            return;
        }
    }
    
    if (key == (char)0x80 || key == 27) {
        desktop_toggle_launcher();
        return;
    }
    
    if (key == (char)0x88 || key == '\t') {
        desktop_cycle_focus();
        desktop_set_dirty();
        return;
    }
    
    if (key == (char)0x81) {
        desktop_close_focused();
        return;
    }
    
    window_t* focused = desktop_get_focused();
    if (focused && focused->handle_key) {
        focused->handle_key(focused, key);
        desktop_mark_window_dirty(focused);
    }
}
