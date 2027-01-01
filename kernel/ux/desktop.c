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
#include "gfx_alloc.h"
#include "gfx_pointer.h"
#include "ux.h"
#include "app.h"

/*
 * Desktop Shell - AutismOS
 *
 * The shell is rendered entirely on the native 32bpp retained
 * surfaces with the gfx theme/layout metrics and widget/event toolkit.  Input
 * callbacks only record pending input and state flags; the main loop drains
 * input, updates widget state, redraws retained surfaces and lets the
 * compositor present damaged rectangles.  There is no legacy 8-bit drawing
 * path in the desktop shell.
 */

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
#define ID_MENU_APP_BASE       44u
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
static volatile uint8 g_desktop_mode = 0;
static volatile uint8 g_theme_cycle_pending = 0;
static volatile uint8 g_theme_apply_pending = 0;
static uint8 g_demo_pending = 0;
static uint8 g_win_mask = 0;

static struct {
    uint8 active;
    uint32 screen_w;
    uint32 screen_h;
    gfx_layout_t layout;
    uint8 taskbar_dirty;
    uint8 taskbar_tight_dirty;
    uint8 wallpaper_dirty;
    uint8 menu_dirty;
    uint8 vfs_dirty;
    uint8 pause_dirty;
    uint8 menu_visible;
    uint32 menu_selected;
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
    gfx_button_t menu_apps[APP_MAX];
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

    uint32 pause_bg_node;
    gfx_surface_t pause_label;
    gfx_damage_t pause_label_damage;
    uint32 pause_label_node;
    gfx_label_t pause_widget;
    gfx_widget_tree_t pause_tree;
} g_native;

typedef struct {
    gfx_color_t fill;
    gfx_color_t accent;
} native_demo_client_t;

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

static void desktop_toggle_launcher(void);
static void desktop_handle_key_impl(char key);
static void desktop_launch_demo_windows(void);
static int point_in_rect(sint32 x, sint32 y, sint32 rx, sint32 ry, sint32 rw, sint32 rh);
static void desktop_get_workspace_rect(rect_t* rect);
static void desktop_mark_taskbar_dirty(void);
static void desktop_mark_taskbar_start_dirty(void);
static void desktop_mark_window_dirty(window_t* w);
static void desktop_wm_changed(void* user_data);
static int native_shell_init(void);
static void native_shell_fail(void);
static void desktop_native_reconcile(void);
static sint32 native_display_margin(void);
static void native_recompute_layout(void);
static void native_sync_wm_layout(void);
static void native_init_widgets(void);
static void native_layout_all_widgets(void);
static void native_draw_wallpaper_surface(void);
static void native_draw_taskbar_surface(void);
static void native_draw_menu_surface(void);
static void native_draw_vfs_surface(void);
static void native_draw_pause_label_surface(void);
static void native_cursor_build(void);
static uint32 native_pointer_hit_test(sint32 x, sint32 y, void* user_data);
static void native_pointer_dispatch(const gfx_pointer_event_t* event,
                                    void* user_data);
static uint32 native_target_make(uint32 kind, uint32 value);
static gfx_widget_t* native_widget_resolve_target(gfx_widget_t* w);

// ============================================================================
// Helper Functions
// ============================================================================

static int point_in_rect(sint32 x, sint32 y, sint32 rx, sint32 ry, sint32 rw, sint32 rh) {
    return rw > 0 && rh > 0 && x >= rx && x < (rx + rw) && y >= ry && y < (ry + rh);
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

/* Launcher open/close only changes the Start button visual and the menu node
 * visibility; mark just the Start widget bounds so the taskbar is repainted
 * with a tight clip instead of a full-surface redraw. */
static void desktop_mark_taskbar_start_dirty(void) {
    if (g_native.active) {
        g_native.taskbar_tight_dirty = 1;
        gfx_widget_invalidate(&g_native.taskbar_start.base, &g_native.taskbar);
    }
    g_desktop.needs_redraw = 1;
}

static void desktop_mark_window_dirty(window_t* w) {
    if (!w) return;
    if (wm_available()) {
        wm_invalidate_client(w);
        wm_invalidate_chrome(w);
    }
    g_desktop.needs_redraw = 1;
}

static void desktop_wm_changed(void* user_data) {
    (void)user_data;
    g_desktop.window_count = wm_window_count();
    g_desktop.focused_window = wm_focused_id();
    if (g_native.active) {
        g_native.taskbar_dirty = 1;
    }
    g_desktop.needs_redraw = 1;
}

static void desktop_toggle_launcher(void) {
    g_desktop.start_menu_open = !g_desktop.start_menu_open;
    if (g_desktop.start_menu_open) {
        g_native.menu_selected = 0;
    }
    g_native.menu_dirty = 1;
    desktop_mark_taskbar_start_dirty();
}

static void desktop_launch_app_index(uint32 idx) {
    if (idx >= app_count()) return;
    if (g_desktop.start_menu_open) {
        g_desktop.start_menu_open = 0;
        desktop_mark_taskbar_start_dirty();
        desktop_mark_taskbar_dirty();
    }
    g_native.menu_dirty = 1;
    wm_window_t* w = app_launch(idx);
    if (w) {
        desktop_mark_taskbar_dirty();
        desktop_set_dirty();
    }
}

static void desktop_launch_app_id(const char* id) {
    if (!id) return;
    uint32 apps = app_count();
    if (apps > APP_MAX) apps = APP_MAX;
    for (uint32 i = 0; i < apps; i++) {
        const app_t* app = app_at(i);
        if (app && app->id && strcmp(app->id, id) == 0) {
            desktop_launch_app_index(i);
            return;
        }
    }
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
    uint32 app_rows = app_count();
    if (app_rows > APP_MAX) app_rows = APP_MAX;
    L->start_menu_h = L->titlebar_height + L->padding_small * 2u +
                      (app_rows + 3u) * L->menu_item_height;

    g_chrome.titlebar_height = L->titlebar_height ? L->titlebar_height : 24u;
    g_chrome.border_thickness = L->border ? L->border : 1u;
    g_chrome.shadow_size = L->shadow_size ? L->shadow_size : 4u;
    g_chrome.close_button_size = L->close_button_size ? L->close_button_size : 14u;
    g_chrome.resize_grip_size = L->resize_grip_size ? L->resize_grip_size : 12u;
    g_chrome.content_padding = L->content_padding ? L->content_padding : 8u;
}

static void native_sync_wm_layout(void) {
    if (!wm_available()) return;
    rect_t ws;
    desktop_get_workspace_rect(&ws);
    wm_set_workspace(ws.x, ws.y,
                     ws.width > 0 ? (uint32)ws.width : 0u,
                     ws.height > 0 ? (uint32)ws.height : 0u);
    wm_set_layout(&g_native.layout);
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

static void native_taskbar_start_activate(gfx_widget_t* widget, void* user_data) {
    (void)widget;
    (void)user_data;
    desktop_toggle_launcher();
}

static void native_menu_app_activate(gfx_widget_t* widget, void* user_data) {
    (void)user_data;
    if (!widget || widget->id < ID_MENU_APP_BASE) return;
    uint32 idx = widget->id - ID_MENU_APP_BASE;
    desktop_launch_app_index(idx);
}

static void native_taskbar_window_activate(gfx_widget_t* widget, void* user_data) {
    (void)user_data;
    if (!widget) return;
    if (widget->id < ID_TASKBAR_BUTTON_BASE) return;
    uint32 slot = widget->id - ID_TASKBAR_BUTTON_BASE;
    if (slot >= MAX_WINDOWS) return;
    uint32 window_id = g_native.taskbar_button_ids[slot];
    if (window_id != 0) {
        wm_taskbar_activate(window_id);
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
    const char* status_text = wm_status_text();
    if (!status_text || !status_text[0]) status_text = "GUI shell";
    gfx_label_set_text(&g_native.taskbar_status, status_text);
    uint32 status_w = gfx_text_width(status_text, scale) + pad * 2u;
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
    uint32 count = wm_window_count();
    for (uint32 i = 0; i < MAX_WINDOWS; i++) {
        gfx_button_t* btn = &g_native.taskbar_buttons[i];
        window_t* win = i < count ? wm_window_by_index(i) : NULL;
        if (win && bw > 0 && x + bw <= right) {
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
    uint32 apps = app_count();
    if (apps > APP_MAX) apps = APP_MAX;
    for (uint32 i = 0; i < APP_MAX; i++) {
        gfx_button_t* btn = &g_native.menu_apps[i];
        const app_t* app = i < apps ? app_at(i) : NULL;
        if (app) {
            gfx_button_set_text(btn, app->name);
            gfx_widget_set_bounds(&btn->base,
                                  gfx_rect_make((sint32)pad_x, (sint32)y,
                                                cw, row_h));
            gfx_widget_set_visible(&btn->base, 1u);
            gfx_widget_set_state_flag(&btn->base,
                                      GFX_WIDGET_STATE_SELECTED,
                                      i == g_native.menu_selected ? 1u : 0u);
            y += row_h;
        } else {
            gfx_button_set_text(btn, "");
            gfx_widget_set_bounds(&btn->base, gfx_rect_make(0, 0, 0, 0));
            gfx_widget_set_visible(&btn->base, 0u);
        }
    }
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
    {
        uint32 apps = app_count();
        if (apps > APP_MAX) apps = APP_MAX;
        for (uint32 i = 0; i < APP_MAX; i++) {
            const app_t* app = i < apps ? app_at(i) : NULL;
            gfx_button_init(&g_native.menu_apps[i],
                            ID_MENU_APP_BASE + i,
                            app ? app->name : "",
                            native_menu_app_activate, NULL);
            if (!app) {
                gfx_widget_set_visible(&g_native.menu_apps[i].base, 0u);
            }
            (void)gfx_widget_add_child(&g_native.menu_panel.base,
                                       &g_native.menu_apps[i].base);
        }
    }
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

/* Repaint only the taskbar regions invalidated by widget dispatch/hover so
 * damage stays tight (e.g. just the Start button when the menu toggles). */
static void native_redraw_taskbar_tight(void) {
    gfx_surface_t* s = &g_native.taskbar;
    if (!s->pixels || !s->damage) return;
    if (s->damage->full) {
        native_draw_taskbar_surface();
        return;
    }
    uint32 n = s->damage->count;
    if (n == 0) return;
    gfx_rect_t rects[GFX_DAMAGE_MAX_RECTS];
    if (n > GFX_DAMAGE_MAX_RECTS) n = GFX_DAMAGE_MAX_RECTS;
    for (uint32 i = 0; i < n; i++) {
        rects[i] = s->damage->rects[i];
    }
    native_layout_taskbar_tree();
    const gfx_theme_t* theme = gfx_theme_get();
    const gfx_layout_t* L = &g_native.layout;
    for (uint32 i = 0; i < n; i++) {
        gfx_rect_t r = rects[i];
        if (r.w == 0 || r.h == 0) continue;
        gfx_surface_set_clip(s, r);
        gfx_widget_tree_draw(&g_native.taskbar_tree, s, theme, L);
    }
    gfx_surface_reset_clip(s);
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

static int desktop_try_hotkey(keycode_t kc, char ch) {
    if (kc == KEY_F3 || ch == KB_KEY_F3) {
        desktop_launch_app_id("file-manager");
        return 1;
    }
    if (kc == KEY_F4 || ch == KB_KEY_F4) {
        desktop_launch_app_id("sysmon");
        return 1;
    }
    if (g_win_mask) {
        if (ch == 'f' || ch == 'F') {
            desktop_launch_app_id("file-manager");
            return 1;
        }
        if (ch == 's' || ch == 'S') {
            desktop_launch_app_id("sysmon");
            return 1;
        }
    }
    return 0;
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
            char ch = event->data.key.character;
            if (kc == KEY_LWIN) g_win_mask |= 1u;
            else if (kc == KEY_RWIN) g_win_mask |= 2u;
            if (desktop_try_hotkey(kc, ch)) {
                g_desktop.needs_redraw = 1;
                break;
            }
            if (kc == KEY_LWIN || kc == KEY_RWIN) {
                desktop_toggle_launcher();
            } else if (kc == KEY_F2) {
                g_theme_cycle_pending = 1;
            } else if (kc == KEY_F5 || ch == KB_KEY_F5) {
                g_demo_pending = 1;
            } else if (kc == KEY_ESCAPE) {
                desktop_enqueue_key(27);
            } else if (kc == KEY_TAB) {
                desktop_enqueue_key(ch ? ch : '\t');
            } else if (ch) {
                desktop_enqueue_key(ch);
            }
            g_desktop.needs_redraw = 1;
            break;
        }
        case INPUT_EVENT_KEY_RELEASE: {
            keycode_t kc = event->data.key.keycode;
            if (kc == KEY_LWIN) g_win_mask &= (uint8)~1u;
            else if (kc == KEY_RWIN) g_win_mask &= (uint8)~2u;
            break;
        }
        default:
            break;
    }
}

static void desktop_handle_key_impl(char key) {
    if (key == KB_KEY_F3) {
        desktop_launch_app_id("file-manager");
        return;
    }
    if (key == KB_KEY_F4) {
        desktop_launch_app_id("sysmon");
        return;
    }
    if (g_desktop.start_menu_open) {
        if (key == 27) {
            g_desktop.start_menu_open = 0;
            g_native.menu_dirty = 1;
            desktop_mark_taskbar_start_dirty();
            return;
        }
        uint32 apps = app_count();
        if (apps > APP_MAX) apps = APP_MAX;
        if ((key == KB_KEY_UP || key == KB_KEY_DOWN) && apps > 0) {
            uint32 sel = g_native.menu_selected;
            if (sel >= apps) sel = 0;
            if (key == KB_KEY_UP) {
                sel = (sel + apps - 1u) % apps;
            } else {
                sel = (sel + 1u) % apps;
            }
            g_native.menu_selected = sel;
            g_native.menu_dirty = 1;
            g_desktop.needs_redraw = 1;
            return;
        }
        if (key == '\n' || key == '\r') {
            if (apps > 0) {
                uint32 sel = g_native.menu_selected;
                if (sel >= apps) sel = 0;
                desktop_launch_app_index(sel);
            }
            return;
        }
    }
    if (key == (char)0x80 || key == 27) {
        desktop_toggle_launcher();
        return;
    }
    if (key == KB_KEY_TAB || key == (char)0x88 || key == '\t') {
        wm_cycle_focus(0);
        desktop_set_dirty();
        return;
    }
    if (key == (char)0x81) {
        uint32 focused_id = wm_focused_id();
        if (focused_id != 0) {
            (void)wm_close_window(focused_id);
        }
        desktop_set_dirty();
        return;
    }
    window_t* focused = desktop_get_focused();
    if (focused && wm_dispatch_key(focused, key)) {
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
        g_native.taskbar_tight_dirty = 1;
        g_desktop.needs_redraw = 1;
    }
    return handled;
}

static void native_menu_origin(sint32* mx, sint32* my) {
    uint32 sh = desktop_screen_height();
    sint32 margin = native_display_margin();
    sint32 y = (sint32)sh - (sint32)desktop_taskbar_height() -
               (sint32)g_native.menu.height;
    if (y < 0) y = 0;
    if (mx) *mx = margin;
    if (my) *my = y;
}

static int native_dispatch_menu_event(uint32 type, sint32 sx, sint32 sy,
                                      uint32 buttons, sint32 wheel) {
    if (!g_native.menu_visible) return 0;
    sint32 margin = 0, my = 0;
    native_menu_origin(&margin, &my);
    gfx_event_t ev;
    gfx_event_init_pointer(&ev, type, sx - margin, sy - my, buttons, wheel);
    gfx_widget_t* old_hover = g_native.menu_tree.hovered;
    int handled = gfx_widget_tree_dispatch(&g_native.menu_tree, &ev);
    if (handled || old_hover != g_native.menu_tree.hovered) {
        g_native.menu_dirty = 1;
    }
    return handled;
}

static uint32 native_menu_target_at(sint32 x, sint32 y) {
    if (!g_desktop.start_menu_open) return 0;
    sint32 mx = 0, my = 0;
    native_menu_origin(&mx, &my);
    if (!point_in_rect(x, y, mx, my, (sint32)g_native.menu.width,
                       (sint32)g_native.menu.height)) {
        return 0;
    }
    gfx_widget_t* hit = gfx_widget_find_at(g_native.menu_tree.root,
                                           x - mx, y - my);
    gfx_widget_t* target = native_widget_resolve_target(hit);
    if (target && (target->focusable || target->on_activate)) {
        return native_target_make(PTR_TARGET_MENU_WIDGET, target->id);
    }
    return native_target_make(PTR_TARGET_MENU_MODAL, 1u);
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
        uint32 menu_target = native_menu_target_at(x, y);
        if (menu_target) return menu_target;
        return native_target_make(PTR_TARGET_MENU_MODAL, 1u);
    }

    uint32 tb = native_taskbar_target_at(x, y);
    if (tb) return tb;

    uint32 win_id = 0;
    uint32 win_gen = 0;
    wm_hit_region_t hit = wm_hit_test(x, y, &win_id, &win_gen);
    (void)win_gen;
    if (win_id != 0) {
        switch (hit) {
            case WM_HIT_CLOSE:
                return native_target_make(PTR_TARGET_WINDOW_CLOSE, win_id);
            case WM_HIT_MAXIMIZE:
                return native_target_make(PTR_TARGET_WINDOW_MAXIMIZE, win_id);
            case WM_HIT_TITLEBAR:
                return native_target_make(PTR_TARGET_WINDOW_TITLEBAR, win_id);
            case WM_HIT_RESIZE:
                return native_target_make(PTR_TARGET_WINDOW_RESIZE, win_id);
            case WM_HIT_CLIENT:
                return native_target_make(PTR_TARGET_WINDOW_CLIENT, win_id);
            case WM_HIT_NONE:
            default:
                break;
        }
    }
    return native_target_make(PTR_TARGET_WALLPAPER, 1u);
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
            g_native.taskbar_tight_dirty = 1;
            g_desktop.needs_redraw = 1;
        }
    }
    if (wm_available()) {
        wm_update_hover(x, y);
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
            g_native.taskbar_tight_dirty = 1;
            g_desktop.needs_redraw = 1;
        }
        return;
    }
    if (kind == PTR_TARGET_MENU_MODAL) {
        if (g_desktop.start_menu_open) {
            g_desktop.start_menu_open = 0;
            desktop_mark_taskbar_start_dirty();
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

    wm_hit_region_t hit = WM_HIT_CLIENT;
    if (kind == PTR_TARGET_WINDOW_CLOSE) hit = WM_HIT_CLOSE;
    else if (kind == PTR_TARGET_WINDOW_MAXIMIZE) hit = WM_HIT_MAXIMIZE;
    else if (kind == PTR_TARGET_WINDOW_TITLEBAR) hit = WM_HIT_TITLEBAR;
    else if (kind == PTR_TARGET_WINDOW_RESIZE) hit = WM_HIT_RESIZE;
    wm_pointer_press(value, hit, x, y, buttons);
    desktop_set_dirty();
}

static void native_pointer_move(const gfx_pointer_event_t* event) {
    sint32 x = event->x;
    sint32 y = event->y;
    uint32 buttons = event->buttons;
    native_pointer_update_visuals(x, y, buttons);

    if (event->type == GFX_POINTER_EV_DRAG_START) {
        wm_pointer_drag_start(x, y, buttons);
    } else if (event->type == GFX_POINTER_EV_DRAG_MOVE) {
        wm_pointer_drag_move(x, y, buttons);
    } else if (event->type == GFX_POINTER_EV_MOVE) {
        wm_pointer_move(x, y, buttons);
    }
    desktop_set_dirty();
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
            g_native.taskbar_tight_dirty = 1;
            g_desktop.needs_redraw = 1;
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
    (void)value;
    wm_pointer_release(x, y, buttons);
    desktop_set_dirty();
}

static void native_pointer_wheel(const gfx_pointer_event_t* event) {
    uint32 kind = native_target_kind(event->target);
    uint32 value = native_target_value(event->target);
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
        wm_pointer_wheel(value, x, y, buttons, delta);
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
        g_native.taskbar_tight_dirty = 1;
        g_desktop.needs_redraw = 1;
    }
    wm_pointer_cancel();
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
        case GFX_POINTER_EV_DOUBLE_CLICK: {
            uint32 kind = native_target_kind(event->target);
            if (kind == PTR_TARGET_WINDOW_TITLEBAR ||
                kind == PTR_TARGET_WINDOW_CLIENT) {
                wm_pointer_double_click(native_target_value(event->target),
                                        event->x, event->y);
                desktop_set_dirty();
            }
            break;
        }
        case GFX_POINTER_EV_CLICK:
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
        uint32 nodes[6] = {
            g_native.wallpaper_node, g_native.taskbar_node, g_native.menu_node,
            g_native.vfs_node, g_native.pause_bg_node,
            g_native.pause_label_node
        };
        for (uint32 i = 0; i < 6; i++) {
            if (nodes[i] != 0) {
                (void)gfx_scene_remove(scene, nodes[i]);
            }
        }
    }
    if (wm_available()) {
        wm_shutdown();
    }
    native_release_surface(&g_native.wallpaper);
    native_release_surface(&g_native.taskbar);
    native_release_surface(&g_native.menu);
    native_release_surface(&g_native.vfs_overlay);
    native_release_surface(&g_native.pause_label);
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
    if (native_layer_alloc(&g_native.pause_label, &g_native.pause_label_damage,
                           pw, ph) != 0) {
        goto fail;
    }

    native_layout_all_widgets();

    native_draw_wallpaper_surface();
    native_draw_taskbar_surface();
    native_draw_menu_surface();
    native_draw_vfs_surface();
    native_draw_pause_label_surface();

    /* Base layer order: wallpaper, taskbar, menu, [windows], VFS,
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

    rect_t ws;
    desktop_get_workspace_rect(&ws);
    if (wm_init(scene, 1u, ws.x, ws.y,
                ws.width > 0 ? (uint32)ws.width : 0u,
                ws.height > 0 ? (uint32)ws.height : 0u,
                &g_native.layout) != 0) {
        goto fail;
    }
    wm_set_change_callback(desktop_wm_changed, NULL);
    g_desktop.window_count = wm_window_count();
    g_desktop.focused_window = wm_focused_id();

    native_cursor_build();
    if (!g_native.cursor_sprite.valid) goto fail;
    gfx_compositor_set_cursor(&g_native.cursor_sprite,
                              input_get_mouse_x(), input_get_mouse_y(), 1u);

    g_native.pause_generation = ux_pause_generation();
    g_native.taskbar_dirty = 0;
    g_native.taskbar_tight_dirty = 0;
    g_native.wallpaper_dirty = 0;
    g_native.menu_dirty = 0;
    g_native.vfs_dirty = 0;
    g_native.pause_dirty = 0;
    g_native.active = 1;
    gfx_compositor_invalidate_all();
    gfx_alloc_log("baseline");
    return 0;

fail:
    native_shell_fail();
    return -1;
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
    native_sync_wm_layout();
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

    (void)native_resize_layer(&g_native.taskbar, &g_native.taskbar_damage,
                              scene, g_native.taskbar_node, sw, th);
    (void)native_resize_layer(&g_native.menu, &g_native.menu_damage,
                              scene, g_native.menu_node, mw, mh);
    (void)native_resize_layer(&g_native.vfs_overlay, &g_native.vfs_damage,
                              scene, g_native.vfs_node, vw, vh);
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
    native_draw_pause_label_surface();

    /* Force damage on every retained background/layer surface so the
     * compositor picks up the new palette without a full-screen fallback
     * invalidation. */
    gfx_surface_mark_all_dirty(&g_native.wallpaper);
    gfx_surface_mark_all_dirty(&g_native.taskbar);
    gfx_surface_mark_all_dirty(&g_native.menu);
    gfx_surface_mark_all_dirty(&g_native.vfs_overlay);
    gfx_surface_mark_all_dirty(&g_native.pause_label);

    native_place_layers(scene);
    if (wm_available()) {
        wm_apply_theme();
    }

    g_native.wallpaper_dirty = 0;
    g_native.taskbar_dirty = 0;
    g_native.taskbar_tight_dirty = 0;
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
    if (g_theme_apply_pending) {
        g_theme_apply_pending = 0;
        native_apply_theme();
    }
    if (g_demo_pending) {
        g_demo_pending = 0;
        desktop_launch_demo_windows();
    }

    if (g_native.wallpaper_dirty) {
        native_draw_wallpaper_surface();
        g_native.wallpaper_dirty = 0;
    }
    if (g_native.taskbar_dirty) {
        native_draw_taskbar_surface();
        g_native.taskbar_dirty = 0;
        g_native.taskbar_tight_dirty = 0;
    } else if (g_native.taskbar_tight_dirty) {
        native_redraw_taskbar_tight();
        g_native.taskbar_tight_dirty = 0;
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

    if (wm_available()) {
        wm_tick();
        wm_reconcile();
    }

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
    g_theme_apply_pending = 0;
    g_win_mask = 0;
    g_desktop_mode = 0;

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

void desktop_request_theme_apply(void) {
    g_theme_apply_pending = 1;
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
    if (!wm_available()) return;
    (void)wm_move_window(w, x, y);
    desktop_set_dirty();
}

void desktop_resize_window(window_t* w, uint32 width, uint32 height) {
    if (!wm_available()) return;
    (void)wm_resize_window(w, width, height);
    desktop_set_dirty();
}

void desktop_toggle_maximize(window_t* w) {
    if (!wm_available()) return;
    (void)wm_toggle_maximize(w);
    desktop_set_dirty();
}

void desktop_get_window_content_rect(const window_t* w, rect_t* rect) {
    if (!w || !rect) return;
    gfx_rect_t cr;
    wm_get_client_rect(w, &cr);
    rect->x = cr.x;
    rect->y = cr.y;
    rect->width = cr.w > 0 ? (sint32)cr.w : 0;
    rect->height = cr.h > 0 ? (sint32)cr.h : 0;
}

desktop_hit_region_t desktop_hit_test_window(const window_t* w,
                                              sint32 x, sint32 y) {
    switch (wm_hit_test_window(w, x, y)) {
        case WM_HIT_CLOSE:
            return DESKTOP_HIT_CLOSE;
        case WM_HIT_MAXIMIZE:
            return DESKTOP_HIT_MAXIMIZE;
        case WM_HIT_TITLEBAR:
            return DESKTOP_HIT_TITLEBAR;
        case WM_HIT_RESIZE:
            return DESKTOP_HIT_RESIZE;
        case WM_HIT_CLIENT:
            return DESKTOP_HIT_CLIENT;
        case WM_HIT_NONE:
        default:
            return DESKTOP_HIT_NONE;
    }
}

window_t* desktop_create_window(const char* title, uint32 x, uint32 y,
                                uint32 w, uint32 h) {
    if (!wm_available()) return NULL;
    window_t* win = wm_create_window(title, x, y, w, h);
    if (!win) return NULL;
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
    return win;
}

void desktop_close_window(uint32 window_id) {
    if (!wm_available()) return;
    (void)wm_close_window(window_id);
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
}

void desktop_focus_window(uint32 window_id) {
    if (!wm_available()) return;
    (void)wm_focus_window(window_id);
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
}

window_t* desktop_get_focused(void) {
    if (!wm_available()) return NULL;
    return wm_focused();
}

// ============================================================================
// Demo windows (F5) and client rendering
// ============================================================================

static void native_demo_draw(wm_window_t* w, gfx_surface_t* s) {
    if (!w || !s) return;
    native_demo_client_t* data = (native_demo_client_t*)w->user_data;
    if (!data) return;
    gfx_fill(s, gfx_rect_make(0, 0, s->width, s->height), data->fill);
    /* Small top-left decoration leaves the sampled center/edges exact. */
    if (s->width > 20u && s->height > 20u) {
        gfx_fill(s, gfx_rect_make(4, 4, 16, 16), data->accent);
    }
}

static void desktop_launch_demo_windows(void) {
    if (!wm_available()) return;
    if (wm_window_count() != 0) return;
    rect_t ws;
    desktop_get_workspace_rect(&ws);
    uint32 ww = ws.width > 0 ? (uint32)ws.width : 1u;
    uint32 wh = ws.height > 0 ? (uint32)ws.height : 1u;
    static const uint32 fx[3] = { 10u, 28u, 44u };
    static const uint32 fy[3] = { 10u, 25u, 38u };
    static const uint32 fw[3] = { 36u, 36u, 34u };
    static const uint32 fh[3] = { 46u, 44u, 40u };
    static const char* titles[3] = { "Alpha", "Bravo", "Charlie" };
    static native_demo_client_t clients[3];
    clients[0].fill = GFX_RGB(150, 50, 50);
    clients[1].fill = GFX_RGB(50, 140, 70);
    clients[2].fill = GFX_RGB(50, 90, 170);
    for (uint32 i = 0; i < 3u; i++) {
        clients[i].accent = GFX_RGB(255, 220, 120);
        uint32 x = (uint32)ws.x + (ww * fx[i]) / 100u;
        uint32 y = (uint32)ws.y + (wh * fy[i]) / 100u;
        uint32 w = (ww * fw[i]) / 100u;
        uint32 h = (wh * fh[i]) / 100u;
        window_t* win = wm_create_window(titles[i], x, y, w, h);
        if (win) {
            win->on_draw = native_demo_draw;
            win->user_data = &clients[i];
            wm_invalidate_client(win);
        }
    }
    debug_print("[wm] demo-launch count=3\n");
    desktop_mark_taskbar_dirty();
    desktop_set_dirty();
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
    if (key == KB_KEY_F3) {
        desktop_launch_app_id("file-manager");
        return;
    }
    if (key == KB_KEY_F4) {
        desktop_launch_app_id("sysmon");
        return;
    }
    if (key == KB_KEY_F2) {
        g_theme_cycle_pending = 1;
        return;
    }
    desktop_enqueue_key(key);
}
