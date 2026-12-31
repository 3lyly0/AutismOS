#include "graphics.h"
#include "string.h"
#include "video.h"
#include "desktop.h"
#include "input_manager.h"
#include "keyboard.h"
#include "vfs.h"
#include "gfx.h"
#include "gfx_theme.h"
#include "gfx_widget.h"
#include "gfx_compositor.h"
#include "gfx_display.h"
#include "gfx_pointer.h"
#include "ux.h"
#include "xhci.h"

/*
 * Desktop Shell - AutismOS
 *
 * Phase 5.5: the shell is rendered entirely on the native 32bpp retained
 * surfaces with the gfx theme/layout metrics and widget/event toolkit.  Input
 * callbacks only record pending input and state flags; the main loop drains
 * input, updates widget state, redraws retained surfaces and lets the
 * compositor present damaged rectangles.  There is no legacy 8-bit drawing
 * path in the desktop shell.
 */

#define NATIVE_WIN_BASE_INDEX 3u
#define VFS_OVERLAY_MAX_LINES 6u
#define VFS_OVERLAY_MIN_W 120u

/* Semantic pointer targets are encoded as (kind << 24) | value so the
 * pointer state machine can log/hold a stable target while the desktop maps
 * it back to widget trees, window chrome, or client areas. */
#define PTR_TARGET_KIND_SHIFT 24u
#define PTR_TARGET_KIND_MASK  0xFF000000u
#define PTR_TARGET_VALUE_MASK 0x00FFFFFFu

#define PTR_TARGET_NONE             0u
#define PTR_TARGET_WALLPAPER        1u
#define PTR_TARGET_TASKBAR_WIDGET   2u
#define PTR_TARGET_MENU_WIDGET      3u
#define PTR_TARGET_MENU_MODAL       4u
#define PTR_TARGET_WINDOW_CLIENT    5u
#define PTR_TARGET_WINDOW_TITLEBAR  6u
#define PTR_TARGET_WINDOW_CLOSE     7u
#define PTR_TARGET_WINDOW_MAXIMIZE  8u
#define PTR_TARGET_WINDOW_RESIZE    9u

#define ID_WALLPAPER_PANEL     1u
#define ID_WALLPAPER_TITLE     2u
#define ID_WALLPAPER_SUB       3u
#define ID_TASKBAR_PANEL       10u
#define ID_TASKBAR_START       11u
#define ID_TASKBAR_STATUS      12u
#define ID_TASKBAR_BUTTON_BASE 20u
#define ID_MENU_PANEL          40u
#define ID_MENU_STATUS         41u
#define ID_MENU_MODE           42u
#define ID_MENU_HINT           43u
#define ID_VFS_PANEL           60u
#define ID_VFS_LABEL_BASE      61u
#define ID_PAUSE_LABEL         80u
#define ID_WINDOW_CONTROLS     100u

#define DESKTOP_EVENT_QUEUE 32u
#define DESKTOP_KEY_QUEUE   16u

// ============================================================================
// Desktop State
// ============================================================================

static desktop_chrome_t g_chrome = {
    24, /* titlebar_height */
    1,  /* border_thickness */
    4,  /* shadow_size */
    14, /* close_button_size */
    12, /* resize_grip_size */
    8   /* content_padding */
};

static desktop_t g_desktop;
static uint32 next_window_id = 1;
static volatile uint8 g_desktop_mode = 0;
static volatile uint8 g_theme_cycle_pending = 0;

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
    uint8 cached_maximized;
    uint32 cached_theme;
    char cached_title[32];
    gfx_window_controls_t controls;
    gfx_widget_tree_t controls_tree;
} native_window_res_t;

static struct {
    uint8 active;
    uint32 screen_w;
    uint32 screen_h;
    gfx_layout_t layout;
    uint8 taskbar_dirty;
    uint8 wallpaper_dirty;
    uint8 menu_dirty;
    uint8 vfs_dirty;
    uint8 pause_dirty;
    uint8 menu_visible;
    uint8 usb_initialized;
    uint32 usb_version;
    uint32 pause_generation;
    uint32 taskbar_button_ids[MAX_WINDOWS];
    gfx_cursor_sprite_t cursor_sprite;

    gfx_surface_t wallpaper;
    gfx_damage_t wallpaper_damage;
    uint32 wallpaper_node;
    gfx_panel_t wallpaper_panel;
    gfx_label_t wallpaper_title;
    gfx_label_t wallpaper_sub;
    gfx_widget_tree_t wallpaper_tree;

    gfx_surface_t taskbar;
    gfx_damage_t taskbar_damage;
    uint32 taskbar_node;
    gfx_panel_t taskbar_panel;
    gfx_button_t taskbar_start;
    gfx_button_t taskbar_buttons[MAX_WINDOWS];
    gfx_label_t taskbar_status;
    gfx_widget_tree_t taskbar_tree;

    gfx_surface_t menu;
    gfx_damage_t menu_damage;
    uint32 menu_node;
    gfx_panel_t menu_panel;
    gfx_label_t menu_status;
    gfx_label_t menu_mode;
    gfx_label_t menu_hint;
    gfx_widget_tree_t menu_tree;

    gfx_surface_t vfs_overlay;
    gfx_damage_t vfs_damage;
    uint32 vfs_node;
    gfx_panel_t vfs_panel;
    gfx_label_t vfs_labels[VFS_OVERLAY_MAX_LINES];
    gfx_widget_tree_t vfs_tree;

    gfx_surface_t usb_overlay;
    gfx_damage_t usb_damage;
    uint32 usb_node;

    uint32 pause_bg_node;
    gfx_surface_t pause_label;
    gfx_damage_t pause_label_damage;
    uint32 pause_label_node;
    gfx_label_t pause_widget;
    gfx_widget_tree_t pause_tree;

    native_window_res_t windows[MAX_WINDOWS];
} g_native;

/* Pending desktop input.  Producers run in IRQ context and only enqueue;
 * desktop_native_reconcile() drains these in main-loop context. */
static input_event_t g_pending_events[DESKTOP_EVENT_QUEUE];
static volatile uint16 g_pending_event_head = 0;
static volatile uint16 g_pending_event_tail = 0;
static char g_pending_keys[DESKTOP_KEY_QUEUE];
static volatile uint16 g_pending_key_head = 0;
static volatile uint16 g_pending_key_tail = 0;

// ============================================================================
// Forward Declarations (only for static functions)
// ============================================================================

static void desktop_cycle_focus(void);
static void desktop_close_focused(void);
static void desktop_toggle_launcher(void);
static void desktop_bring_to_front(uint32 index);
static void desktop_handle_key_impl(char key);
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
static sint32 native_display_margin(void);
static void native_recompute_layout(void);
static void native_init_widgets(void);
static void native_layout_all_widgets(void);
static void native_layout_window_controls(native_window_res_t* res, window_t* w);
static void native_draw_wallpaper_surface(void);
static void native_draw_taskbar_surface(void);
static void native_draw_menu_surface(void);
static void native_draw_vfs_surface(void);
static void native_draw_usb_overlay_surface(void);
static void native_draw_pause_label_surface(void);
static void native_draw_window_surface(native_window_res_t* res, window_t* w);
static void native_cursor_build(void);
static uint32 native_pointer_hit_test(sint32 x, sint32 y, void* user_data);
static void native_pointer_dispatch(const gfx_pointer_event_t* event,
                                    void* user_data);

// ============================================================================
// Helper Functions
// ============================================================================

static int point_in_rect(sint32 x, sint32 y, sint32 rx, sint32 ry, sint32 rw, sint32 rh) {
    return rw > 0 && rh > 0 && x >= rx && x < (rx + rw) && y >= ry && y < (ry + rh);
}

static window_t* desktop_find_window_by_id(uint32 window_id) {
    if (window_id == 0) return NULL;
    for (uint32 i = 0; i < g_desktop.window_count; i++) {
        if (g_desktop.windows[i].id == window_id) {
            return &g_desktop.windows[i];
        }
    }
    return NULL;
}

static uint32 desktop_screen_width(void) {
    if (g_native.screen_w != 0) {
        return g_native.screen_w;
    }
    if (gfx_display_available()) {
        uint32 w = gfx_display_width();
        if (w != 0) return w;
    }
    return 640u;
}

static uint32 desktop_screen_height(void) {
    if (g_native.screen_h != 0) {
        return g_native.screen_h;
    }
    if (gfx_display_available()) {
        uint32 h = gfx_display_height();
        if (h != 0) return h;
    }
    return 480u;
}

static uint32 desktop_taskbar_height(void) {
    return g_native.layout.taskbar_height ? g_native.layout.taskbar_height : 30u;
}

static void desktop_get_workspace_rect(rect_t* rect) {
    if (!rect) return;
    rect->x = 0;
    rect->y = 0;
    rect->width = (sint32)desktop_screen_width();
    rect->height = (sint32)desktop_screen_height() - (sint32)desktop_taskbar_height();
    if (rect->height < 0) rect->height = 0;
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
// Theme, Layout and Widget Trees
// ============================================================================

static void native_recompute_layout(void) {
    uint32 sw = desktop_screen_width();
    uint32 sh = desktop_screen_height();
    gfx_theme_layout(sw, sh, &g_native.layout);
    gfx_layout_t* L = &g_native.layout;
    if (L->taskbar_height == 0) L->taskbar_height = 30u;
    if (L->padding == 0) L->padding = 8u;
    if (L->padding_small == 0) L->padding_small = 4u;
    if (L->padding_large == 0) L->padding_large = 12u;
    if (L->line_height == 0) L->line_height = 12u;
    if (L->font_scale == 0) L->font_scale = 1u;
    if (L->controls_gap == 0) L->controls_gap = 4u;
    if (L->start_button_w == 0) L->start_button_w = 80u;
    if (L->start_button_h == 0) L->start_button_h = 22u;
    if (L->start_menu_w == 0) L->start_menu_w = 228u;
    if (L->start_menu_h == 0) L->start_menu_h = 98u;
    if (L->taskbar_button_w == 0) L->taskbar_button_w = 128u;
    if (L->taskbar_button_spacing == 0) L->taskbar_button_spacing = 6u;
    if (L->menu_item_height == 0) L->menu_item_height = L->list_row_height;
    if (L->menu_item_height == 0) L->menu_item_height = 22u;

    g_chrome.titlebar_height = L->titlebar_height ? L->titlebar_height : 24u;
    g_chrome.border_thickness = L->border ? L->border : 1u;
    g_chrome.shadow_size = L->shadow_size ? L->shadow_size : 4u;
    g_chrome.close_button_size = L->close_button_size ? L->close_button_size : 14u;
    g_chrome.resize_grip_size = L->resize_grip_size ? L->resize_grip_size : 12u;
    g_chrome.content_padding = L->content_padding ? L->content_padding : 8u;
}

static uint32 native_vfs_status_role(uint8 status) {
    if (status == 1u) return GFX_TEXT_ROLE_SUCCESS;
    if (status == 2u) return GFX_TEXT_ROLE_ERROR;
    if (status == 3u) return GFX_TEXT_ROLE_WARNING;
    return GFX_TEXT_ROLE_TEXT;
}

static void native_vfs_measure(uint32* out_w, uint32* out_h) {
    const gfx_layout_t* L = &g_native.layout;
    uint32 lines = vfs_demo_get_line_count();
    if (lines > VFS_OVERLAY_MAX_LINES) lines = VFS_OVERLAY_MAX_LINES;
    uint32 scale = L->font_scale ? L->font_scale : 1u;
    uint32 max_w = 0;
    for (uint32 i = 0; i < lines; i++) {
        const char* line = vfs_demo_get_line(i);
        uint32 tw = line ? gfx_text_width(line, scale) : 0u;
        if (tw > max_w) max_w = tw;
    }
    uint32 pad = L->padding ? L->padding : 8u;
    uint32 lh = L->line_height ? L->line_height : 12u;
    uint32 w = max_w + pad * 2u;
    if (w < VFS_OVERLAY_MIN_W) w = VFS_OVERLAY_MIN_W;
    if (w == 0) w = 1u;
    uint32 h = lines ? lines * lh + pad * 2u : 1u;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

static uint32 native_pause_scale(void) {
    uint32 fs = g_native.layout.font_scale ? g_native.layout.font_scale : 1u;
    return fs * 3u;
}

static void native_pause_measure(uint32* out_w, uint32* out_h) {
    const gfx_layout_t* L = &g_native.layout;
    const char* text = "Desktop paused";
    uint32 scale = native_pause_scale();
    uint32 tw = gfx_text_width(text, scale);
    uint32 th = gfx_text_height(scale);
    uint32 pl = L->padding_large ? L->padding_large : 12u;
    uint32 p = L->padding ? L->padding : 8u;
    if (out_w) *out_w = tw + pl * 2u;
    if (out_h) *out_h = th + p * 2u;
}

static void native_window_control_action(gfx_widget_t* widget, uint32 action,
                                         void* user_data) {
    (void)widget;
    native_window_res_t* res = (native_window_res_t*)user_data;
    if (!res) return;
    window_t* w = desktop_find_window_by_id(res->id);
    if (!w) return;
    if (action == GFX_WINDOW_CONTROL_CLOSE) {
        desktop_close_window(res->id);
    } else if (action == GFX_WINDOW_CONTROL_MAXIMIZE) {
        desktop_toggle_maximize(w);
    }
}

static void native_taskbar_start_activate(gfx_widget_t* widget, void* user_data) {
    (void)widget;
    (void)user_data;
    desktop_toggle_launcher();
}

static void native_taskbar_window_activate(gfx_widget_t* widget, void* user_data) {
    (void)user_data;
    if (!widget) return;
    if (widget->id < ID_TASKBAR_BUTTON_BASE) return;
    uint32 slot = widget->id - ID_TASKBAR_BUTTON_BASE;
    if (slot >= MAX_WINDOWS) return;
    uint32 window_id = g_native.taskbar_button_ids[slot];
    if (window_id != 0) {
        desktop_focus_window(window_id);
    }
}

static void native_layout_wallpaper_tree(void) {
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 sw = g_native.screen_w ? g_native.screen_w : desktop_screen_width();
    uint32 scale = L->font_scale ? L->font_scale : 1u;
    uint32 title_scale = scale * 2u;
    uint32 pad_l = L->padding_large ? L->padding_large : 12u;
    uint32 gap = L->padding_small ? L->padding_small : 4u;
    uint32 margin = L->display_margin ? L->display_margin : 8u;
    const char* title = "AutismOS";
    const char* sub = "Pixel desktop";
    uint32 title_w = gfx_text_width(title, title_scale);
    uint32 sub_w = gfx_text_width(sub, scale);
    uint32 logo_w = (title_w > sub_w ? title_w : sub_w) + pad_l * 2u;
    uint32 title_h = gfx_text_height(title_scale);
    uint32 sub_h = gfx_text_height(scale);
    uint32 logo_h = title_h + sub_h + gap + pad_l * 2u;
    if (logo_w > sw) logo_w = sw;
    uint32 edge = margin * 3u;
    sint32 logo_x;
    if (sw > logo_w + edge * 2u) {
        logo_x = (sint32)(sw - logo_w - edge);
    } else {
        logo_x = (sint32)edge;
    }
    sint32 logo_y = (sint32)edge;

    gfx_label_set_text(&g_native.wallpaper_title, title);
    gfx_label_set_text(&g_native.wallpaper_sub, sub);
    g_native.wallpaper_title.scale = title_scale;
    g_native.wallpaper_sub.scale = scale;
    gfx_widget_set_bounds(&g_native.wallpaper_title.base,
                          gfx_rect_make((sint32)pad_l, (sint32)pad_l,
                                        logo_w > pad_l * 2u ? logo_w - pad_l * 2u : 0u,
                                        title_h));
    gfx_widget_set_bounds(&g_native.wallpaper_sub.base,
                          gfx_rect_make((sint32)pad_l,
                                        (sint32)(pad_l + title_h + gap),
                                        logo_w > pad_l * 2u ? logo_w - pad_l * 2u : 0u,
                                        sub_h));
    gfx_widget_tree_relayout(&g_native.wallpaper_tree,
                             gfx_rect_make(logo_x, logo_y, logo_w, logo_h),
                             theme, L);
}

static void native_layout_taskbar_tree(void) {
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 sw = g_native.screen_w ? g_native.screen_w : desktop_screen_width();
    uint32 th = desktop_taskbar_height();
    uint32 pad = L->padding ? L->padding : 8u;
    uint32 start_w = L->start_button_w ? L->start_button_w : 80u;
    uint32 start_h = L->start_button_h ? L->start_button_h : 22u;
    if (start_h > th) start_h = th;
    uint32 start_y = th > start_h ? (th - start_h) / 2u : 0u;
    uint32 scale = L->font_scale ? L->font_scale : 1u;
    uint32 status_w = gfx_text_width("GUI shell", scale) + pad * 2u;
    uint32 status_x = sw > status_w + pad ? sw - status_w - pad : 0u;

    gfx_widget_set_bounds(&g_native.taskbar_start.base,
                          gfx_rect_make((sint32)pad, (sint32)start_y,
                                        start_w, start_h));
    gfx_widget_set_state_flag(&g_native.taskbar_start.base,
                              GFX_WIDGET_STATE_SELECTED,
                              g_desktop.start_menu_open ? 1u : 0u);
    gfx_widget_set_visible(&g_native.taskbar_start.base, 1u);

    gfx_widget_set_bounds(&g_native.taskbar_status.base,
                          gfx_rect_make((sint32)status_x, 0,
                                        status_w, th));
    gfx_widget_set_visible(&g_native.taskbar_status.base, 1u);

    uint32 spacing = L->taskbar_button_spacing ? L->taskbar_button_spacing : 6u;
    uint32 bw = L->taskbar_button_w ? L->taskbar_button_w : 128u;
    uint32 x = pad + start_w + spacing;
    uint32 right = status_x > spacing ? status_x - spacing : 0u;
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        gfx_button_t* btn = &g_native.taskbar_buttons[i];
        if (i < g_desktop.window_count && bw > 0 && x + bw <= right) {
            window_t* win = &g_desktop.windows[i];
            gfx_button_set_text(btn, win->title);
            gfx_widget_set_bounds(&btn->base,
                                  gfx_rect_make((sint32)x, (sint32)start_y,
                                                bw, start_h));
            gfx_widget_set_visible(&btn->base, 1u);
            gfx_widget_set_state_flag(&btn->base, GFX_WIDGET_STATE_SELECTED,
                                      win->focused ? 1u : 0u);
            g_native.taskbar_button_ids[i] = win->id;
            x += bw + spacing;
        } else {
            gfx_button_set_text(btn, "");
            gfx_widget_set_bounds(&btn->base, gfx_rect_make(0, 0, 0, 0));
            gfx_widget_set_visible(&btn->base, 0u);
            gfx_widget_set_state_flag(&btn->base, GFX_WIDGET_STATE_SELECTED, 0u);
            g_native.taskbar_button_ids[i] = 0;
        }
    }
    gfx_widget_tree_relayout(&g_native.taskbar_tree,
                             gfx_rect_make(0, 0, sw, th), theme, L);
}

static void native_layout_menu_tree(void) {
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 mw = L->start_menu_w ? L->start_menu_w : 228u;
    uint32 mh = L->start_menu_h ? L->start_menu_h : 98u;
    uint32 pad_x = L->padding_large ? L->padding_large : 12u;
    uint32 pad_y = L->padding_small ? L->padding_small : 4u;
    uint32 row_h = L->menu_item_height ? L->menu_item_height : 22u;
    uint32 title_h = L->titlebar_height ? L->titlebar_height : 24u;
    uint32 cw = mw > pad_x * 2u ? mw - pad_x * 2u : 0u;
    uint32 y = title_h + pad_y;
    gfx_widget_set_bounds(&g_native.menu_status.base,
                          gfx_rect_make((sint32)pad_x, (sint32)y, cw, row_h));
    y += row_h;
    gfx_widget_set_bounds(&g_native.menu_mode.base,
                          gfx_rect_make((sint32)pad_x, (sint32)y, cw, row_h));
    y += row_h;
    gfx_widget_set_bounds(&g_native.menu_hint.base,
                          gfx_rect_make((sint32)pad_x, (sint32)y, cw, row_h));
    gfx_widget_tree_relayout(&g_native.menu_tree,
                             gfx_rect_make(0, 0, mw, mh), theme, L);
}

static void native_layout_vfs_tree(void) {
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 lines = vfs_demo_get_line_count();
    if (lines > VFS_OVERLAY_MAX_LINES) lines = VFS_OVERLAY_MAX_LINES;
    uint32 vw = 1u, vh = 1u;
    native_vfs_measure(&vw, &vh);
    if (g_native.vfs_overlay.width != 0 && g_native.vfs_overlay.height != 0) {
        vw = g_native.vfs_overlay.width;
        vh = g_native.vfs_overlay.height;
    }
    uint32 pad = L->padding ? L->padding : 8u;
    uint32 lh = L->line_height ? L->line_height : 12u;
    uint32 cw = vw > pad * 2u ? vw - pad * 2u : 0u;
    for (uint32 i = 0; i < VFS_OVERLAY_MAX_LINES; i++) {
        gfx_label_t* label = &g_native.vfs_labels[i];
        if (i < lines) {
            gfx_label_set_text(label, vfs_demo_get_line(i));
            gfx_label_set_color_role(label,
                                     i == 0 ? native_vfs_status_role(vfs_demo_get_status())
                                            : GFX_TEXT_ROLE_TEXT);
            gfx_widget_set_bounds(&label->base,
                                  gfx_rect_make((sint32)pad,
                                                (sint32)(pad + i * lh),
                                                cw, lh));
            gfx_widget_set_visible(&label->base, 1u);
        } else {
            gfx_label_set_text(label, "");
            gfx_widget_set_visible(&label->base, 0u);
            gfx_widget_set_bounds(&label->base, gfx_rect_make(0, 0, 0, 0));
        }
    }
    gfx_widget_tree_relayout(&g_native.vfs_tree,
                             gfx_rect_make(0, 0, vw, vh), theme, L);
}

static void native_layout_pause_tree(void) {
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 pw = 1u, ph = 1u;
    native_pause_measure(&pw, &ph);
    if (g_native.pause_label.width != 0 && g_native.pause_label.height != 0) {
        pw = g_native.pause_label.width;
        ph = g_native.pause_label.height;
    }
    g_native.pause_widget.scale = native_pause_scale();
    gfx_label_set_align(&g_native.pause_widget,
                         GFX_ALIGN_CENTER, GFX_VALIGN_MIDDLE);
    gfx_widget_tree_relayout(&g_native.pause_tree,
                             gfx_rect_make(0, 0, pw, ph), theme, L);
}

static void native_layout_all_widgets(void) {
    native_layout_wallpaper_tree();
    native_layout_taskbar_tree();
    native_layout_menu_tree();
    native_layout_vfs_tree();
    native_layout_pause_tree();
}

static void native_init_widgets(void) {
    const gfx_theme_t* theme = gfx_theme_get();

    gfx_panel_init(&g_native.wallpaper_panel, ID_WALLPAPER_PANEL, NULL);
    g_native.wallpaper_panel.fill = 1;
    g_native.wallpaper_panel.border = 1;
    g_native.wallpaper_panel.titlebar = 0;
    gfx_label_init(&g_native.wallpaper_title, ID_WALLPAPER_TITLE,
                   "AutismOS", GFX_TEXT_ROLE_TEXT);
    gfx_label_init(&g_native.wallpaper_sub, ID_WALLPAPER_SUB,
                   "Pixel desktop", GFX_TEXT_ROLE_MUTED);
    gfx_label_set_align(&g_native.wallpaper_title,
                        GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    gfx_label_set_align(&g_native.wallpaper_sub,
                        GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    (void)gfx_widget_add_child(&g_native.wallpaper_panel.base,
                               &g_native.wallpaper_title.base);
    (void)gfx_widget_add_child(&g_native.wallpaper_panel.base,
                               &g_native.wallpaper_sub.base);
    gfx_widget_tree_init(&g_native.wallpaper_tree,
                         &g_native.wallpaper_panel.base,
                         &g_native.wallpaper);

    gfx_panel_init(&g_native.taskbar_panel, ID_TASKBAR_PANEL, NULL);
    g_native.taskbar_panel.fill = 1;
    g_native.taskbar_panel.border = 1;
    g_native.taskbar_panel.titlebar = 0;
    gfx_button_init(&g_native.taskbar_start, ID_TASKBAR_START, "AutismOS",
                    native_taskbar_start_activate, NULL);
    (void)gfx_widget_add_child(&g_native.taskbar_panel.base,
                               &g_native.taskbar_start.base);
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        gfx_button_init(&g_native.taskbar_buttons[i],
                        ID_TASKBAR_BUTTON_BASE + i, "",
                        native_taskbar_window_activate, NULL);
        gfx_widget_set_visible(&g_native.taskbar_buttons[i].base, 0u);
        (void)gfx_widget_add_child(&g_native.taskbar_panel.base,
                                   &g_native.taskbar_buttons[i].base);
    }
    gfx_label_init(&g_native.taskbar_status, ID_TASKBAR_STATUS,
                   "GUI shell", GFX_TEXT_ROLE_TEXT);
    gfx_label_set_align(&g_native.taskbar_status,
                        GFX_ALIGN_RIGHT, GFX_VALIGN_MIDDLE);
    (void)gfx_widget_add_child(&g_native.taskbar_panel.base,
                               &g_native.taskbar_status.base);
    gfx_widget_tree_init(&g_native.taskbar_tree,
                         &g_native.taskbar_panel.base,
                         &g_native.taskbar);

    gfx_panel_init(&g_native.menu_panel, ID_MENU_PANEL, "AutismOS");
    g_native.menu_panel.fill = 1;
    g_native.menu_panel.border = 1;
    g_native.menu_panel.titlebar = 1;
    gfx_label_init(&g_native.menu_status, ID_MENU_STATUS,
                   "Status: Online", GFX_TEXT_ROLE_TEXT);
    gfx_label_init(&g_native.menu_mode, ID_MENU_MODE,
                   "Mode: Protected (Ring 0)", GFX_TEXT_ROLE_MUTED);
    gfx_label_init(&g_native.menu_hint, ID_MENU_HINT,
                   "Press ESC to close", GFX_TEXT_ROLE_MUTED);
    gfx_label_set_align(&g_native.menu_status,
                        GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    gfx_label_set_align(&g_native.menu_mode,
                        GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    gfx_label_set_align(&g_native.menu_hint,
                        GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    (void)gfx_widget_add_child(&g_native.menu_panel.base,
                               &g_native.menu_status.base);
    (void)gfx_widget_add_child(&g_native.menu_panel.base,
                               &g_native.menu_mode.base);
    (void)gfx_widget_add_child(&g_native.menu_panel.base,
                               &g_native.menu_hint.base);
    gfx_widget_tree_init(&g_native.menu_tree,
                         &g_native.menu_panel.base,
                         &g_native.menu);

    gfx_panel_init(&g_native.vfs_panel, ID_VFS_PANEL, NULL);
    g_native.vfs_panel.fill = 1;
    g_native.vfs_panel.border = 1;
    g_native.vfs_panel.titlebar = 0;
    for (uint32 i = 0; i < VFS_OVERLAY_MAX_LINES; i++) {
        gfx_label_init(&g_native.vfs_labels[i],
                       ID_VFS_LABEL_BASE + i, "", GFX_TEXT_ROLE_TEXT);
        gfx_label_set_align(&g_native.vfs_labels[i],
                            GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
        (void)gfx_widget_add_child(&g_native.vfs_panel.base,
                                   &g_native.vfs_labels[i].base);
    }
    gfx_widget_tree_init(&g_native.vfs_tree,
                         &g_native.vfs_panel.base,
                         &g_native.vfs_overlay);

    gfx_label_init(&g_native.pause_widget, ID_PAUSE_LABEL,
                   "Desktop paused", GFX_TEXT_ROLE_WARNING);
    gfx_label_set_align(&g_native.pause_widget,
                        GFX_ALIGN_CENTER, GFX_VALIGN_MIDDLE);
    gfx_widget_tree_init(&g_native.pause_tree,
                         &g_native.pause_widget.base,
                         &g_native.pause_label);
    (void)theme;
}
// ============================================================================
// Retained Surface Rendering
// ============================================================================

static void native_clear_transparent(gfx_surface_t* s) {
    if (!s || !s->pixels) return;
    memset(s->pixels, 0, (size_t)s->width * (size_t)s->height * sizeof(gfx_color_t));
    gfx_surface_reset_clip(s);
    gfx_surface_mark_all_dirty(s);
}

static void native_draw_wallpaper_surface(void) {
    gfx_surface_t* s = &g_native.wallpaper;
    if (!s->pixels) return;
    native_layout_wallpaper_tree();
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 w = s->width;
    uint32 h = s->height;
    gfx_surface_reset_clip(s);

    uint32 band1 = (h * 42u) / 100u;
    uint32 band2 = (h * 62u) / 100u;
    if (band1 > h) band1 = h;
    if (band2 > h) band2 = h;
    if (band2 < band1) band2 = band1;

    gfx_fill(s, gfx_rect_make(0, 0, w, h), theme->colors.background);
    if (band1 > 0) {
        gfx_fill(s, gfx_rect_make(0, 0, w, band1), theme->colors.background);
    }
    if (band2 > band1) {
        gfx_fill(s, gfx_rect_make(0, (sint32)band1, w, band2 - band1),
                 theme->colors.surface);
    }
    if (h > band2) {
        gfx_fill(s, gfx_rect_make(0, (sint32)band2, w, h - band2),
                 theme->colors.accent);
    }

    uint32 step = L->padding_large * 2u + L->padding;
    if (step < 16u) step = 16u;
    uint32 start_x = L->padding * 2u;
    if (start_x < 4u) start_x = 4u;
    uint32 start_y = L->padding_large * 2u;
    uint32 bottom = h > L->taskbar_height ? h - L->taskbar_height : h;
    for (sint32 y = (sint32)start_y; y < (sint32)bottom; y += (sint32)step) {
        for (sint32 x = (sint32)start_x; x < (sint32)w; x += (sint32)step) {
            gfx_pixel(s, x, y, theme->colors.muted_text);
            gfx_pixel(s, x + 1, y + 1, theme->colors.accent);
        }
    }
    gfx_widget_tree_draw(&g_native.wallpaper_tree, s, theme, L);
}

static void native_draw_taskbar_surface(void) {
    gfx_surface_t* s = &g_native.taskbar;
    if (!s->pixels) return;
    native_layout_taskbar_tree();
    gfx_surface_reset_clip(s);
    gfx_widget_tree_draw(&g_native.taskbar_tree, s,
                         gfx_theme_get(), &g_native.layout);
}

static void native_draw_menu_surface(void) {
    gfx_surface_t* s = &g_native.menu;
    if (!s->pixels) return;
    native_layout_menu_tree();
    gfx_surface_reset_clip(s);
    gfx_widget_tree_draw(&g_native.menu_tree, s,
                         gfx_theme_get(), &g_native.layout);
}

static void native_draw_vfs_surface(void) {
    gfx_surface_t* s = &g_native.vfs_overlay;
    if (!s->pixels) return;
    native_layout_vfs_tree();
    gfx_surface_reset_clip(s);
    gfx_widget_tree_draw(&g_native.vfs_tree, s,
                         gfx_theme_get(), &g_native.layout);
}

static void native_draw_usb_overlay_surface(void) {
    gfx_surface_t* s = &g_native.usb_overlay;
    if (!s->pixels) return;
    native_clear_transparent(s);
    const char* text = usb_get_status_text();
    if (!text) return;
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 scale = (L->font_scale ? L->font_scale : 1u) * 2u;
    uint32 line_h = gfx_text_height(scale) + (L->padding_small ? L->padding_small : 4u);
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
            gfx_text_clipped(s, bounds, 0, (sint32)(line * line_h), tmp,
                             theme->colors.accent, scale);
        }
        line++;
    }
}

static void native_cursor_build(void) {
    const gfx_theme_t* theme = gfx_theme_get();
    gfx_color_t solid = theme ? theme->colors.cursor : GFX_RGB(255, 255, 255);
    uint32 brightness = (uint32)GFX_RED(solid) + GFX_GREEN(solid) + GFX_BLUE(solid);
    gfx_color_t outline = brightness > 384u ? GFX_RGB(0, 0, 0)
                                            : GFX_RGB(255, 255, 255);
    uint32 scale = g_native.layout.ui_scale >= 2u ? 2u : 1u;
    gfx_cursor_build(&g_native.cursor_sprite, solid, outline, scale);
    if (g_native.cursor_sprite.valid) {
        (void)gfx_cursor_set_hotspot(&g_native.cursor_sprite, 0, 0);
    }
}

static void native_draw_pause_label_surface(void) {
    gfx_surface_t* s = &g_native.pause_label;
    if (!s->pixels) return;
    native_layout_pause_tree();
    native_clear_transparent(s);
    gfx_surface_reset_clip(s);
    gfx_widget_tree_draw(&g_native.pause_tree, s,
                         gfx_theme_get(), &g_native.layout);
}

static void native_draw_window_surface(native_window_res_t* res, window_t* w) {
    if (!res || !w) return;
    gfx_surface_t* s = &res->surface;
    if (!s->pixels) return;
    if (s->damage != &res->damage) {
        gfx_surface_attach_damage(s, &res->damage);
    }
    native_clear_transparent(s);
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    uint32 ww = w->width;
    uint32 wh = w->height;

    uint32 shadow = g_chrome.shadow_size;
    if (shadow > 0) {
        gfx_fill(s, gfx_rect_make((sint32)shadow, (sint32)shadow, ww, wh),
                 GFX_ARGB(0x60, 0, 0, 0));
    }
    gfx_fill(s, gfx_rect_make(0, 0, ww, wh), theme->colors.surface);

    uint32 titlebar = g_chrome.titlebar_height;
    if (titlebar > wh) titlebar = wh;
    if (titlebar > 0) {
        gfx_fill(s, gfx_rect_make(0, 0, ww, titlebar),
                 w->focused ? theme->colors.titlebar_active
                            : theme->colors.titlebar_inactive);
    }
    gfx_stroke_rect(s, gfx_rect_make(0, 0, ww, wh),
                    w->focused ? theme->colors.accent : theme->colors.border);
    if (titlebar > 0) {
        gfx_hline(s, 0, (sint32)titlebar - 1, ww, theme->colors.border);
    }

    uint32 scale = L->font_scale ? L->font_scale : 1u;
    uint32 pad = L->padding ? L->padding : 8u;
    uint32 size = g_chrome.close_button_size;
    uint32 gap = L->controls_gap ? L->controls_gap : 4u;
    uint32 reserved = size * 2u + gap * 2u + pad;
    uint32 title_w = ww > reserved + pad ? ww - reserved - pad : 0u;
    if (title_w > 0 && titlebar > 0) {
        uint32 th = gfx_text_height(scale);
        sint32 ty = titlebar > th ? (sint32)((titlebar - th) / 2u) : 0;
        gfx_rect_t clip = gfx_rect_make((sint32)pad, 0, title_w, titlebar);
        gfx_text_clipped(s, clip, (sint32)pad, ty, w->title,
                         theme->colors.text, scale);
    }

    uint32 content_pad = g_chrome.content_padding;
    sint32 cx = (sint32)content_pad;
    sint32 cy = (sint32)(g_chrome.titlebar_height + content_pad);
    uint32 cw = ww > content_pad * 2u ? ww - content_pad * 2u : 0u;
    uint32 needed_h = g_chrome.titlebar_height + content_pad * 2u;
    uint32 ch = wh > needed_h ? wh - needed_h : 0u;
    if (cw > 0 && ch > 0) {
        gfx_rect_t cr = gfx_rect_make(cx, cy, cw, ch);
        gfx_fill(s, cr, theme->colors.background);
        gfx_stroke_rect(s, cr, theme->colors.border);
    }

    if (w->draw_content) {
        graphics_set_target(s, (sint32)w->x, (sint32)w->y);
        w->draw_content(w);
        graphics_reset_target();
        gfx_surface_reset_clip(s);
    }

    uint32 grip = g_chrome.resize_grip_size;
    uint32 gp = L->padding_small ? L->padding_small : 4u;
    if ((w->flags & WINDOW_FLAG_RESIZABLE) && grip > 1u &&
        ww > grip + gp && wh > grip + gp) {
        sint32 gx = (sint32)(ww - grip - gp);
        sint32 gy = (sint32)(wh - grip - gp);
        uint32 step = grip / 4u;
        if (step < 1u) step = 1u;
        for (uint32 i = 0; i < 4u; i++) {
            sint32 off = (sint32)(i * step);
            gfx_line(s, gx + off, gy + (sint32)grip - 1,
                     gx + (sint32)grip - 1, gy + off,
                     theme->colors.border);
        }
    }

    native_layout_window_controls(res, w);
    gfx_widget_tree_draw(&res->controls_tree, s, theme, L);
}
// ============================================================================
// Input Queuing and Main-Loop Dispatch
// ============================================================================

static void desktop_enqueue_key(char key) {
    uint16 next = (uint16)((g_pending_key_head + 1u) % DESKTOP_KEY_QUEUE);
    if (next != g_pending_key_tail) {
        g_pending_keys[g_pending_key_head] = key;
        g_pending_key_head = next;
    }
}

static int desktop_key_is_special(keycode_t kc) {
    switch (kc) {
        case KEY_ESCAPE:
        case KEY_TAB:
        case KEY_F1:
        case KEY_F2:
        case KEY_F3:
        case KEY_F4:
        case KEY_F5:
        case KEY_F6:
        case KEY_F7:
        case KEY_F8:
        case KEY_F9:
        case KEY_F10:
        case KEY_F11:
        case KEY_F12:
        case KEY_UP:
        case KEY_DOWN:
        case KEY_LEFT:
        case KEY_RIGHT:
        case KEY_LWIN:
        case KEY_RWIN:
            return 1;
        default:
            return 0;
    }
}

/* Listener callbacks run only from the main-loop input_pump().  Translate
 * normalized key events into the desktop's existing shortcut/character queue
 * and invoke global hotkeys here, never from an IRQ producer. */
static void desktop_input_handler(const input_event_t* event, void* user_data) {
    (void)user_data;
    if (!event) return;

    if (event->type == INPUT_EVENT_KEY_PRESS) {
        keycode_t kc = event->data.key.keycode;
        char ch = event->data.key.character;
        if (event->data.key.alt && ch != 0 && !desktop_key_is_special(kc)) {
            ux_handle_hotkey(ch);
            return;
        }
    }

    if (!g_desktop_mode) return;

    switch (event->type) {
        case INPUT_EVENT_MOUSE_MOVE:
        case INPUT_EVENT_MOUSE_PRESS:
        case INPUT_EVENT_MOUSE_RELEASE:
        case INPUT_EVENT_MOUSE_WHEEL: {
            g_desktop.mouse_x = event->data.mouse.x;
            g_desktop.mouse_y = event->data.mouse.y;
            g_desktop.mouse_buttons = (uint8)event->data.mouse.buttons;
            uint16 next = (uint16)((g_pending_event_head + 1u) % DESKTOP_EVENT_QUEUE);
            if (next != g_pending_event_tail) {
                g_pending_events[g_pending_event_head] = *event;
                g_pending_event_head = next;
            }
            break;
        }
        case INPUT_EVENT_KEY_PRESS: {
            keycode_t kc = event->data.key.keycode;
            if (kc == KEY_F2) {
                g_theme_cycle_pending = 1;
            } else if (kc == KEY_ESCAPE) {
                desktop_enqueue_key(27);
            } else if (kc == KEY_TAB) {
                desktop_enqueue_key(event->data.key.character ?
                                    event->data.key.character : '\t');
            } else if (event->data.key.character) {
                desktop_enqueue_key(event->data.key.character);
            }
            g_desktop.needs_redraw = 1;
            break;
        }
        default:
            break;
    }
}

static void desktop_handle_key_impl(char key) {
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
    if (key == KB_KEY_TAB || key == (char)0x88 || key == '\t') {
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

static int native_dispatch_taskbar_event(uint32 type, sint32 sx, sint32 sy,
                                         uint32 buttons, sint32 wheel) {
    gfx_event_t ev;
    sint32 ty = (sint32)(desktop_screen_height() - desktop_taskbar_height());
    gfx_event_init_pointer(&ev, type, sx, sy - ty, buttons, wheel);
    gfx_widget_t* old_hover = g_native.taskbar_tree.hovered;
    int handled = gfx_widget_tree_dispatch(&g_native.taskbar_tree, &ev);
    if (handled || old_hover != g_native.taskbar_tree.hovered) {
        g_native.taskbar_dirty = 1;
    }
    return handled;
}

static int native_dispatch_menu_event(uint32 type, sint32 sx, sint32 sy,
                                      uint32 buttons, sint32 wheel) {
    if (!g_native.menu_visible) return 0;
    uint32 sw = desktop_screen_width();
    uint32 sh = desktop_screen_height();
    sint32 margin = native_display_margin();
    sint32 my = (sint32)sh - (sint32)desktop_taskbar_height() -
                (sint32)g_native.menu.height;
    if (my < 0) my = 0;
    (void)sw;
    gfx_event_t ev;
    gfx_event_init_pointer(&ev, type, sx - margin, sy - my, buttons, wheel);
    gfx_widget_t* old_hover = g_native.menu_tree.hovered;
    int handled = gfx_widget_tree_dispatch(&g_native.menu_tree, &ev);
    if (handled || old_hover != g_native.menu_tree.hovered) {
        g_native.menu_dirty = 1;
    }
    return handled;
}

static int native_dispatch_controls_event(native_window_res_t* res,
                                          window_t* w, uint32 type,
                                          sint32 sx, sint32 sy,
                                          uint32 buttons) {
    if (!res || !w || !res->surface_valid) return 0;
    gfx_event_t ev;
    gfx_event_init_pointer(&ev, type, sx - (sint32)w->x,
                           sy - (sint32)w->y, buttons, 0);
    int handled = gfx_widget_tree_dispatch(&res->controls_tree, &ev);
    if (handled) {
        res->dirty = 1;
    }
    return handled;
}

static int native_start_button_contains(sint32 sx, sint32 sy) {
    if (!g_native.taskbar_start.base.visible) return 0;
    gfx_rect_t r = gfx_widget_abs_bounds(&g_native.taskbar_start.base);
    sint32 ty = (sint32)(desktop_screen_height() - desktop_taskbar_height());
    return point_in_rect(sx, sy, r.x, r.y + ty,
                         (sint32)r.w, (sint32)r.h);
}

static uint32 native_target_make(uint32 kind, uint32 value) {
    if (kind == 0 || value == 0) return 0;
    return (kind << PTR_TARGET_KIND_SHIFT) | (value & PTR_TARGET_VALUE_MASK);
}

static uint32 native_target_kind(uint32 target) {
    return (target & PTR_TARGET_KIND_MASK) >> PTR_TARGET_KIND_SHIFT;
}

static uint32 native_target_value(uint32 target) {
    return target & PTR_TARGET_VALUE_MASK;
}

static gfx_widget_t* native_widget_resolve_target(gfx_widget_t* w) {
    while (w) {
        if (w->focusable || w->on_activate || w->on_event ||
            w->activate_on_release) {
            return w;
        }
        w = w->parent;
    }
    return NULL;
}

static uint32 native_taskbar_target_at(sint32 x, sint32 y) {
    uint32 sw = desktop_screen_width();
    uint32 sh = desktop_screen_height();
    uint32 th = desktop_taskbar_height();
    sint32 ty = (sint32)(sh - th);
    if (!point_in_rect(x, y, 0, ty, (sint32)sw, (sint32)th)) {
        return 0;
    }
    gfx_widget_t* hit = gfx_widget_find_at(g_native.taskbar_tree.root,
                                           x, y - ty);
    gfx_widget_t* target = native_widget_resolve_target(hit);
    if (!target) target = g_native.taskbar_tree.root;
    if (!target) return 0;
    return native_target_make(PTR_TARGET_TASKBAR_WIDGET, target->id);
}

static uint32 native_pointer_hit_test(sint32 x, sint32 y, void* user_data) {
    (void)user_data;
    if (!g_native.active || ux_is_paused()) {
        return 0;
    }
    if (g_desktop.start_menu_open) {
        if (native_start_button_contains(x, y)) {
            uint32 start = native_taskbar_target_at(x, y);
            return start ? start : native_target_make(PTR_TARGET_TASKBAR_WIDGET,
                                                      ID_TASKBAR_START);
        }
        return native_target_make(PTR_TARGET_MENU_MODAL, 1u);
    }

    uint32 tb = native_taskbar_target_at(x, y);
    if (tb) return tb;

    for (sint32 i = (sint32)g_desktop.window_count - 1; i >= 0; i--) {
        window_t* w = &g_desktop.windows[i];
        desktop_hit_region_t hit = desktop_hit_test_window(w, x, y);
        switch (hit) {
            case DESKTOP_HIT_CLOSE:
                return native_target_make(PTR_TARGET_WINDOW_CLOSE, w->id);
            case DESKTOP_HIT_MAXIMIZE:
                return native_target_make(PTR_TARGET_WINDOW_MAXIMIZE, w->id);
            case DESKTOP_HIT_TITLEBAR:
                return native_target_make(PTR_TARGET_WINDOW_TITLEBAR, w->id);
            case DESKTOP_HIT_RESIZE:
                return native_target_make(PTR_TARGET_WINDOW_RESIZE, w->id);
            case DESKTOP_HIT_CLIENT:
                return native_target_make(PTR_TARGET_WINDOW_CLIENT, w->id);
            case DESKTOP_HIT_NONE:
            default:
                break;
        }
    }
    return native_target_make(PTR_TARGET_WALLPAPER, 1u);
}

static window_t* native_topmost_window_at(sint32 x, sint32 y) {
    for (sint32 i = (sint32)g_desktop.window_count - 1; i >= 0; i--) {
        window_t* w = &g_desktop.windows[i];
        if (!w->visible) continue;
        if (point_in_rect(x, y, (sint32)w->x, (sint32)w->y,
                          (sint32)w->width, (sint32)w->height)) {
            return w;
        }
    }
    return NULL;
}

static void native_update_controls_hover(sint32 sx, sint32 sy) {
    window_t* top = native_topmost_window_at(sx, sy);
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        native_window_res_t* res = &g_native.windows[i];
        if (res->id == 0) continue;
        window_t* w = desktop_find_window_by_id(res->id);
        if (!w) continue;
        gfx_window_controls_t* c = &res->controls;
        uint32 desired = GFX_WINDOW_CONTROL_NONE;
        if (top && top->id == w->id) {
            native_layout_window_controls(res, w);
            sint32 lx = sx - (sint32)w->x;
            sint32 ly = sy - (sint32)w->y;
            if (lx >= 0 && ly >= 0 &&
                (uint32)lx < w->width &&
                (uint32)ly < g_chrome.titlebar_height) {
                if (point_in_rect(lx, ly, c->close_rect.x, c->close_rect.y,
                                  (sint32)c->close_rect.w,
                                  (sint32)c->close_rect.h)) {
                    desired = GFX_WINDOW_CONTROL_CLOSE;
                } else if (point_in_rect(lx, ly, c->maximize_rect.x,
                                         c->maximize_rect.y,
                                         (sint32)c->maximize_rect.w,
                                         (sint32)c->maximize_rect.h)) {
                    desired = GFX_WINDOW_CONTROL_MAXIMIZE;
                }
            }
        }
        if (c->hover_action != desired) {
            gfx_event_t ev;
            sint32 lx = -10000;
            sint32 ly = -10000;
            if (desired != GFX_WINDOW_CONTROL_NONE) {
                lx = sx - (sint32)w->x;
                ly = sy - (sint32)w->y;
            }
            gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_MOVE,
                                   lx, ly, 0, 0);
            (void)gfx_widget_tree_dispatch(&res->controls_tree, &ev);
            res->dirty = 1;
        }
    }
}

static void native_pointer_update_visuals(sint32 x, sint32 y,
                                           uint32 buttons) {
    uint32 sw = desktop_screen_width();
    uint32 sh = desktop_screen_height();
    uint32 th = desktop_taskbar_height();
    sint32 ty = (sint32)(sh - th);
    int in_taskbar = point_in_rect(x, y, 0, ty, (sint32)sw, (sint32)th);
    int taskbar_capture = g_native.taskbar_tree.pointer_down &&
                          g_native.taskbar_tree.captured != NULL;
    if (in_taskbar || taskbar_capture) {
        (void)native_dispatch_taskbar_event(GFX_EVENT_POINTER_MOVE,
                                            x, y, buttons, 0);
    } else if (g_native.taskbar_tree.hovered) {
        gfx_event_t ev;
        gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_MOVE,
                               -10000, -10000, buttons, 0);
        gfx_widget_t* old_hover = g_native.taskbar_tree.hovered;
        (void)gfx_widget_tree_dispatch(&g_native.taskbar_tree, &ev);
        if (old_hover != g_native.taskbar_tree.hovered) {
            g_native.taskbar_dirty = 1;
        }
    }
    native_update_controls_hover(x, y);
}

static void native_pointer_window_drag(const gfx_pointer_event_t* event) {
    if (!event || g_desktop.active_window == 0) return;
    window_t* w = desktop_find_window_by_id(g_desktop.active_window);
    if (!w) {
        g_desktop.active_window = 0;
        g_desktop.active_hit = DESKTOP_HIT_NONE;
        return;
    }
    if (g_desktop.active_hit == DESKTOP_HIT_TITLEBAR &&
        (w->flags & WINDOW_FLAG_DRAGGABLE)) {
        desktop_move_window(w, event->x - g_desktop.drag_offset_x,
                            event->y - g_desktop.drag_offset_y);
        desktop_set_dirty();
    } else if (g_desktop.active_hit == DESKTOP_HIT_RESIZE &&
               (w->flags & WINDOW_FLAG_RESIZABLE)) {
        uint32 pad = g_native.layout.padding_small ?
                     g_native.layout.padding_small : 4u;
        sint64 nw = (sint64)event->x - (sint64)w->x + (sint64)pad;
        sint64 nh = (sint64)event->y - (sint64)w->y + (sint64)pad;
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        desktop_resize_window(w, (uint32)nw, (uint32)nh);
        desktop_set_dirty();
    }
}

static void native_pointer_press(const gfx_pointer_event_t* event) {
    if ((event->button & MOUSE_BUTTON_LEFT) == 0) return;
    uint32 kind = native_target_kind(event->target);
    uint32 value = native_target_value(event->target);
    sint32 x = event->x;
    sint32 y = event->y;
    uint32 buttons = event->buttons;

    if (kind == PTR_TARGET_TASKBAR_WIDGET) {
        if (native_dispatch_taskbar_event(GFX_EVENT_POINTER_DOWN,
                                          x, y, buttons, 0)) {
            g_native.taskbar_dirty = 1;
        }
        return;
    }
    if (kind == PTR_TARGET_MENU_MODAL) {
        if (g_desktop.start_menu_open) {
            g_desktop.start_menu_open = 0;
            desktop_mark_taskbar_dirty();
        }
        return;
    }
    if (kind == PTR_TARGET_MENU_WIDGET) {
        (void)native_dispatch_menu_event(GFX_EVENT_POINTER_DOWN,
                                         x, y, buttons, 0);
        return;
    }
    if (kind != PTR_TARGET_WINDOW_CLOSE &&
        kind != PTR_TARGET_WINDOW_MAXIMIZE &&
        kind != PTR_TARGET_WINDOW_TITLEBAR &&
        kind != PTR_TARGET_WINDOW_RESIZE &&
        kind != PTR_TARGET_WINDOW_CLIENT) {
        return;
    }

    window_t* w = desktop_find_window_by_id(value);
    if (!w) return;

    if (kind == PTR_TARGET_WINDOW_CLOSE ||
        kind == PTR_TARGET_WINDOW_MAXIMIZE) {
        desktop_hit_region_t hit = kind == PTR_TARGET_WINDOW_CLOSE ?
            DESKTOP_HIT_CLOSE : DESKTOP_HIT_MAXIMIZE;
        if (hit == DESKTOP_HIT_MAXIMIZE) {
            desktop_focus_window(value);
            w = desktop_find_window_by_id(value);
            if (!w) return;
        }
        native_window_res_t* res = native_find_window_res(value);
        if (res) {
            native_layout_window_controls(res, w);
            if (native_dispatch_controls_event(res, w,
                                               GFX_EVENT_POINTER_DOWN,
                                               x, y, buttons)) {
                g_desktop.active_window = value;
                g_desktop.active_hit = hit;
                res->dirty = 1;
                desktop_set_dirty();
                return;
            }
        }
        if (hit == DESKTOP_HIT_CLOSE) {
            desktop_close_window(value);
        } else {
            desktop_toggle_maximize(w);
        }
        return;
    }

    desktop_focus_window(value);
    w = desktop_find_window_by_id(value);
    if (!w) return;
    desktop_hit_region_t hit = kind == PTR_TARGET_WINDOW_TITLEBAR ?
        DESKTOP_HIT_TITLEBAR :
        (kind == PTR_TARGET_WINDOW_RESIZE ? DESKTOP_HIT_RESIZE :
         DESKTOP_HIT_CLIENT);
    g_desktop.active_window = value;
    g_desktop.active_hit = hit;
    g_desktop.drag_offset_x = x - (sint32)w->x;
    g_desktop.drag_offset_y = y - (sint32)w->y;

    if (hit == DESKTOP_HIT_CLIENT && w->handle_mouse) {
        rect_t content;
        desktop_get_window_content_rect(w, &content);
        w->handle_mouse(w, x - content.x, y - content.y,
                        g_desktop.mouse_buttons);
        desktop_mark_window_dirty(w);
    }
    desktop_set_dirty();
}

static void native_pointer_move(const gfx_pointer_event_t* event) {
    sint32 x = event->x;
    sint32 y = event->y;
    uint32 buttons = event->buttons;
    native_pointer_update_visuals(x, y, buttons);

    uint32 kind = native_target_kind(event->target);
    if (event->type == GFX_POINTER_EV_DRAG_START ||
        event->type == GFX_POINTER_EV_DRAG_MOVE) {
        if (kind == PTR_TARGET_WINDOW_TITLEBAR ||
            kind == PTR_TARGET_WINDOW_RESIZE) {
            native_pointer_window_drag(event);
        }
        if (g_desktop.active_window != 0 &&
            (g_desktop.active_hit == DESKTOP_HIT_CLOSE ||
             g_desktop.active_hit == DESKTOP_HIT_MAXIMIZE)) {
            window_t* w = desktop_find_window_by_id(g_desktop.active_window);
            native_window_res_t* res =
                native_find_window_res(g_desktop.active_window);
            if (w && res) {
                native_layout_window_controls(res, w);
                (void)native_dispatch_controls_event(res, w,
                                                     GFX_EVENT_POINTER_MOVE,
                                                     x, y, buttons);
            }
        }
        return;
    }

    if (event->type == GFX_POINTER_EV_MOVE &&
        g_desktop.active_window != 0 &&
        (g_desktop.active_hit == DESKTOP_HIT_CLOSE ||
         g_desktop.active_hit == DESKTOP_HIT_MAXIMIZE)) {
        window_t* w = desktop_find_window_by_id(g_desktop.active_window);
        native_window_res_t* res =
            native_find_window_res(g_desktop.active_window);
        if (w && res) {
            native_layout_window_controls(res, w);
            (void)native_dispatch_controls_event(res, w,
                                                 GFX_EVENT_POINTER_MOVE,
                                                 x, y, buttons);
        }
    }
}

static void native_pointer_release(const gfx_pointer_event_t* event) {
    if ((event->button & MOUSE_BUTTON_LEFT) == 0) return;
    uint32 kind = native_target_kind(event->target);
    uint32 value = native_target_value(event->target);
    sint32 x = event->x;
    sint32 y = event->y;
    uint32 buttons = event->buttons;

    if (kind == PTR_TARGET_TASKBAR_WIDGET) {
        if (g_native.taskbar_tree.pointer_down ||
            g_native.taskbar_tree.captured) {
            (void)native_dispatch_taskbar_event(GFX_EVENT_POINTER_UP,
                                                x, y, buttons, 0);
            g_native.taskbar_dirty = 1;
        }
        return;
    }
    if (kind == PTR_TARGET_MENU_WIDGET) {
        (void)native_dispatch_menu_event(GFX_EVENT_POINTER_UP,
                                         x, y, buttons, 0);
        return;
    }
    if (kind != PTR_TARGET_WINDOW_CLOSE &&
        kind != PTR_TARGET_WINDOW_MAXIMIZE &&
        kind != PTR_TARGET_WINDOW_TITLEBAR &&
        kind != PTR_TARGET_WINDOW_RESIZE &&
        kind != PTR_TARGET_WINDOW_CLIENT) {
        return;
    }
    if (g_desktop.active_window != value) return;

    desktop_hit_region_t hit = g_desktop.active_hit;
    g_desktop.active_window = 0;
    g_desktop.active_hit = DESKTOP_HIT_NONE;
    if (hit == DESKTOP_HIT_CLOSE || hit == DESKTOP_HIT_MAXIMIZE) {
        window_t* w = desktop_find_window_by_id(value);
        native_window_res_t* res = native_find_window_res(value);
        if (w && res) {
            native_layout_window_controls(res, w);
            (void)native_dispatch_controls_event(res, w,
                                                 GFX_EVENT_POINTER_UP,
                                                 x, y, buttons);
            res->dirty = 1;
        }
    }
    desktop_set_dirty();
}

static void native_pointer_wheel(const gfx_pointer_event_t* event) {
    uint32 kind = native_target_kind(event->target);
    sint32 x = event->x;
    sint32 y = event->y;
    uint32 buttons = event->buttons;
    sint32 delta = event->wheel_delta;

    if (kind == PTR_TARGET_TASKBAR_WIDGET) {
        (void)native_dispatch_taskbar_event(GFX_EVENT_POINTER_WHEEL,
                                            x, y, buttons, delta);
    } else if (kind == PTR_TARGET_MENU_WIDGET ||
               (g_desktop.start_menu_open &&
                kind == PTR_TARGET_MENU_MODAL)) {
        (void)native_dispatch_menu_event(GFX_EVENT_POINTER_WHEEL,
                                         x, y, buttons, delta);
    } else if (kind == PTR_TARGET_WINDOW_CLIENT) {
        /* Client wheel delivery is attached to the WM window surface in the
         * next step; the pointer FSM still logs and reports the target. */
        desktop_set_dirty();
    }
    native_pointer_update_visuals(x, y, buttons);
}

static void native_pointer_cancel_event(const gfx_pointer_event_t* event) {
    (void)event;
    if (g_native.taskbar_tree.pointer_down ||
        g_native.taskbar_tree.captured) {
        gfx_event_t up;
        gfx_event_init_pointer(&up, GFX_EVENT_POINTER_UP,
                               -10000, -10000, 0, 0);
        (void)gfx_widget_tree_dispatch(&g_native.taskbar_tree, &up);
        g_native.taskbar_dirty = 1;
    }
    if (g_desktop.active_window != 0) {
        uint32 id = g_desktop.active_window;
        desktop_hit_region_t hit = g_desktop.active_hit;
        g_desktop.active_window = 0;
        g_desktop.active_hit = DESKTOP_HIT_NONE;
        if (hit == DESKTOP_HIT_CLOSE || hit == DESKTOP_HIT_MAXIMIZE) {
            window_t* w = desktop_find_window_by_id(id);
            native_window_res_t* res = native_find_window_res(id);
            if (w && res) {
                native_layout_window_controls(res, w);
                gfx_event_t up;
                gfx_event_init_pointer(&up, GFX_EVENT_POINTER_UP,
                                       -10000, -10000, 0, 0);
                (void)gfx_widget_tree_dispatch(&res->controls_tree, &up);
                res->dirty = 1;
            }
        }
        desktop_set_dirty();
    }
    desktop_set_dirty();
}

static void native_pointer_dispatch(const gfx_pointer_event_t* event,
                                    void* user_data) {
    (void)user_data;
    if (!event || !g_native.active) return;
    g_desktop.mouse_x = event->x;
    g_desktop.mouse_y = event->y;
    g_desktop.mouse_buttons = (uint8)event->buttons;

    switch (event->type) {
        case GFX_POINTER_EV_HOVER:
            native_pointer_update_visuals(event->x, event->y,
                                          event->buttons);
            break;
        case GFX_POINTER_EV_PRESS:
            native_pointer_press(event);
            break;
        case GFX_POINTER_EV_MOVE:
        case GFX_POINTER_EV_DRAG_START:
        case GFX_POINTER_EV_DRAG_MOVE:
            native_pointer_move(event);
            break;
        case GFX_POINTER_EV_RELEASE:
            native_pointer_release(event);
            break;
        case GFX_POINTER_EV_WHEEL:
            native_pointer_wheel(event);
            break;
        case GFX_POINTER_EV_CANCEL:
            native_pointer_cancel_event(event);
            break;
        case GFX_POINTER_EV_CLICK:
        case GFX_POINTER_EV_DOUBLE_CLICK:
        case GFX_POINTER_EV_NONE:
        default:
            break;
    }
}

static void desktop_process_pending_input(void) {
    while (g_pending_event_tail != g_pending_event_head) {
        uint16 tail = g_pending_event_tail;
        input_event_t ev = g_pending_events[tail];
        g_pending_event_tail = (uint16)((tail + 1u) % DESKTOP_EVENT_QUEUE);
        switch (ev.type) {
            case INPUT_EVENT_MOUSE_MOVE:
            case INPUT_EVENT_MOUSE_PRESS:
            case INPUT_EVENT_MOUSE_RELEASE:
            case INPUT_EVENT_MOUSE_WHEEL:
                gfx_pointer_handle_event(&ev);
                break;
            default:
                break;
        }
    }
    while (g_pending_key_tail != g_pending_key_head) {
        uint16 tail = g_pending_key_tail;
        char key = g_pending_keys[tail];
        g_pending_key_tail = (uint16)((tail + 1u) % DESKTOP_KEY_QUEUE);
        desktop_handle_key_impl(key);
    }
}
// ============================================================================
// Native Resource Lifecycle, Window Sync and Theme Reflow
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
            gfx_window_controls_init(&g_native.windows[i].controls,
                                     ID_WINDOW_CONTROLS, 0,
                                     native_window_control_action,
                                     &g_native.windows[i]);
            gfx_widget_tree_init(&g_native.windows[i].controls_tree,
                                 &g_native.windows[i].controls.base,
                                 &g_native.windows[i].surface);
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

static void native_release_surface(gfx_surface_t* s) {
    if (s && s->pixels) {
        gfx_surface_free(s);
    }
}

static void native_layout_window_controls(native_window_res_t* res,
                                           window_t* w) {
    if (!res || !w) return;
    if (!res->controls_tree.root) {
        gfx_window_controls_init(&res->controls, ID_WINDOW_CONTROLS,
                                 (w->flags & WINDOW_FLAG_MAXIMIZED) ? 1u : 0u,
                                 native_window_control_action, res);
        gfx_widget_tree_init(&res->controls_tree, &res->controls.base,
                             &res->surface);
    }
    if (res->controls_tree.surface != &res->surface) {
        gfx_widget_tree_set_surface(&res->controls_tree, &res->surface);
    }
    gfx_window_controls_set_maximized(&res->controls,
        (w->flags & WINDOW_FLAG_MAXIMIZED) ? 1u : 0u);
    uint32 titlebar = g_chrome.titlebar_height;
    if (titlebar > w->height) titlebar = w->height;
    if (titlebar == 0) titlebar = 1;
    gfx_widget_tree_relayout(&res->controls_tree,
                             gfx_rect_make(0, 0, w->width, titlebar),
                             gfx_theme_get(), &g_native.layout);
}

static sint32 native_display_margin(void) {
    uint32 m = g_native.layout.display_margin;
    return (sint32)(m ? m : 8u);
}

static int native_resize_layer(gfx_surface_t* s, gfx_damage_t* d,
                               gfx_scene_t* scene, uint32 node_id,
                               uint32 w, uint32 h) {
    if (w == 0 || h == 0) return -1;
    if (s->pixels && s->width == w && s->height == h) return 0;
    gfx_surface_t ns;
    if (gfx_surface_alloc(&ns, w, h) != 0) return -1;
    gfx_surface_attach_damage(&ns, d);
    if (s->pixels) {
        gfx_surface_free(s);
    }
    *s = ns;
    if (scene && node_id != 0) {
        (void)gfx_scene_resize(scene, node_id, w, h);
    }
    return 0;
}

static void native_place_layers(gfx_scene_t* scene) {
    if (!scene) return;
    uint32 sw = g_native.screen_w;
    uint32 sh = g_native.screen_h;
    sint32 margin = native_display_margin();

    if (g_native.taskbar_node != 0) {
        (void)gfx_scene_resize(scene, g_native.taskbar_node,
                               g_native.taskbar.width,
                               g_native.taskbar.height);
        sint32 ty = (sint32)sh - (sint32)g_native.taskbar.height;
        if (ty < 0) ty = 0;
        (void)gfx_scene_move(scene, g_native.taskbar_node, 0, ty);
    }

    if (g_native.menu_node != 0) {
        (void)gfx_scene_resize(scene, g_native.menu_node,
                               g_native.menu.width, g_native.menu.height);
        sint32 my = (sint32)sh - (sint32)g_native.taskbar.height -
                    (sint32)g_native.menu.height;
        if (my < 0) my = 0;
        (void)gfx_scene_move(scene, g_native.menu_node, margin, my);
    }

    if (g_native.vfs_node != 0) {
        (void)gfx_scene_resize(scene, g_native.vfs_node,
                               g_native.vfs_overlay.width,
                               g_native.vfs_overlay.height);
        (void)gfx_scene_move(scene, g_native.vfs_node,
                             margin, margin * 2);
    }

    if (g_native.usb_node != 0) {
        (void)gfx_scene_resize(scene, g_native.usb_node,
                               g_native.usb_overlay.width,
                               g_native.usb_overlay.height);
        (void)gfx_scene_move(scene, g_native.usb_node, margin, margin);
    }

    if (g_native.pause_label_node != 0) {
        (void)gfx_scene_resize(scene, g_native.pause_label_node,
                               g_native.pause_label.width,
                               g_native.pause_label.height);
        sint32 px = sw > g_native.pause_label.width ?
                    (sint32)((sw - g_native.pause_label.width) / 2u) : 0;
        sint32 py = sh > g_native.pause_label.height ?
                    (sint32)((sh - g_native.pause_label.height) / 2u) : 0;
        (void)gfx_scene_move(scene, g_native.pause_label_node, px, py);
    }
}

static void native_shell_fail(void) {
    graphics_reset_target();
    if (gfx_compositor_available()) {
        gfx_compositor_set_cursor(NULL, 0, 0, 0u);
    }
    gfx_scene_t* scene = gfx_compositor_available() ? gfx_compositor_scene() : NULL;
    if (scene) {
        uint32 nodes[7] = {
            g_native.wallpaper_node, g_native.taskbar_node, g_native.menu_node,
            g_native.vfs_node, g_native.usb_node, g_native.pause_bg_node,
            g_native.pause_label_node
        };
        for (uint32 i = 0; i < 7; i++) {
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

    native_recompute_layout();
    native_init_widgets();

    uint32 th = desktop_taskbar_height();
    if (th > sh) th = sh;
    if (th == 0) th = 1;
    uint32 mw = g_native.layout.start_menu_w ? g_native.layout.start_menu_w : 228u;
    uint32 mh = g_native.layout.start_menu_h ? g_native.layout.start_menu_h : 98u;
    if (mw > sw) mw = sw;
    if (mh > sh) mh = sh;
    if (mw == 0) mw = 1;
    if (mh == 0) mh = 1;

    uint32 vw = 1, vh = 1;
    native_vfs_measure(&vw, &vh);
    uint32 pw = 1, ph = 1;
    native_pause_measure(&pw, &ph);

    uint32 usb_w = sw > 16 ? sw - 16 : sw;
    uint32 usb_h = sh > 16 ? sh - 16 : sh;
    if (usb_h > 576) usb_h = 576;
    if (usb_w == 0) usb_w = 1;
    if (usb_h == 0) usb_h = 1;

    if (native_layer_alloc(&g_native.wallpaper, &g_native.wallpaper_damage,
                           sw, sh) != 0) {
        goto fail;
    }
    if (native_layer_alloc(&g_native.taskbar, &g_native.taskbar_damage,
                           sw, th) != 0) {
        goto fail;
    }
    if (native_layer_alloc(&g_native.menu, &g_native.menu_damage,
                           mw, mh) != 0) {
        goto fail;
    }
    if (native_layer_alloc(&g_native.vfs_overlay, &g_native.vfs_damage,
                           vw, vh) != 0) {
        goto fail;
    }
    if (native_layer_alloc(&g_native.usb_overlay, &g_native.usb_damage,
                           usb_w, usb_h) != 0) {
        goto fail;
    }
    if (native_layer_alloc(&g_native.pause_label, &g_native.pause_label_damage,
                           pw, ph) != 0) {
        goto fail;
    }

    native_layout_all_widgets();

    native_draw_wallpaper_surface();
    native_draw_taskbar_surface();
    native_draw_menu_surface();
    native_draw_vfs_surface();
    native_clear_transparent(&g_native.usb_overlay);
    native_draw_pause_label_surface();

    /* Base layer order: wallpaper, taskbar, menu, [windows], VFS, USB,
     * pause overlay.  The software cursor is a compositor overlay above all
     * scene nodes and is never added to the scene. */
    g_native.wallpaper_node = gfx_scene_add_surface(scene, &g_native.wallpaper,
                                                    0, 0, 255, 1);
    if (g_native.wallpaper_node == 0) goto fail;

    sint32 margin = native_display_margin();
    sint32 taskbar_y = (sint32)sh - (sint32)g_native.taskbar.height;
    if (taskbar_y < 0) taskbar_y = 0;
    g_native.taskbar_node = gfx_scene_add_surface(scene, &g_native.taskbar,
                                                 0, taskbar_y, 255, 1);
    if (g_native.taskbar_node == 0) goto fail;

    sint32 menu_y = taskbar_y - (sint32)g_native.menu.height;
    if (menu_y < 0) menu_y = 0;
    g_native.menu_node = gfx_scene_add_surface(scene, &g_native.menu,
                                               margin, menu_y, 255, 0);
    if (g_native.menu_node == 0) goto fail;
    g_native.menu_visible = 0;

    g_native.vfs_node = gfx_scene_add_surface(scene, &g_native.vfs_overlay,
                                              margin, margin * 2, 255, 1);
    if (g_native.vfs_node == 0) goto fail;

    g_native.usb_node = gfx_scene_add_surface(scene, &g_native.usb_overlay,
                                              margin, margin, 255, 1);
    if (g_native.usb_node == 0) goto fail;

    g_native.pause_bg_node = gfx_scene_add_color(
        scene, gfx_rect_make(0, 0, sw, sh), GFX_COLOR_BLACK, 255, 0);
    if (g_native.pause_bg_node == 0) goto fail;

    sint32 plx = sw > g_native.pause_label.width ?
                 (sint32)((sw - g_native.pause_label.width) / 2u) : 0;
    sint32 ply = sh > g_native.pause_label.height ?
                 (sint32)((sh - g_native.pause_label.height) / 2u) : 0;
    g_native.pause_label_node = gfx_scene_add_surface(
        scene, &g_native.pause_label, plx, ply, 255, 0);
    if (g_native.pause_label_node == 0) goto fail;

    native_cursor_build();
    if (!g_native.cursor_sprite.valid) goto fail;
    gfx_compositor_set_cursor(&g_native.cursor_sprite,
                              input_get_mouse_x(), input_get_mouse_y(), 1u);

    g_native.pause_generation = ux_pause_generation();
    g_native.usb_initialized = 0;
    g_native.usb_version = 0;
    g_native.taskbar_dirty = 0;
    g_native.wallpaper_dirty = 0;
    g_native.menu_dirty = 0;
    g_native.vfs_dirty = 0;
    g_native.pause_dirty = 0;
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
                                                 (sint32)w->x,
                                                 (sint32)w->y,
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
        uint8 maximized = (w->flags & WINDOW_FLAG_MAXIMIZED) ? 1u : 0u;
        if (res->cached_w != w->width || res->cached_h != w->height ||
            res->cached_focused != w->focused ||
            res->cached_maximized != maximized ||
            res->cached_theme != gfx_theme_index() ||
            strncmp(res->cached_title, w->title,
                    sizeof(res->cached_title)) != 0) {
            need = 1;
        }
        if (need) {
            native_draw_window_surface(res, w);
            res->cached_w = w->width;
            res->cached_h = w->height;
            res->cached_focused = w->focused;
            res->cached_maximized = maximized;
            res->cached_theme = gfx_theme_index();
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
        native_window_res_t* res =
            native_find_window_res(g_desktop.windows[i].id);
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

static void native_apply_theme(void) {
    if (!g_native.active) return;
    gfx_scene_t* scene = gfx_compositor_scene();
    if (!scene) return;

    int cx = input_get_mouse_x();
    int cy = input_get_mouse_y();
    /* Hide the old-shape cursor first so its old rect is damaged before the
     * sprite is rebuilt with the new palette/scale. */
    gfx_compositor_set_cursor(&g_native.cursor_sprite, cx, cy, 0u);

    native_recompute_layout();
    uint32 sw = g_native.screen_w;
    uint32 sh = g_native.screen_h;
    if (sw == 0 || sh == 0) return;

    uint32 th = desktop_taskbar_height();
    if (th > sh) th = sh;
    if (th == 0) th = 1;
    uint32 mw = g_native.layout.start_menu_w ? g_native.layout.start_menu_w : 228u;
    uint32 mh = g_native.layout.start_menu_h ? g_native.layout.start_menu_h : 98u;
    if (mw > sw) mw = sw;
    if (mh > sh) mh = sh;
    if (mw == 0) mw = 1;
    if (mh == 0) mh = 1;

    uint32 vw = 1, vh = 1;
    native_vfs_measure(&vw, &vh);
    uint32 pw = 1, ph = 1;
    native_pause_measure(&pw, &ph);

    uint32 usb_w = sw > 16u ? sw - 16u : sw;
    uint32 usb_h = sh > 16u ? sh - 16u : sh;
    if (usb_h > 576u) usb_h = 576u;
    if (usb_w == 0) usb_w = 1;
    if (usb_h == 0) usb_h = 1;

    (void)native_resize_layer(&g_native.taskbar, &g_native.taskbar_damage,
                              scene, g_native.taskbar_node, sw, th);
    (void)native_resize_layer(&g_native.menu, &g_native.menu_damage,
                              scene, g_native.menu_node, mw, mh);
    (void)native_resize_layer(&g_native.vfs_overlay, &g_native.vfs_damage,
                              scene, g_native.vfs_node, vw, vh);
    (void)native_resize_layer(&g_native.usb_overlay, &g_native.usb_damage,
                              scene, g_native.usb_node, usb_w, usb_h);
    (void)native_resize_layer(&g_native.pause_label,
                              &g_native.pause_label_damage,
                              scene, g_native.pause_label_node, pw, ph);

    native_layout_all_widgets();
    native_cursor_build();
    gfx_compositor_set_cursor(&g_native.cursor_sprite, cx, cy, 1u);

    native_draw_wallpaper_surface();
    native_draw_taskbar_surface();
    native_draw_menu_surface();
    native_draw_vfs_surface();
    native_draw_usb_overlay_surface();
    native_draw_pause_label_surface();

    /* Force damage on every retained background/layer surface so the
     * compositor picks up the new palette without a full-screen fallback
     * invalidation. */
    gfx_surface_mark_all_dirty(&g_native.wallpaper);
    gfx_surface_mark_all_dirty(&g_native.taskbar);
    gfx_surface_mark_all_dirty(&g_native.menu);
    gfx_surface_mark_all_dirty(&g_native.vfs_overlay);
    gfx_surface_mark_all_dirty(&g_native.usb_overlay);
    gfx_surface_mark_all_dirty(&g_native.pause_label);

    native_place_layers(scene);

    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        if (g_native.windows[i].id != 0) {
            g_native.windows[i].dirty = 1;
        }
    }

    g_native.wallpaper_dirty = 0;
    g_native.taskbar_dirty = 0;
    g_native.menu_dirty = 0;
    g_native.vfs_dirty = 0;
    g_native.pause_dirty = 0;
}

static void desktop_native_reconcile(void) {
    if (!g_native.active) return;
    gfx_scene_t* scene = gfx_compositor_scene();
    if (!scene) return;

    if (g_theme_cycle_pending) {
        g_theme_cycle_pending = 0;
        gfx_theme_cycle();
        native_apply_theme();
    }

    desktop_process_pending_input();

    if (g_native.wallpaper_dirty) {
        native_draw_wallpaper_surface();
        g_native.wallpaper_dirty = 0;
    }
    if (g_native.taskbar_dirty) {
        native_draw_taskbar_surface();
        g_native.taskbar_dirty = 0;
    }
    if (g_native.menu_dirty) {
        native_draw_menu_surface();
        g_native.menu_dirty = 0;
    }
    if (g_native.vfs_dirty) {
        native_draw_vfs_surface();
        g_native.vfs_dirty = 0;
    }
    if (g_native.pause_dirty) {
        native_draw_pause_label_surface();
        g_native.pause_dirty = 0;
    }
    uint8 want_menu = g_desktop.start_menu_open ? 1u : 0u;
    if (want_menu != g_native.menu_visible) {
        (void)gfx_scene_set_visible(scene, g_native.menu_node, want_menu);
        g_native.menu_visible = want_menu;
    }

    native_place_layers(scene);

    uint32 usb_ver = usb_get_status_version();
    if (!g_native.usb_initialized || usb_ver != g_native.usb_version) {
        native_draw_usb_overlay_surface();
        g_native.usb_version = usb_ver;
        g_native.usb_initialized = 1;
    }

    uint32 pgen = ux_pause_generation();
    if (pgen != g_native.pause_generation) {
        uint8 paused = ux_is_paused() ? 1u : 0u;
        if (paused) {
            gfx_pointer_cancel("pause");
        }
        (void)gfx_scene_set_visible(scene, g_native.pause_bg_node, paused);
        (void)gfx_scene_set_visible(scene, g_native.pause_label_node, paused);
        g_native.pause_generation = pgen;
    }

    native_sync_windows(scene);

    int mx = input_get_mouse_x();
    int my = input_get_mouse_y();
    g_desktop.mouse_x = mx;
    g_desktop.mouse_y = my;
    /* The compositor overlay no-ops when the position is unchanged and only
     * damages the old/new cursor rectangles when it moves. */
    if (g_native.cursor_sprite.valid) {
        gfx_compositor_set_cursor(&g_native.cursor_sprite, mx, my, 1u);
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
    g_pending_event_head = 0;
    g_pending_event_tail = 0;
    g_pending_key_head = 0;
    g_pending_key_tail = 0;
    g_theme_cycle_pending = 0;
    g_desktop_mode = 0;
    next_window_id = 1;

    g_desktop.mouse_x = input_get_mouse_x();
    g_desktop.mouse_y = input_get_mouse_y();
    g_desktop.last_mouse_x = g_desktop.mouse_x;
    g_desktop.last_mouse_y = g_desktop.mouse_y;
    g_desktop.initialized = 1;
    g_desktop.needs_redraw = 1;

    if (native_shell_init() != 0) {
        graphics_reset_target();
    }

    gfx_pointer_init(native_pointer_hit_test, native_pointer_dispatch, NULL);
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
    if (x + (sint32)w->width > workspace.width) {
        x = workspace.width - (sint32)w->width;
    }
    if (x < workspace.x) x = workspace.x;
    if (y + (sint32)g_chrome.titlebar_height > workspace.height) {
        y = workspace.height - (sint32)g_chrome.titlebar_height;
    }
    if (y < workspace.y) y = workspace.y;

    w->x = (uint32)x;
    w->y = (uint32)y;
    desktop_set_dirty();
}

void desktop_resize_window(window_t* w, uint32 width, uint32 height) {
    rect_t workspace;
    desktop_get_workspace_rect(&workspace);

    if (!w || (w->flags & WINDOW_FLAG_MAXIMIZED)) return;

    uint32 min_w = w->min_width ? w->min_width : 1u;
    uint32 min_h = w->min_height ? w->min_height : 1u;
    if (width < min_w) width = min_w;
    if (height < min_h) height = min_h;

    sint32 max_w = workspace.width - (sint32)w->x;
    sint32 max_h = workspace.height - (sint32)w->y;
    if (max_w < (sint32)min_w) max_w = (sint32)min_w;
    if (max_h < (sint32)min_h) max_h = (sint32)min_h;
    if ((sint32)width > max_w) width = (uint32)max_w;
    if ((sint32)height > max_h) height = (uint32)max_h;
    if (width < min_w) width = min_w;
    if (height < min_h) height = min_h;

    w->width = width;
    w->height = height;
    desktop_set_dirty();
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
        sint32 inset = (sint32)(g_native.layout.padding_small ?
                                g_native.layout.padding_small : 4u);
        if (inset < 2) inset = 2;
        sint32 nw = workspace.width - inset * 2;
        sint32 nh = workspace.height - inset * 2;
        if (nw < (sint32)w->min_width) nw = (sint32)w->min_width;
        if (nh < (sint32)w->min_height) nh = (sint32)w->min_height;
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        w->x = (uint32)inset;
        w->y = (uint32)inset;
        w->width = (uint32)nw;
        w->height = (uint32)nh;
    }
    desktop_mark_window_dirty(w);
    desktop_set_dirty();
}

void desktop_get_window_content_rect(const window_t* w, rect_t* rect) {
    if (!w || !rect) return;

    rect->x = (sint32)w->x + (sint32)g_chrome.content_padding;
    rect->y = (sint32)w->y + (sint32)g_chrome.titlebar_height +
              (sint32)g_chrome.content_padding;
    sint32 cw = (sint32)w->width -
                (sint32)(g_chrome.content_padding * 2u);
    sint32 ch = (sint32)w->height -
                (sint32)g_chrome.titlebar_height -
                (sint32)(g_chrome.content_padding * 2u);
    rect->width = cw > 0 ? cw : 0;
    rect->height = ch > 0 ? ch : 0;
}

desktop_hit_region_t desktop_hit_test_window(const window_t* w,
                                              sint32 x, sint32 y) {
    if (!w || !w->visible ||
        !point_in_rect(x, y, (sint32)w->x, (sint32)w->y,
                       (sint32)w->width, (sint32)w->height)) {
        return DESKTOP_HIT_NONE;
    }

    sint32 lx = x - (sint32)w->x;
    sint32 ly = y - (sint32)w->y;
    uint32 titlebar = g_chrome.titlebar_height;
    if (titlebar > w->height) titlebar = w->height;
    uint32 size = g_chrome.close_button_size;
    uint32 gap = g_native.layout.controls_gap ?
                 g_native.layout.controls_gap : 4u;
    sint32 close_x = (sint32)w->width - (sint32)size - (sint32)gap;
    if (close_x < 0) close_x = 0;
    sint32 close_y = ((sint32)titlebar - (sint32)size) / 2;
    if (close_y < 0) close_y = 0;
    sint32 max_x = close_x - (sint32)size - (sint32)gap;
    if (max_x < 0) max_x = 0;

    if (ly >= 0 && (uint32)ly < titlebar) {
        if (point_in_rect(lx, ly, close_x, close_y,
                          (sint32)size, (sint32)size)) {
            return DESKTOP_HIT_CLOSE;
        }
        if (point_in_rect(lx, ly, max_x, close_y,
                          (sint32)size, (sint32)size)) {
            return DESKTOP_HIT_MAXIMIZE;
        }
    }

    uint32 grip = g_chrome.resize_grip_size;
    uint32 gp = g_native.layout.padding_small ?
                g_native.layout.padding_small : 4u;
    if ((w->flags & WINDOW_FLAG_RESIZABLE) && grip > 1u &&
        w->width > grip + gp && w->height > grip + gp) {
        sint32 gx = (sint32)(w->width - grip - gp);
        sint32 gy = (sint32)(w->height - grip - gp);
        if (point_in_rect(lx, ly, gx, gy,
                          (sint32)(grip + gp), (sint32)(grip + gp))) {
            return DESKTOP_HIT_RESIZE;
        }
    }

    if (ly >= 0 && (uint32)ly < titlebar) {
        return DESKTOP_HIT_TITLEBAR;
    }

    return DESKTOP_HIT_CLIENT;
}

window_t* desktop_create_window(const char* title, uint32 x, uint32 y,
                                uint32 w, uint32 h) {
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
    win->flags = WINDOW_FLAG_VISIBLE | WINDOW_FLAG_DRAGGABLE |
                 WINDOW_FLAG_RESIZABLE;
    win->min_width = g_native.layout.min_window_width ?
                     g_native.layout.min_window_width : 160u;
    win->min_height = g_native.layout.min_window_height ?
                      g_native.layout.min_window_height : 120u;

    if (title) {
        strncpy(win->title, title, sizeof(win->title) - 1);
        win->title[sizeof(win->title) - 1] = '\0';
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
        win->focused = (i == g_desktop.window_count - 1) ? 1u : 0u;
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
// Drawing / Input Entry Points
// ============================================================================

void desktop_draw_window(window_t* w) {
    if (!w) return;
    if (g_native.active) {
        desktop_mark_window_dirty(w);
    }
}

void desktop_draw_mouse_direct(void) {
    /* Compatibility no-op: the cursor is a compositor overlay and must never
     * be drawn directly into the backbuffer from IRQ/legacy callers. */
}

void desktop_draw(void) {
    if (!g_desktop.initialized) return;
    if (g_native.active) {
        desktop_native_reconcile();
    }
}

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
    if (!g_desktop_mode || key == 0) return;
    if (key == KB_KEY_F2) {
        g_theme_cycle_pending = 1;
        return;
    }
    desktop_enqueue_key(key);
}
