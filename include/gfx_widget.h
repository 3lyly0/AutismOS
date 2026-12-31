#ifndef GFX_WIDGET_H
#define GFX_WIDGET_H

#include "gfx.h"
#include "gfx_theme.h"

/*
 * Phase 5 retained widget/event toolkit.
 *
 * Widgets form a caller-owned tree (no heap allocation), draw only through
 * gfx_surface raster primitives, and never access the framebuffer or input
 * drivers.  Events use window-local coordinates; the tree performs hit
 * testing, pointer capture, focus traversal and activation.
 */

#define GFX_WIDGET_MAX_CHILDREN 24
#define GFX_TAB_STRIP_MAX_TABS 8
#define GFX_HEX_PREVIEW_BYTES_PER_ROW 16
#define GFX_LIST_NONE 0xFFFFFFFFu

typedef struct gfx_widget gfx_widget_t;
typedef struct gfx_widget_tree gfx_widget_tree_t;
typedef struct gfx_widget_draw_ctx gfx_widget_draw_ctx_t;

/* Widget state bit flags (combine freely). */
#define GFX_WIDGET_STATE_NORMAL   0x00u
#define GFX_WIDGET_STATE_HOVERED  0x01u
#define GFX_WIDGET_STATE_PRESSED  0x02u
#define GFX_WIDGET_STATE_FOCUSED  0x04u
#define GFX_WIDGET_STATE_DISABLED 0x08u
#define GFX_WIDGET_STATE_SELECTED 0x10u

typedef enum {
    GFX_WIDGET_KIND_WIDGET = 0,
    GFX_WIDGET_KIND_PANEL,
    GFX_WIDGET_KIND_LABEL,
    GFX_WIDGET_KIND_BUTTON,
    GFX_WIDGET_KIND_LIST_ROW,
    GFX_WIDGET_KIND_LIST_VIEW,
    GFX_WIDGET_KIND_SCROLLBAR,
    GFX_WIDGET_KIND_TEXT_PREVIEW,
    GFX_WIDGET_KIND_HEX_PREVIEW,
    GFX_WIDGET_KIND_TAB_STRIP,
    GFX_WIDGET_KIND_WINDOW_CONTROLS
} gfx_widget_kind_t;

typedef enum {
    GFX_TEXT_ROLE_TEXT = 0,
    GFX_TEXT_ROLE_MUTED,
    GFX_TEXT_ROLE_ACCENT,
    GFX_TEXT_ROLE_SUCCESS,
    GFX_TEXT_ROLE_WARNING,
    GFX_TEXT_ROLE_ERROR,
    GFX_TEXT_ROLE_DISABLED,
    GFX_TEXT_ROLE_SELECTION
} gfx_text_role_t;

typedef enum {
    GFX_ALIGN_LEFT = 0,
    GFX_ALIGN_CENTER,
    GFX_ALIGN_RIGHT
} gfx_halign_t;

typedef enum {
    GFX_VALIGN_TOP = 0,
    GFX_VALIGN_MIDDLE,
    GFX_VALIGN_BOTTOM
} gfx_valign_t;

typedef struct gfx_event {
    uint32 type;
    uint32 timestamp;
    union {
        struct {
            sint32 x;
            sint32 y;
            sint32 dx;
            sint32 dy;
            uint32 buttons;
            sint32 wheel_delta;
        } pointer;
        struct {
            uint32 keycode;
            uint32 modifiers;
            char character;
            uint8 reserved[3];
        } key;
        struct {
            uint32 width;
            uint32 height;
        } resize;
        struct {
            uint32 id;
        } timer;
        struct {
            uint32 reason;
        } close;
    } data;
} gfx_event_t;

/* Event types. */
#define GFX_EVENT_NONE          0u
#define GFX_EVENT_POINTER_MOVE  1u
#define GFX_EVENT_POINTER_DOWN  2u
#define GFX_EVENT_POINTER_UP    3u
#define GFX_EVENT_POINTER_WHEEL 4u
#define GFX_EVENT_KEY_DOWN      5u
#define GFX_EVENT_KEY_UP        6u
#define GFX_EVENT_FOCUS_IN      7u
#define GFX_EVENT_FOCUS_OUT     8u
#define GFX_EVENT_TIMER         9u
#define GFX_EVENT_RESIZE        10u
#define GFX_EVENT_CLOSE         11u
#define GFX_EVENT_POINTER_DOUBLE_CLICK 12u

/* Abstract key codes (decoupled from PS/2/xHCI scan codes). */
typedef enum {
    GFX_KEY_NONE = 0,
    GFX_KEY_ESCAPE,
    GFX_KEY_ENTER,
    GFX_KEY_TAB,
    GFX_KEY_BACKSPACE,
    GFX_KEY_SPACE,
    GFX_KEY_UP,
    GFX_KEY_DOWN,
    GFX_KEY_LEFT,
    GFX_KEY_RIGHT,
    GFX_KEY_PAGEUP,
    GFX_KEY_PAGEDOWN,
    GFX_KEY_HOME,
    GFX_KEY_END,
    GFX_KEY_MENU,
    GFX_KEY_F1,
    GFX_KEY_F2,
    GFX_KEY_F3,
    GFX_KEY_F4,
    GFX_KEY_F5,
    GFX_KEY_F6,
    GFX_KEY_F7,
    GFX_KEY_F8,
    GFX_KEY_F9,
    GFX_KEY_F10,
    GFX_KEY_F11,
    GFX_KEY_F12
} gfx_key_t;

/* Key modifier bits. */
#define GFX_MOD_SHIFT    0x01u
#define GFX_MOD_CTRL     0x02u
#define GFX_MOD_ALT      0x04u
#define GFX_MOD_CAPSLOCK 0x08u

/* Pointer button bits match the public mouse button mask. */
#define GFX_POINTER_BUTTON_LEFT   0x01u
#define GFX_POINTER_BUTTON_RIGHT  0x02u
#define GFX_POINTER_BUTTON_MIDDLE 0x04u

struct gfx_widget_draw_ctx {
    gfx_surface_t* surface;
    const gfx_theme_t* theme;
    const gfx_layout_t* layout;
    sint32 x;               /* absolute top-left of this widget */
    sint32 y;
    gfx_rect_t clip;
};

typedef void (*gfx_widget_draw_fn)(gfx_widget_t* w,
                                   const gfx_widget_draw_ctx_t* ctx);
typedef int (*gfx_widget_event_fn)(gfx_widget_t* w,
                                   const gfx_event_t* event);
typedef void (*gfx_widget_activate_fn)(gfx_widget_t* w, void* user_data);
typedef void (*gfx_widget_layout_fn)(gfx_widget_t* w, gfx_rect_t bounds,
                                     const gfx_theme_t* theme,
                                     const gfx_layout_t* layout);

struct gfx_widget {
    uint32 kind;
    uint32 id;
    gfx_rect_t bounds;          /* relative to parent content origin */
    uint32 state;               /* GFX_WIDGET_STATE_* flags */
    uint8 visible;
    uint8 enabled;
    uint8 focusable;
    uint8 clip_children;
    uint8 overflow_visible;
    uint8 activate_on_release;
    uint8 reserved[2];
    sint32 scroll_x;
    sint32 scroll_y;
    gfx_widget_t* parent;
    gfx_widget_t* children[GFX_WIDGET_MAX_CHILDREN];
    uint32 child_count;
    gfx_widget_draw_fn draw;
    gfx_widget_event_fn on_event;
    gfx_widget_activate_fn on_activate;
    gfx_widget_layout_fn on_layout;
    void* user_data;
};

struct gfx_widget_tree {
    gfx_widget_t* root;
    gfx_widget_t* focused;
    gfx_widget_t* hovered;
    gfx_widget_t* captured;
    gfx_surface_t* surface;     /* optional non-owning damage target */
    uint8 pointer_down;
    uint8 reserved[3];
};

/* ------------------------------------------------------------------ */
/* Base widget and tree API                                           */
/* ------------------------------------------------------------------ */

void gfx_widget_init(gfx_widget_t* w, uint32 kind, uint32 id);
void gfx_widget_set_id(gfx_widget_t* w, uint32 id);
void gfx_widget_set_bounds(gfx_widget_t* w, gfx_rect_t bounds);
void gfx_widget_set_visible(gfx_widget_t* w, uint8 visible);
void gfx_widget_set_enabled(gfx_widget_t* w, uint8 enabled);
void gfx_widget_set_focusable(gfx_widget_t* w, uint8 focusable);
void gfx_widget_set_scroll(gfx_widget_t* w, sint32 x, sint32 y);
void gfx_widget_set_state(gfx_widget_t* w, uint32 state);
void gfx_widget_set_state_flag(gfx_widget_t* w, uint32 flag, uint8 on);
uint8 gfx_widget_has_state(const gfx_widget_t* w, uint32 flag);
int gfx_widget_add_child(gfx_widget_t* parent, gfx_widget_t* child);
int gfx_widget_remove_child(gfx_widget_t* parent, gfx_widget_t* child);
gfx_widget_t* gfx_widget_find_at(gfx_widget_t* root, sint32 x, sint32 y);
gfx_widget_t* gfx_widget_find_by_id(gfx_widget_t* root, uint32 id);
void gfx_widget_abs_origin(const gfx_widget_t* w, sint32* x, sint32* y);
gfx_rect_t gfx_widget_abs_bounds(const gfx_widget_t* w);
void gfx_widget_invalidate(gfx_widget_t* w, gfx_surface_t* surface);
void gfx_widget_invalidate_tree(gfx_widget_t* root, gfx_surface_t* surface);
void gfx_widget_draw(gfx_widget_t* w, gfx_surface_t* surface,
                     const gfx_theme_t* theme, const gfx_layout_t* layout);
void gfx_widget_relayout(gfx_widget_t* w, gfx_rect_t bounds,
                         const gfx_theme_t* theme,
                         const gfx_layout_t* layout);
void gfx_widget_activate(gfx_widget_t* w);

void gfx_widget_tree_init(gfx_widget_tree_t* tree, gfx_widget_t* root,
                          gfx_surface_t* surface);
void gfx_widget_tree_set_root(gfx_widget_tree_t* tree, gfx_widget_t* root);
void gfx_widget_tree_set_surface(gfx_widget_tree_t* tree,
                                 gfx_surface_t* surface);
void gfx_widget_tree_draw(gfx_widget_tree_t* tree, gfx_surface_t* surface,
                          const gfx_theme_t* theme,
                          const gfx_layout_t* layout);
void gfx_widget_tree_relayout(gfx_widget_tree_t* tree, gfx_rect_t bounds,
                              const gfx_theme_t* theme,
                              const gfx_layout_t* layout);
int gfx_widget_tree_dispatch(gfx_widget_tree_t* tree,
                             const gfx_event_t* event);
int gfx_widget_tree_focus(gfx_widget_tree_t* tree, gfx_widget_t* widget);
gfx_widget_t* gfx_widget_tree_focus_next(gfx_widget_tree_t* tree);
gfx_widget_t* gfx_widget_tree_focus_prev(gfx_widget_tree_t* tree);
gfx_widget_t* gfx_widget_tree_get_focused(const gfx_widget_tree_t* tree);

/* Event helper constructors (window-local coordinates). */
void gfx_event_init(gfx_event_t* event, uint32 type);
void gfx_event_init_pointer(gfx_event_t* event, uint32 type,
                            sint32 x, sint32 y, uint32 buttons,
                            sint32 wheel_delta);
void gfx_event_init_key(gfx_event_t* event, uint32 type, uint32 keycode,
                        uint32 modifiers, char character);

/* ------------------------------------------------------------------ */
/* Built-in widgets                                                   */
/* ------------------------------------------------------------------ */

/* Panel/container. */
typedef struct gfx_panel {
    gfx_widget_t base;
    const char* title;
    uint8 fill;
    uint8 border;
    uint8 titlebar;
    uint8 reserved;
} gfx_panel_t;

void gfx_panel_init(gfx_panel_t* panel, uint32 id, const char* title);
void gfx_panel_set_title(gfx_panel_t* panel, const char* title);

/* Label. */
typedef struct gfx_label {
    gfx_widget_t base;
    const char* text;
    uint8 color_role;
    uint8 halign;
    uint8 valign;
    uint8 use_override;
    gfx_color_t color_override;
    uint32 scale;               /* 0 = derive from layout font_scale */
} gfx_label_t;

void gfx_label_init(gfx_label_t* label, uint32 id, const char* text,
                    uint32 color_role);
void gfx_label_set_text(gfx_label_t* label, const char* text);
void gfx_label_set_color_role(gfx_label_t* label, uint32 color_role);
void gfx_label_set_color_override(gfx_label_t* label, gfx_color_t color,
                                   uint8 enabled);
void gfx_label_set_align(gfx_label_t* label, uint32 halign, uint32 valign);

/* Button. */
typedef struct gfx_button {
    gfx_widget_t base;
    const char* text;
} gfx_button_t;

void gfx_button_init(gfx_button_t* button, uint32 id, const char* text,
                     gfx_widget_activate_fn on_activate, void* user_data);
void gfx_button_set_text(gfx_button_t* button, const char* text);

/* Icon/list row. */
typedef struct gfx_list_row {
    gfx_widget_t base;
    const char* text;
    const char* detail;
    uint8 show_icon;
    uint8 reserved[3];
} gfx_list_row_t;

void gfx_list_row_init(gfx_list_row_t* row, uint32 id, const char* text,
                       const char* detail);

/* Virtualized list view. */
typedef struct gfx_list_item {
    const char* text;
    const char* detail;
    uint32 id;
} gfx_list_item_t;

typedef void (*gfx_list_select_fn)(gfx_widget_t* list, uint32 index,
                                   void* user_data);

typedef struct gfx_list_view {
    gfx_widget_t base;
    const gfx_list_item_t* items;
    uint32 item_count;
    uint32 selected;
    uint32 first_row;
    uint32 visible_rows;
    uint32 hover_row;
    uint32 row_height;
    uint8 show_scrollbar;
    uint8 reserved[3];
    gfx_list_select_fn on_select;
    gfx_widget_activate_fn on_activate;
} gfx_list_view_t;

void gfx_list_view_init(gfx_list_view_t* list, uint32 id,
                        const gfx_list_item_t* items, uint32 item_count);
void gfx_list_view_set_items(gfx_list_view_t* list,
                             const gfx_list_item_t* items,
                             uint32 item_count);
int gfx_list_view_set_selected(gfx_list_view_t* list, uint32 index);
void gfx_list_view_set_callbacks(gfx_list_view_t* list,
                                 gfx_list_select_fn on_select,
                                 gfx_widget_activate_fn on_activate,
                                 void* user_data);
int gfx_list_view_scroll_rows(gfx_list_view_t* list, sint32 delta_rows);
void gfx_list_view_ensure_visible(gfx_list_view_t* list, uint32 index);
uint32 gfx_list_view_first_row(const gfx_list_view_t* list);
uint32 gfx_list_view_visible_rows(const gfx_list_view_t* list);
uint32 gfx_list_view_selected(const gfx_list_view_t* list);

/* Scrollbar. */
typedef void (*gfx_scrollbar_change_fn)(gfx_widget_t* scrollbar,
                                        uint32 value, void* user_data);

typedef struct gfx_scrollbar {
    gfx_widget_t base;
    uint32 value;
    uint32 page;
    uint32 total;
    uint8 vertical;
    uint8 dragging;
    uint8 drag_active;
    uint8 reserved;
    uint32 drag_offset;
    gfx_scrollbar_change_fn on_change;
} gfx_scrollbar_t;

void gfx_scrollbar_init(gfx_scrollbar_t* scrollbar, uint32 id, uint8 vertical,
                        gfx_scrollbar_change_fn on_change, void* user_data);
void gfx_scrollbar_set_range(gfx_scrollbar_t* scrollbar, uint32 value,
                             uint32 page, uint32 total);
uint32 gfx_scrollbar_value(const gfx_scrollbar_t* scrollbar);

/* Scrollable text preview. */
typedef struct gfx_text_preview {
    gfx_widget_t base;
    const char* text;
    uint32 visible_lines;
    uint32 total_lines;
} gfx_text_preview_t;

void gfx_text_preview_init(gfx_text_preview_t* preview, uint32 id,
                           const char* text);
void gfx_text_preview_set_text(gfx_text_preview_t* preview,
                               const char* text);

/* Scrollable hex preview. */
typedef struct gfx_hex_preview {
    gfx_widget_t base;
    const uint8_t* data;
    uint32 size;
    uint32 base_offset;
    uint32 bytes_per_row;
    uint32 visible_rows;
    uint32 total_rows;
} gfx_hex_preview_t;

void gfx_hex_preview_init(gfx_hex_preview_t* preview, uint32 id,
                          const uint8_t* data, uint32 size,
                          uint32 base_offset);
void gfx_hex_preview_set_data(gfx_hex_preview_t* preview,
                              const uint8_t* data, uint32 size,
                              uint32 base_offset);

/* Tab/section strip. */
typedef void (*gfx_tab_change_fn)(gfx_widget_t* tabs, uint32 index,
                                  void* user_data);

typedef struct gfx_tab_strip {
    gfx_widget_t base;
    const char* labels[GFX_TAB_STRIP_MAX_TABS];
    uint32 tab_count;
    uint32 active;
    uint32 tab_width;
    sint32 hover_tab;
    gfx_tab_change_fn on_change;
} gfx_tab_strip_t;

void gfx_tab_strip_init(gfx_tab_strip_t* tabs, uint32 id,
                        const char* const* labels, uint32 count,
                        gfx_tab_change_fn on_change, void* user_data);
int gfx_tab_strip_set_active(gfx_tab_strip_t* tabs, uint32 index);
uint32 gfx_tab_strip_active(const gfx_tab_strip_t* tabs);

/* Window chrome maximize/close controls. */
typedef void (*gfx_window_control_fn)(gfx_widget_t* controls, uint32 action,
                                      void* user_data);

#define GFX_WINDOW_CONTROL_NONE     0u
#define GFX_WINDOW_CONTROL_MAXIMIZE 1u
#define GFX_WINDOW_CONTROL_CLOSE    2u

typedef struct gfx_window_controls {
    gfx_widget_t base;
    uint8 maximized;
    uint8 hover_action;
    uint8 pressed_action;
    uint8 reserved;
    gfx_rect_t maximize_rect;
    gfx_rect_t close_rect;
    gfx_window_control_fn on_action;
} gfx_window_controls_t;

void gfx_window_controls_init(gfx_window_controls_t* controls, uint32 id,
                              uint8 maximized,
                              gfx_window_control_fn on_action,
                              void* user_data);
void gfx_window_controls_set_maximized(gfx_window_controls_t* controls,
                                       uint8 maximized);

/* Offscreen selftest; logs "GUI: widget selftest PASS" on success. */
int gfx_widget_selftest(void);

#endif /* GFX_WIDGET_H */
