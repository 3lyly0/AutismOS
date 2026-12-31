#include "wm.h"
#include "gfx_scene.h"
#include "graphics.h"
#include "string.h"
#include "video.h"
#include "gfx_alloc.h"
#include "keyboard.h"

extern volatile uint64 g_timer_ticks;

/*
 * Window manager implementation.
 *
 * Window slots are stable; g_wm.order stores the active slots from back to
 * front.  Every active window owns two retained surfaces (client + transparent
 * chrome) and two scene nodes placed at base + 2*z / base + 2*z + 1.  All
 * allocations, drawing, scene edits, and callbacks execute in main-loop
 * context; IRQ code only enqueues input for the shell.
 */

typedef struct wm_state {
    uint8 active;
    uint8 reserved0[3];
    gfx_scene_t* scene;
    uint32 base_index;
    sint32 ws_x;
    sint32 ws_y;
    uint32 ws_w;
    uint32 ws_h;
    gfx_layout_t layout;
    wm_window_t windows[WM_MAX_WINDOWS];
    uint32 order[WM_MAX_WINDOWS];
    uint32 order_count;
    uint32 next_id;
    wm_change_fn change_cb;
    void* change_user;
    char status[32];

    uint8 capture_active;
    uint8 capture_region;
    uint8 capture_dragging;
    uint8 reserved1;
    uint32 capture_id;
    uint32 capture_gen;
    sint32 drag_offset_x;
    sint32 drag_offset_y;
    sint32 capture_press_x;
    sint32 capture_press_y;
    uint32 capture_origin_w;
    uint32 capture_origin_h;
} wm_state_t;

static wm_state_t g_wm;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static void wm_print_u32(uint32 value) {
    char buf[16];
    char tmp[12];
    uint32 n = 0;
    uint32 pos = 0;
    if (value == 0) {
        tmp[n++] = '0';
    } else {
        while (value != 0 && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (value % 10u));
            value /= 10u;
        }
    }
    while (n > 0 && pos + 1u < sizeof(buf)) {
        buf[pos++] = tmp[--n];
    }
    buf[pos] = '\0';
    debug_print(buf);
}

static void wm_print_s32(sint32 value) {
    if (value < 0) {
        debug_print("-");
        uint32 mag = (uint32)(-(value + 1)) + 1u;
        wm_print_u32(mag);
    } else {
        wm_print_u32((uint32)value);
    }
}

static void wm_log_prefix(const char* tag) {
    debug_print("[wm] ");
    debug_print(tag);
}

static uint32 wm_border(void) {
    return g_wm.layout.border ? g_wm.layout.border : 1u;
}

static uint32 wm_titlebar_height(void) {
    return g_wm.layout.titlebar_height ? g_wm.layout.titlebar_height : 24u;
}

static uint32 wm_min_width_default(void) {
    return g_wm.layout.min_window_width ? g_wm.layout.min_window_width : 160u;
}

static uint32 wm_min_height_default(void) {
    return g_wm.layout.min_window_height ? g_wm.layout.min_window_height : 120u;
}

static uint32 wm_padding(void) {
    return g_wm.layout.padding ? g_wm.layout.padding : 8u;
}

static uint32 wm_padding_small(void) {
    return g_wm.layout.padding_small ? g_wm.layout.padding_small : 4u;
}

static int wm_point_in_rect(sint32 x, sint32 y, sint32 rx, sint32 ry,
                            uint32 rw, uint32 rh) {
    return rw != 0 && rh != 0 && x >= rx && y >= ry &&
           (uint64)(x - rx) < (uint64)rw && (uint64)(y - ry) < (uint64)rh;
}

static int wm_rect_contains(sint32 x, sint32 y, const gfx_rect_t* r) {
    return r && wm_point_in_rect(x, y, r->x, r->y, r->w, r->h);
}

static void wm_notify_change(void) {
    if (g_wm.change_cb) {
        g_wm.change_cb(g_wm.change_user);
    }
}

static void wm_copy_text(char* dst, uint32 cap, const char* src) {
    if (!dst || cap == 0) {
        return;
    }
    uint32 i = 0;
    if (src) {
        while (i + 1u < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static int wm_text_equal(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void wm_set_status_internal(const char* text) {
    char next[sizeof(g_wm.status)];
    wm_copy_text(next, sizeof(next), text ? text : "");
    if (wm_text_equal(g_wm.status, next)) {
        return;
    }
    wm_copy_text(g_wm.status, sizeof(g_wm.status), next);
    wm_notify_change();
}

const char* wm_status_text(void) {
    return g_wm.status[0] ? g_wm.status : "GUI shell";
}

void wm_set_status_text(const char* text) {
    wm_set_status_internal(text);
}

static int wm_validate_ptr(const wm_window_t* w) {
    if (!w || !g_wm.active) {
        return 0;
    }
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        if (&g_wm.windows[i] == w) {
            return w->id != 0 && !w->close_requested;
        }
    }
    return 0;
}

static wm_window_t* wm_find_by_id_gen(uint32 id, uint32 gen) {
    if (id == 0) {
        return NULL;
    }
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        wm_window_t* w = &g_wm.windows[i];
        if (w->id == id && w->generation == gen && !w->close_requested) {
            return w;
        }
    }
    return NULL;
}

wm_window_t* wm_window_by_id(uint32 id) {
    if (id == 0) {
        return NULL;
    }
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        wm_window_t* w = &g_wm.windows[i];
        if (w->id == id && !w->close_requested) {
            return w;
        }
    }
    return NULL;
}

static uint32 wm_slot_index(const wm_window_t* w) {
    if (!w) {
        return WM_MAX_WINDOWS;
    }
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        if (&g_wm.windows[i] == w) {
            return i;
        }
    }
    return WM_MAX_WINDOWS;
}

static uint32 wm_order_index(uint32 slot) {
    for (uint32 i = 0; i < g_wm.order_count; i++) {
        if (g_wm.order[i] == slot) {
            return i;
        }
    }
    return g_wm.order_count;
}

static void wm_order_raise(uint32 slot) {
    uint32 idx = wm_order_index(slot);
    if (idx >= g_wm.order_count || idx + 1u == g_wm.order_count) {
        return;
    }
    for (uint32 i = idx; i + 1u < g_wm.order_count; i++) {
        g_wm.order[i] = g_wm.order[i + 1u];
    }
    g_wm.order[g_wm.order_count - 1u] = slot;
}

static void wm_order_remove(uint32 slot) {
    uint32 idx = wm_order_index(slot);
    if (idx >= g_wm.order_count) {
        return;
    }
    for (uint32 i = idx; i + 1u < g_wm.order_count; i++) {
        g_wm.order[i] = g_wm.order[i + 1u];
    }
    g_wm.order_count--;
}

wm_window_t* wm_window_by_index(uint32 index) {
    if (index >= g_wm.order_count) {
        return NULL;
    }
    uint32 slot = g_wm.order[index];
    if (slot >= WM_MAX_WINDOWS) {
        return NULL;
    }
    wm_window_t* w = &g_wm.windows[slot];
    return w->id ? w : NULL;
}

uint32 wm_window_count(void) {
    return g_wm.order_count;
}

uint32 wm_focused_id(void) {
    wm_window_t* w = wm_focused();
    return w ? w->id : 0;
}

void wm_get_stats(wm_stats_t* out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_wm.windows[i].id != 0) {
            out->window_count++;
        }
    }
    out->focused_id = wm_focused_id();
    uint32 n = g_wm.order_count;
    if (n > WM_MAX_WINDOWS) {
        n = WM_MAX_WINDOWS;
    }
    out->order_count = n;
    for (uint32 i = 0; i < n; i++) {
        uint32 slot = g_wm.order[i];
        if (slot < WM_MAX_WINDOWS) {
            out->order_ids[i] = g_wm.windows[slot].id;
        }
    }
}

wm_window_t* wm_focused(void) {
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        wm_window_t* w = &g_wm.windows[i];
        if (w->id && w->focused && !w->close_requested) {
            return w;
        }
    }
    return NULL;
}

uint32 wm_z_index(const wm_window_t* w) {
    if (!wm_validate_ptr(w)) {
        return 0;
    }
    uint32 idx = wm_order_index(wm_slot_index(w));
    return idx < g_wm.order_count ? idx + 1u : 0u;
}

/* ------------------------------------------------------------------ */
/* Geometry helpers                                                   */
/* ------------------------------------------------------------------ */

void wm_get_outer_rect(const wm_window_t* w, gfx_rect_t* out) {
    if (!out) {
        return;
    }
    if (!w) {
        *out = gfx_rect_make(0, 0, 0, 0);
        return;
    }
    *out = gfx_rect_make((sint32)w->x, (sint32)w->y, w->width, w->height);
}

uint32 wm_client_width(const wm_window_t* w) {
    if (!w) return 0;
    uint32 b = wm_border();
    if (w->width <= b * 2u) return 0;
    return w->width - b * 2u;
}

uint32 wm_client_height(const wm_window_t* w) {
    if (!w) return 0;
    uint32 tb = wm_titlebar_height();
    uint32 b = wm_border();
    if (w->height <= tb + b) return 0;
    return w->height - tb - b;
}

void wm_get_client_origin(const wm_window_t* w, sint32* x, sint32* y) {
    if (!w) {
        if (x) *x = 0;
        if (y) *y = 0;
        return;
    }
    uint32 b = wm_border();
    uint32 tb = wm_titlebar_height();
    if (x) *x = (sint32)w->x + (sint32)b;
    if (y) *y = (sint32)w->y + (sint32)tb;
}

void wm_get_client_rect(const wm_window_t* w, gfx_rect_t* out) {
    if (!out) {
        return;
    }
    if (!w) {
        *out = gfx_rect_make(0, 0, 0, 0);
        return;
    }
    sint32 ox = 0, oy = 0;
    wm_get_client_origin(w, &ox, &oy);
    *out = gfx_rect_make(ox, oy, wm_client_width(w), wm_client_height(w));
}

void wm_invalidate_client(wm_window_t* w) {
    if (wm_validate_ptr(w)) {
        w->client_dirty = 1;
        w->client_rect_count = 0;
    }
}

void wm_invalidate_client_rect(wm_window_t* w, gfx_rect_t rect) {
    if (!wm_validate_ptr(w) || gfx_rect_empty(rect)) {
        return;
    }
    if (w->client_dirty) {
        return;
    }
    if (!w->on_draw) {
        w->client_dirty = 1;
        w->client_rect_count = 0;
        return;
    }
    sint64 x0 = rect.x < 0 ? 0 : rect.x;
    sint64 y0 = rect.y < 0 ? 0 : rect.y;
    sint64 x1 = (sint64)rect.x + (sint64)rect.w;
    sint64 y1 = (sint64)rect.y + (sint64)rect.h;
    sint64 sw = (sint64)w->client_surface.width;
    sint64 sh = (sint64)w->client_surface.height;
    if (x1 > sw) x1 = sw;
    if (y1 > sh) y1 = sh;
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    if (w->client_rect_count >= WM_MAX_CLIENT_RECTS) {
        w->client_dirty = 1;
        w->client_rect_count = 0;
        return;
    }
    w->client_rects[w->client_rect_count++] =
        gfx_rect_make((sint32)x0, (sint32)y0,
                      (uint32)(x1 - x0), (uint32)(y1 - y0));
}

static void wm_harvest_client_damage(wm_window_t* w) {
    if (!wm_validate_ptr(w)) {
        return;
    }
    if (w->client_dirty) {
        gfx_damage_clear(&w->client_damage);
        return;
    }
    if (w->client_damage.full) {
        wm_invalidate_client(w);
        gfx_damage_clear(&w->client_damage);
        return;
    }
    uint32 count = w->client_damage.count;
    if (count > GFX_DAMAGE_MAX_RECTS) {
        count = GFX_DAMAGE_MAX_RECTS;
    }
    for (uint32 i = 0; i < count; i++) {
        wm_invalidate_client_rect(w, w->client_damage.rects[i]);
    }
    gfx_damage_clear(&w->client_damage);
}

void wm_invalidate_chrome(wm_window_t* w) {
    if (wm_validate_ptr(w)) {
        w->chrome_dirty = 1;
    }
}

static void wm_controls_layout(wm_window_t* w) {
    if (!w || !w->controls_tree.root) {
        return;
    }
    uint32 titlebar = wm_titlebar_height();
    if (w->height != 0 && titlebar > w->height) {
        titlebar = w->height;
    }
    if (titlebar == 0) {
        titlebar = 1;
    }
    if (w->controls_tree.surface != &w->chrome_surface) {
        gfx_widget_tree_set_surface(&w->controls_tree, &w->chrome_surface);
    }
    gfx_window_controls_set_maximized(&w->controls,
        (w->flags & WM_WINDOW_FLAG_MAXIMIZED) ? 1u : 0u);
    gfx_widget_tree_relayout(&w->controls_tree,
                             gfx_rect_make(0, 0, w->width ? w->width : 1u,
                                           titlebar),
                             gfx_theme_get(), &g_wm.layout);
}

static void wm_log_alloc_fail(uint32 id, uint32 width, uint32 height) {
    wm_log_prefix("resize alloc failed id=");
    wm_print_u32(id);
    debug_print(" w=");
    wm_print_u32(width);
    debug_print(" h=");
    wm_print_u32(height);
    debug_print("\n");
    gfx_alloc_log("alloc-failed");
    wm_set_status_internal("Resize failed");
}

/*
 * Atomically allocate replacement client/chrome surfaces and switch geometry.
 * On allocation failure the old geometry and surfaces remain untouched.
 */
static int wm_apply_geometry(wm_window_t* w, sint32 nx, sint32 ny,
                             uint32 nw, uint32 nh) {
    if (!w || nw == 0 || nh == 0) {
        return -1;
    }
    uint32 b = wm_border();
    uint32 tb = wm_titlebar_height();
    uint32 new_cw = nw > b * 2u ? nw - b * 2u : 0u;
    uint32 new_ch = nh > tb + b ? nh - tb - b : 0u;
    if (new_cw == 0 || new_ch == 0) {
        return -1;
    }
    uint32 old_cw = w->client_surface.width;
    uint32 old_ch = w->client_surface.height;
    uint8 size_changed = (nw != w->width || nh != w->height ||
                          new_cw != old_cw || new_ch != old_ch);
    if (!size_changed) {
        w->x = (uint32)nx;
        w->y = (uint32)ny;
        return 0;
    }

    gfx_surface_t nc;
    gfx_surface_t nhc;
    memset(&nc, 0, sizeof(nc));
    memset(&nhc, 0, sizeof(nhc));
    if (gfx_surface_alloc(&nc, new_cw, new_ch) != 0) {
        wm_log_alloc_fail(w->id, nw, nh);
        return -1;
    }
    if (gfx_surface_alloc(&nhc, nw, nh) != 0) {
        gfx_surface_free(&nc);
        wm_log_alloc_fail(w->id, nw, nh);
        return -1;
    }

    /* Remember old allocations by value before swapping and freeing. */
    gfx_surface_t old_client = w->client_surface;
    gfx_surface_t old_chrome = w->chrome_surface;
    uint8 client_resized = (new_cw != old_cw || new_ch != old_ch);

    w->x = (uint32)nx;
    w->y = (uint32)ny;
    w->width = nw;
    w->height = nh;
    w->client_surface = nc;
    w->chrome_surface = nhc;
    gfx_damage_init(&w->client_damage, gfx_rect_make(0, 0, new_cw, new_ch));
    gfx_surface_attach_damage(&w->client_surface, &w->client_damage);
    gfx_damage_init(&w->chrome_damage, gfx_rect_make(0, 0, nw, nh));
    gfx_surface_attach_damage(&w->chrome_surface, &w->chrome_damage);

    gfx_surface_free(&old_client);
    gfx_surface_free(&old_chrome);

    wm_controls_layout(w);
    w->client_rect_count = 0;
    w->client_dirty = 1;
    w->chrome_dirty = 1;
    if (client_resized && w->on_resize) {
        w->on_resize(w, new_cw, new_ch);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Surface drawing                                                    */
/* ------------------------------------------------------------------ */

static void wm_draw_client(wm_window_t* w) {
    if (!w || !w->client_surface.pixels) {
        return;
    }
    gfx_surface_t* s = &w->client_surface;
    if (s->damage != &w->client_damage) {
        gfx_surface_attach_damage(s, &w->client_damage);
    }
    gfx_surface_reset_clip(s);
    const gfx_theme_t* theme = gfx_theme_get();
    gfx_color_t bg = theme ? theme->colors.background : GFX_COLOR_BLACK;
    gfx_fill(s, gfx_rect_make(0, 0, s->width, s->height), bg);

    if (w->on_draw) {
        w->on_draw(w, s);
    } else if (w->draw_content) {
        sint32 ox = 0, oy = 0;
        wm_get_client_origin(w, &ox, &oy);
        graphics_set_target(s, ox, oy);
        w->draw_content(w);
        graphics_reset_target();
    }
    gfx_surface_reset_clip(s);
    gfx_surface_mark_all_dirty(s);
    w->client_dirty = 0;
    w->client_rect_count = 0;
}

static void wm_draw_client_rects(wm_window_t* w) {
    if (!w || !w->client_surface.pixels) {
        if (w) w->client_rect_count = 0;
        return;
    }
    gfx_surface_t* s = &w->client_surface;
    if (s->damage != &w->client_damage) {
        gfx_surface_attach_damage(s, &w->client_damage);
    }
    const gfx_theme_t* theme = gfx_theme_get();
    gfx_color_t bg = theme ? theme->colors.background : GFX_COLOR_BLACK;
    uint32 count = w->client_rect_count;
    if (count > WM_MAX_CLIENT_RECTS) {
        count = WM_MAX_CLIENT_RECTS;
    }
    for (uint32 i = 0; i < count; i++) {
        gfx_rect_t r = w->client_rects[i];
        if (gfx_rect_empty(r)) {
            continue;
        }
        gfx_surface_set_clip(s, r);
        gfx_fill(s, r, bg);
        if (w->on_draw) {
            w->on_draw(w, s);
        }
        gfx_surface_reset_clip(s);
    }
    w->client_rect_count = 0;
}

static void wm_draw_chrome(wm_window_t* w) {
    if (!w || !w->chrome_surface.pixels) {
        return;
    }
    gfx_surface_t* s = &w->chrome_surface;
    if (s->damage != &w->chrome_damage) {
        gfx_surface_attach_damage(s, &w->chrome_damage);
    }
    /* Transparent chrome: clear alpha to zero so only chrome pixels show. */
    memset(s->pixels, 0, (size_t)s->width * (size_t)s->height *
                         sizeof(gfx_color_t));
    gfx_surface_reset_clip(s);
    const gfx_theme_t* theme = gfx_theme_get();
    if (!theme) {
        return;
    }
    uint32 ww = w->width;
    uint32 wh = w->height;
    uint32 titlebar = wm_titlebar_height();
    if (titlebar > wh) titlebar = wh;

    if (titlebar > 0) {
        gfx_color_t tc = w->focused ? theme->colors.titlebar_active
                                    : theme->colors.titlebar_inactive;
        gfx_fill(s, gfx_rect_make(0, 0, ww, titlebar), tc);
    }
    gfx_stroke_rect(s, gfx_rect_make(0, 0, ww, wh),
                    w->focused ? theme->colors.accent : theme->colors.border);
    if (titlebar > 0) {
        gfx_hline(s, 0, (sint32)titlebar - 1u, ww, theme->colors.border);
    }

    const gfx_layout_t* L = &g_wm.layout;
    uint32 scale = L->font_scale ? L->font_scale : 1u;
    uint32 pad = wm_padding();
    uint32 size = L->close_button_size ? L->close_button_size : 14u;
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

    uint32 grip = L->resize_grip_size ? L->resize_grip_size : 12u;
    uint32 gp = wm_padding_small();
    if ((w->flags & WM_WINDOW_FLAG_RESIZABLE) &&
        !(w->flags & WM_WINDOW_FLAG_MAXIMIZED) &&
        grip > 1u && ww > grip + gp && wh > grip + gp) {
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

    wm_controls_layout(w);
    gfx_widget_tree_draw(&w->controls_tree, s, theme, L);
    gfx_surface_reset_clip(s);
    gfx_surface_mark_all_dirty(s);
    w->chrome_dirty = 0;
}

/* ------------------------------------------------------------------ */
/* Initialization, layout and theme                                   */
/* ------------------------------------------------------------------ */

int wm_init(gfx_scene_t* scene, uint32 base_index, sint32 workspace_x,
            sint32 workspace_y, uint32 workspace_w, uint32 workspace_h,
            const gfx_layout_t* layout) {
    if (!scene) {
        return -1;
    }
    memset(&g_wm, 0, sizeof(g_wm));
    g_wm.scene = scene;
    g_wm.base_index = base_index;
    g_wm.ws_x = workspace_x;
    g_wm.ws_y = workspace_y;
    g_wm.ws_w = workspace_w;
    g_wm.ws_h = workspace_h;
    if (layout) {
        g_wm.layout = *layout;
    }
    if (g_wm.layout.titlebar_height == 0) g_wm.layout.titlebar_height = 24u;
    if (g_wm.layout.border == 0) g_wm.layout.border = 1u;
    if (g_wm.layout.min_window_width == 0) g_wm.layout.min_window_width = 160u;
    if (g_wm.layout.min_window_height == 0) g_wm.layout.min_window_height = 120u;
    if (g_wm.layout.padding == 0) g_wm.layout.padding = 8u;
    if (g_wm.layout.padding_small == 0) g_wm.layout.padding_small = 4u;
    if (g_wm.layout.font_scale == 0) g_wm.layout.font_scale = 1u;
    if (g_wm.layout.close_button_size == 0) g_wm.layout.close_button_size = 14u;
    if (g_wm.layout.resize_grip_size == 0) g_wm.layout.resize_grip_size = 12u;
    if (g_wm.layout.controls_gap == 0) g_wm.layout.controls_gap = 4u;
    g_wm.next_id = 1;
    g_wm.status[0] = '\0';
    g_wm.active = 1;
    return 0;
}

void wm_shutdown(void) {
    gfx_scene_t* scene = g_wm.scene;
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        wm_window_t* w = &g_wm.windows[i];
        if (w->id == 0) continue;
        if (scene) {
            if (w->client_node) (void)gfx_scene_remove(scene, w->client_node);
            if (w->chrome_node) (void)gfx_scene_remove(scene, w->chrome_node);
        }
        if (w->client_surface.pixels) gfx_surface_free(&w->client_surface);
        if (w->chrome_surface.pixels) gfx_surface_free(&w->chrome_surface);
    }
    memset(&g_wm, 0, sizeof(g_wm));
}

uint8 wm_available(void) {
    return g_wm.active && g_wm.scene != NULL;
}

void wm_set_change_callback(wm_change_fn callback, void* user_data) {
    g_wm.change_cb = callback;
    g_wm.change_user = user_data;
}

void wm_set_workspace(sint32 x, sint32 y, uint32 w, uint32 h) {
    g_wm.ws_x = x;
    g_wm.ws_y = y;
    g_wm.ws_w = w;
    g_wm.ws_h = h;
}

void wm_set_layout(const gfx_layout_t* layout) {
    if (!layout) return;
    g_wm.layout = *layout;
    if (g_wm.layout.titlebar_height == 0) g_wm.layout.titlebar_height = 24u;
    if (g_wm.layout.border == 0) g_wm.layout.border = 1u;
    if (g_wm.layout.min_window_width == 0) g_wm.layout.min_window_width = 160u;
    if (g_wm.layout.min_window_height == 0) g_wm.layout.min_window_height = 120u;
    if (g_wm.layout.padding == 0) g_wm.layout.padding = 8u;
    if (g_wm.layout.padding_small == 0) g_wm.layout.padding_small = 4u;
    if (g_wm.layout.font_scale == 0) g_wm.layout.font_scale = 1u;
    if (g_wm.layout.close_button_size == 0) g_wm.layout.close_button_size = 14u;
    if (g_wm.layout.resize_grip_size == 0) g_wm.layout.resize_grip_size = 12u;
    if (g_wm.layout.controls_gap == 0) g_wm.layout.controls_gap = 4u;
}

void wm_apply_theme(void) {
    if (!g_wm.active) return;
    for (uint32 oi = 0; oi < g_wm.order_count; oi++) {
        uint32 slot = g_wm.order[oi];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (w->id == 0) continue;
        uint32 minw = wm_min_width_default();
        uint32 minh = wm_min_height_default();
        if (w->min_width < minw) w->min_width = minw;
        if (w->min_height < minh) w->min_height = minh;
        (void)wm_apply_geometry(w, (sint32)w->x, (sint32)w->y,
                                w->width, w->height);
        wm_controls_layout(w);
        w->chrome_dirty = 1;
        w->client_rect_count = 0;
        w->client_dirty = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Client callbacks and event dispatch                                */
/* ------------------------------------------------------------------ */

static void wm_client_pointer(wm_window_t* w, uint32 type, sint32 sx,
                              sint32 sy, uint32 buttons, sint32 wheel,
                              int clamp_to_client) {
    if (!w) return;
    gfx_rect_t cr;
    wm_get_client_rect(w, &cr);
    if (cr.w == 0 || cr.h == 0) return;
    if (!clamp_to_client &&
        !wm_point_in_rect(sx, sy, cr.x, cr.y, cr.w, cr.h)) {
        return;
    }
    sint32 lx = sx - cr.x;
    sint32 ly = sy - cr.y;
    if (lx < 0) lx = 0;
    if (ly < 0) ly = 0;
    if ((uint32)lx >= cr.w) lx = (sint32)cr.w - 1;
    if ((uint32)ly >= cr.h) ly = (sint32)cr.h - 1;

    gfx_event_t ev;
    gfx_event_init_pointer(&ev, type, lx, ly, buttons, wheel);
    int widget_handled = 0;
    if (w->widget_tree && w->widget_tree->root) {
        if (w->widget_tree->surface != &w->client_surface) {
            gfx_widget_tree_set_surface(w->widget_tree, &w->client_surface);
        }
        if (gfx_widget_tree_dispatch(w->widget_tree, &ev)) {
            widget_handled = 1;
        }
    }
    int app_handled = 0;
    if (w->on_event && w->on_event(w, &ev)) {
        app_handled = 1;
    }
    if (w->handle_mouse) {
        w->handle_mouse(w, lx, ly, (uint8)buttons);
        app_handled = 1;
    }
    if (app_handled) {
        w->client_dirty = 1;
    } else if (widget_handled) {
        wm_harvest_client_damage(w);
    }
}

static uint32 wm_keycode_from_char(char key) {
    switch (key) {
        case 27: return GFX_KEY_ESCAPE;
        case '\t':
        case KB_KEY_TAB: return GFX_KEY_TAB;
        case '\n':
        case '\r': return GFX_KEY_ENTER;
        case '\b': return GFX_KEY_BACKSPACE;
        case ' ': return GFX_KEY_SPACE;
        case KB_KEY_UP: return GFX_KEY_UP;
        case KB_KEY_DOWN: return GFX_KEY_DOWN;
        case KB_KEY_LEFT: return GFX_KEY_LEFT;
        case KB_KEY_RIGHT: return GFX_KEY_RIGHT;
        default: return GFX_KEY_NONE;
    }
}

int wm_dispatch_key(wm_window_t* w, char key) {
    if (!wm_validate_ptr(w) || key == 0) {
        return 0;
    }
    gfx_event_t ev;
    gfx_event_init_key(&ev, GFX_EVENT_KEY_DOWN, wm_keycode_from_char(key),
                       0, key);
    int widget_handled = 0;
    if (w->widget_tree && w->widget_tree->root) {
        if (w->widget_tree->surface != &w->client_surface) {
            gfx_widget_tree_set_surface(w->widget_tree, &w->client_surface);
        }
        if (gfx_widget_tree_dispatch(w->widget_tree, &ev)) {
            widget_handled = 1;
        }
    }
    int app_handled = 0;
    if (w->on_event && w->on_event(w, &ev)) {
        app_handled = 1;
    }
    if (w->handle_key) {
        w->handle_key(w, key);
        app_handled = 1;
    }
    if (app_handled) {
        w->client_dirty = 1;
    } else if (widget_handled) {
        wm_harvest_client_damage(w);
    }
    return widget_handled || app_handled;
}

/* ------------------------------------------------------------------ */
/* Window lifecycle                                                   */
/* ------------------------------------------------------------------ */

static int wm_focus_internal(wm_window_t* w, uint8 log_focus) {
    if (!wm_validate_ptr(w) || w->minimized || !w->visible) {
        return 0;
    }
    uint32 slot = wm_slot_index(w);
    if (slot >= WM_MAX_WINDOWS) return 0;
    uint32 idx = wm_order_index(slot);
    int raised = (idx < g_wm.order_count && idx + 1u != g_wm.order_count) ||
                 idx >= g_wm.order_count;
    wm_order_raise(slot);
    int focus_changed = 0;
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        wm_window_t* s = &g_wm.windows[i];
        if (s->id == 0 || s == w) continue;
        if (s->focused) {
            s->focused = 0;
            s->chrome_dirty = 1;
            focus_changed = 1;
        }
    }
    if (!w->focused) {
        w->focused = 1;
        w->chrome_dirty = 1;
        focus_changed = 1;
    }
    if (focus_changed || raised) {
        if (log_focus) {
            wm_log_prefix("focus id=");
            wm_print_u32(w->id);
            debug_print("\n");
        }
        return 1;
    }
    return 0;
}

static void wm_controls_action(gfx_widget_t* widget, uint32 action,
                               void* user_data) {
    (void)widget;
    wm_window_t* w = (wm_window_t*)user_data;
    if (!wm_validate_ptr(w)) {
        return;
    }
    if (action == GFX_WINDOW_CONTROL_CLOSE) {
        (void)wm_close_window(w->id);
    } else if (action == GFX_WINDOW_CONTROL_MAXIMIZE) {
        (void)wm_toggle_maximize(w);
    }
}

wm_window_t* wm_create_window(const char* title, uint32 x, uint32 y,
                              uint32 w, uint32 h) {
    if (!g_wm.active || !g_wm.scene || g_wm.order_count >= WM_MAX_WINDOWS) {
        return NULL;
    }
    uint32 slot = WM_MAX_WINDOWS;
    for (uint32 i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_wm.windows[i].id == 0) {
            slot = i;
            break;
        }
    }
    if (slot >= WM_MAX_WINDOWS) {
        return NULL;
    }
    wm_window_t* win = &g_wm.windows[slot];
    memset(win, 0, sizeof(*win));
    /* Use a monotonic id and seed the generation from it so stale
     * id/generation handles cannot alias a reused slot. */
    win->id = g_wm.next_id++;
    if (g_wm.next_id == 0) g_wm.next_id = 1;
    win->generation = win->id;
    win->min_width = wm_min_width_default();
    win->min_height = wm_min_height_default();
    win->flags = WM_WINDOW_FLAG_VISIBLE | WM_WINDOW_FLAG_DRAGGABLE |
                 WM_WINDOW_FLAG_RESIZABLE;
    win->visible = 1;
    win->state = WM_WINDOW_STATE_NORMAL;
    wm_copy_text(win->title, sizeof(win->title), title ? title : "");

    sint32 min_w = (sint32)win->min_width;
    sint32 min_h = (sint32)win->min_height;
    sint32 max_w = g_wm.ws_x + (sint32)g_wm.ws_w;
    sint32 max_h = g_wm.ws_y + (sint32)g_wm.ws_h;
    if ((sint32)w < min_w) w = (uint32)min_w;
    if ((sint32)h < min_h) h = (uint32)min_h;
    if ((sint32)w > (sint32)g_wm.ws_w && g_wm.ws_w > 0) w = g_wm.ws_w;
    if ((sint32)h > (sint32)g_wm.ws_h && g_wm.ws_h > 0) h = g_wm.ws_h;
    if (w < win->min_width) w = win->min_width;
    if (h < win->min_height) h = win->min_height;
    if ((sint32)x < g_wm.ws_x) x = (uint32)g_wm.ws_x;
    if ((sint32)y < g_wm.ws_y) y = (uint32)g_wm.ws_y;
    if ((sint32)x + (sint32)w > max_w) {
        sint32 nx = max_w - (sint32)w;
        if (nx < g_wm.ws_x) nx = g_wm.ws_x;
        x = (uint32)nx;
    }
    if ((sint32)y + (sint32)wm_titlebar_height() > max_h) {
        sint32 ny = max_h - (sint32)wm_titlebar_height();
        if (ny < g_wm.ws_y) ny = g_wm.ws_y;
        y = (uint32)ny;
    }
    win->x = x;
    win->y = y;
    win->width = w;
    win->height = h;

    uint32 cw = wm_client_width(win);
    uint32 ch = wm_client_height(win);
    if (cw == 0 || ch == 0) {
        memset(win, 0, sizeof(*win));
        return NULL;
    }
    if (gfx_surface_alloc(&win->client_surface, cw, ch) != 0) {
        memset(win, 0, sizeof(*win));
        return NULL;
    }
    gfx_damage_init(&win->client_damage, gfx_rect_make(0, 0, cw, ch));
    gfx_surface_attach_damage(&win->client_surface, &win->client_damage);
    if (gfx_surface_alloc(&win->chrome_surface, w, h) != 0) {
        gfx_surface_free(&win->client_surface);
        memset(win, 0, sizeof(*win));
        return NULL;
    }
    gfx_damage_init(&win->chrome_damage, gfx_rect_make(0, 0, w, h));
    gfx_surface_attach_damage(&win->chrome_surface, &win->chrome_damage);

    gfx_window_controls_init(&win->controls, 100u, 0u,
                             wm_controls_action, win);
    gfx_widget_tree_init(&win->controls_tree, &win->controls.base,
                         &win->chrome_surface);
    wm_controls_layout(win);
    win->client_dirty = 1;
    win->chrome_dirty = 1;
    win->client_node = 0;
    win->chrome_node = 0;

    g_wm.order[g_wm.order_count++] = slot;
    wm_log_prefix("create id=");
    wm_print_u32(win->id);
    debug_print(" title=");
    debug_print(win->title);
    debug_print("\n");
    (void)wm_focus_internal(win, 1u);
    wm_notify_change();
    gfx_alloc_log("create");
    return win;
}

int wm_close_window(uint32 id) {
    if (!g_wm.active || id == 0) {
        return -1;
    }
    wm_window_t* w = wm_window_by_id(id);
    if (!w || w->close_requested) {
        return -1;
    }
    uint32 slot = wm_slot_index(w);
    if (slot >= WM_MAX_WINDOWS) {
        return -1;
    }
    uint32 gen = w->generation;
    w->close_requested = 1;
    if (g_wm.capture_active && g_wm.capture_id == id &&
        g_wm.capture_gen == gen) {
        g_wm.capture_active = 0;
        g_wm.capture_id = 0;
        g_wm.capture_gen = 0;
        g_wm.capture_region = WM_HIT_NONE;
        g_wm.capture_dragging = 0;
    }
    if (w->on_close) {
        w->on_close(w);
    }
    /* The callback may have closed another window; revalidate this slot. */
    w = &g_wm.windows[slot];
    if (w->id != id || w->generation != gen) {
        return -1;
    }
    gfx_scene_t* scene = g_wm.scene;
    if (scene) {
        if (w->client_node) {
            (void)gfx_scene_remove(scene, w->client_node);
            w->client_node = 0;
        }
        if (w->chrome_node) {
            (void)gfx_scene_remove(scene, w->chrome_node);
            w->chrome_node = 0;
        }
    }
    if (w->client_surface.pixels) {
        gfx_surface_free(&w->client_surface);
    }
    if (w->chrome_surface.pixels) {
        gfx_surface_free(&w->chrome_surface);
    }
    uint8 was_focused = w->focused;
    wm_order_remove(slot);
    memset(w, 0, sizeof(*w));

    wm_log_prefix("close id=");
    wm_print_u32(id);
    debug_print("\n");
    gfx_alloc_log("close");

    if (was_focused) {
        for (sint32 i = (sint32)g_wm.order_count - 1; i >= 0; i--) {
            uint32 s = g_wm.order[i];
            if (s >= WM_MAX_WINDOWS) continue;
            wm_window_t* cand = &g_wm.windows[s];
            if (cand->id && !cand->minimized && cand->visible) {
                (void)wm_focus_internal(cand, 1u);
                break;
            }
        }
    }
    wm_notify_change();
    return 0;
}

wm_hit_region_t wm_hit_test_window(const wm_window_t* w, sint32 x, sint32 y) {
    if (!wm_validate_ptr(w) || !w->visible || w->minimized) {
        return WM_HIT_NONE;
    }
    if (!wm_point_in_rect(x, y, (sint32)w->x, (sint32)w->y,
                          w->width, w->height)) {
        return WM_HIT_NONE;
    }
    sint32 lx = x - (sint32)w->x;
    sint32 ly = y - (sint32)w->y;
    uint32 titlebar = wm_titlebar_height();
    if (titlebar > w->height) titlebar = w->height;
    if (ly >= 0 && (uint32)ly < titlebar) {
        if (wm_rect_contains(lx, ly, &w->controls.close_rect)) {
            return WM_HIT_CLOSE;
        }
        if (wm_rect_contains(lx, ly, &w->controls.maximize_rect)) {
            return WM_HIT_MAXIMIZE;
        }
        return WM_HIT_TITLEBAR;
    }
    if ((w->flags & WM_WINDOW_FLAG_RESIZABLE) &&
        !(w->flags & WM_WINDOW_FLAG_MAXIMIZED)) {
        uint32 grip = g_wm.layout.resize_grip_size ?
                      g_wm.layout.resize_grip_size : 12u;
        uint32 gp = wm_padding_small();
        if (grip > 1u && w->width > grip + gp && w->height > grip + gp) {
            sint32 gx = (sint32)(w->width - grip - gp);
            sint32 gy = (sint32)(w->height - grip - gp);
            if (wm_point_in_rect(lx, ly, gx, gy, grip + gp, grip + gp)) {
                return WM_HIT_RESIZE;
            }
        }
        uint32 edge = wm_border() + gp;
        if (edge > 1u && w->width > edge && w->height > edge) {
            if ((uint32)lx >= w->width - edge ||
                (uint32)ly >= w->height - edge) {
                return WM_HIT_RESIZE;
            }
        }
    }
    return WM_HIT_CLIENT;
}

wm_hit_region_t wm_hit_test(sint32 x, sint32 y, uint32* out_id,
                            uint32* out_gen) {
    if (out_id) *out_id = 0;
    if (out_gen) *out_gen = 0;
    if (!g_wm.active) return WM_HIT_NONE;
    for (sint32 oi = (sint32)g_wm.order_count - 1; oi >= 0; oi--) {
        uint32 slot = g_wm.order[oi];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (!w->id || !w->visible || w->minimized || w->close_requested) {
            continue;
        }
        wm_hit_region_t hit = wm_hit_test_window(w, x, y);
        if (hit != WM_HIT_NONE) {
            if (out_id) *out_id = w->id;
            if (out_gen) *out_gen = w->generation;
            return hit;
        }
    }
    return WM_HIT_NONE;
}

int wm_focus_window(uint32 id) {
    wm_window_t* w = wm_window_by_id(id);
    if (!wm_validate_ptr(w) || w->minimized) {
        return -1;
    }
    int changed = wm_focus_internal(w, 1u);
    if (changed) {
        wm_notify_change();
    }
    return 0;
}

void wm_cycle_focus(int forward) {
    if (!g_wm.active || g_wm.order_count == 0) return;
    wm_window_t* focused = wm_focused();
    sint32 start = -1;
    if (focused) {
        uint32 slot = wm_slot_index(focused);
        start = (sint32)wm_order_index(slot);
        if (start >= (sint32)g_wm.order_count) start = -1;
    }
    if (start < 0) {
        for (sint32 i = (sint32)g_wm.order_count - 1; i >= 0; i--) {
            uint32 slot = g_wm.order[i];
            if (slot >= WM_MAX_WINDOWS) continue;
            wm_window_t* cand = &g_wm.windows[slot];
            if (cand->id && !cand->minimized && cand->visible) {
                if (wm_focus_internal(cand, 1u)) wm_notify_change();
                return;
            }
        }
        return;
    }
    for (uint32 step = 1; step <= g_wm.order_count; step++) {
        sint32 idx;
        if (forward) {
            idx = (start + (sint32)step) % (sint32)g_wm.order_count;
        } else {
            idx = (start - (sint32)step) % (sint32)g_wm.order_count;
            if (idx < 0) idx += (sint32)g_wm.order_count;
        }
        uint32 slot = g_wm.order[idx];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* cand = &g_wm.windows[slot];
        if (cand->id && !cand->minimized && cand->visible) {
            if (wm_focus_internal(cand, 1u)) wm_notify_change();
            return;
        }
    }
}

int wm_move_window(wm_window_t* w, sint32 x, sint32 y) {
    if (!wm_validate_ptr(w) || (w->flags & WM_WINDOW_FLAG_MAXIMIZED)) {
        return -1;
    }
    if (x < g_wm.ws_x) x = g_wm.ws_x;
    if (y < g_wm.ws_y) y = g_wm.ws_y;
    sint32 right = g_wm.ws_x + (sint32)g_wm.ws_w;
    sint32 bottom = g_wm.ws_y + (sint32)g_wm.ws_h;
    if (x + (sint32)w->width > right) {
        x = right - (sint32)w->width;
    }
    if (x < g_wm.ws_x) x = g_wm.ws_x;
    if (y + (sint32)wm_titlebar_height() > bottom) {
        y = bottom - (sint32)wm_titlebar_height();
    }
    if (y < g_wm.ws_y) y = g_wm.ws_y;
    if ((uint32)x == w->x && (uint32)y == w->y) {
        return 0;
    }
    w->x = (uint32)x;
    w->y = (uint32)y;
    wm_log_prefix("move id=");
    wm_print_u32(w->id);
    debug_print(" x=");
    wm_print_s32(x);
    debug_print(" y=");
    wm_print_s32(y);
    debug_print("\n");
    return 0;
}

int wm_resize_window(wm_window_t* w, uint32 width, uint32 height) {
    if (!wm_validate_ptr(w) || (w->flags & WM_WINDOW_FLAG_MAXIMIZED)) {
        return -1;
    }
    uint32 min_w = w->min_width ? w->min_width : wm_min_width_default();
    uint32 min_h = w->min_height ? w->min_height : wm_min_height_default();
    if (width < min_w) width = min_w;
    if (height < min_h) height = min_h;
    sint32 right = g_wm.ws_x + (sint32)g_wm.ws_w;
    sint32 bottom = g_wm.ws_y + (sint32)g_wm.ws_h;
    sint32 max_w = right - (sint32)w->x;
    sint32 max_h = bottom - (sint32)w->y;
    if (max_w < (sint32)min_w) max_w = (sint32)min_w;
    if (max_h < (sint32)min_h) max_h = (sint32)min_h;
    if ((sint32)width > max_w) width = (uint32)max_w;
    if ((sint32)height > max_h) height = (uint32)max_h;
    if (width < min_w) width = min_w;
    if (height < min_h) height = min_h;
    if (width == w->width && height == w->height) {
        return 0;
    }
    if (wm_apply_geometry(w, (sint32)w->x, (sint32)w->y,
                          width, height) != 0) {
        return -1;
    }
    wm_log_prefix("resize id=");
    wm_print_u32(w->id);
    debug_print(" w=");
    wm_print_u32(w->width);
    debug_print(" h=");
    wm_print_u32(w->height);
    debug_print("\n");
    gfx_alloc_log("resize");
    return 0;
}

int wm_toggle_maximize(wm_window_t* w) {
    if (!wm_validate_ptr(w) || w->minimized) {
        return -1;
    }
    if (w->flags & WM_WINDOW_FLAG_MAXIMIZED) {
        uint32 rx = w->restore_x;
        uint32 ry = w->restore_y;
        uint32 rw = w->restore_width ? w->restore_width : w->width;
        uint32 rh = w->restore_height ? w->restore_height : w->height;
        if (wm_apply_geometry(w, (sint32)rx, (sint32)ry, rw, rh) != 0) {
            return -1;
        }
        w->flags &= ~WM_WINDOW_FLAG_MAXIMIZED;
        w->state = w->minimized ? WM_WINDOW_STATE_MINIMIZED
                                : WM_WINDOW_STATE_NORMAL;
        w->chrome_dirty = 1;
        wm_controls_layout(w);
        wm_log_prefix("restore id=");
        wm_print_u32(w->id);
        debug_print(" x=");
        wm_print_u32(w->x);
        debug_print(" y=");
        wm_print_u32(w->y);
        debug_print(" w=");
        wm_print_u32(w->width);
        debug_print(" h=");
        wm_print_u32(w->height);
        debug_print("\n");
        wm_notify_change();
        gfx_alloc_log("restore");
        return 0;
    }
    uint32 save_x = w->x;
    uint32 save_y = w->y;
    uint32 save_w = w->width;
    uint32 save_h = w->height;
    sint32 inset = (sint32)wm_padding_small();
    if (inset < 2) inset = 2;
    sint32 nw = (sint32)g_wm.ws_w - inset * 2;
    sint32 nh = (sint32)g_wm.ws_h - inset * 2;
    if (nw < (sint32)w->min_width) nw = (sint32)w->min_width;
    if (nh < (sint32)w->min_height) nh = (sint32)w->min_height;
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    sint32 nx = g_wm.ws_x + inset;
    sint32 ny = g_wm.ws_y + inset;
    if (wm_apply_geometry(w, nx, ny, (uint32)nw, (uint32)nh) != 0) {
        return -1;
    }
    w->restore_x = save_x;
    w->restore_y = save_y;
    w->restore_width = save_w;
    w->restore_height = save_h;
    w->flags |= WM_WINDOW_FLAG_MAXIMIZED;
    w->state = WM_WINDOW_STATE_MAXIMIZED;
    w->chrome_dirty = 1;
    wm_controls_layout(w);
    wm_log_prefix("maximize id=");
    wm_print_u32(w->id);
    debug_print(" x=");
    wm_print_u32(w->x);
    debug_print(" y=");
    wm_print_u32(w->y);
    debug_print(" w=");
    wm_print_u32(w->width);
    debug_print(" h=");
    wm_print_u32(w->height);
    debug_print("\n");
    wm_notify_change();
    gfx_alloc_log("maximize");
    return 0;
}

int wm_minimize_window(wm_window_t* w) {
    if (!wm_validate_ptr(w) || w->minimized) {
        return -1;
    }
    w->minimized = 1;
    w->state = WM_WINDOW_STATE_MINIMIZED;
    uint8 was_focused = w->focused;
    w->focused = 0;
    w->chrome_dirty = 1;
    wm_log_prefix("minimize id=");
    wm_print_u32(w->id);
    debug_print("\n");
    if (was_focused) {
        for (sint32 i = (sint32)g_wm.order_count - 1; i >= 0; i--) {
            uint32 s = g_wm.order[i];
            if (s >= WM_MAX_WINDOWS) continue;
            wm_window_t* cand = &g_wm.windows[s];
            if (cand->id && cand != w && !cand->minimized && cand->visible) {
                (void)wm_focus_internal(cand, 1u);
                break;
            }
        }
    }
    wm_notify_change();
    return 0;
}

void wm_taskbar_activate(uint32 id) {
    wm_window_t* w = wm_window_by_id(id);
    if (!wm_validate_ptr(w)) {
        return;
    }
    if (w->minimized) {
        w->minimized = 0;
        w->state = (w->flags & WM_WINDOW_FLAG_MAXIMIZED) ?
                   WM_WINDOW_STATE_MAXIMIZED : WM_WINDOW_STATE_NORMAL;
        w->chrome_dirty = 1;
        w->client_dirty = 1;
        wm_log_prefix("restore id=");
        wm_print_u32(w->id);
        debug_print("\n");
        (void)wm_focus_internal(w, 1u);
        wm_notify_change();
        return;
    }
    if (w->focused) {
        (void)wm_minimize_window(w);
        return;
    }
    (void)wm_focus_internal(w, 1u);
    wm_notify_change();
}

/* ------------------------------------------------------------------ */
/* Scene synchronization and frame reconcile                          */
/* ------------------------------------------------------------------ */

static uint32 wm_scene_node_index(gfx_scene_t* scene, uint32 node_id) {
    if (!scene || node_id == 0) return scene ? scene->count : 0;
    for (uint32 i = 0; i < scene->count; i++) {
        if (scene->nodes[i].id == node_id) return i;
    }
    return scene->count;
}

void wm_reconcile(void) {
    if (!g_wm.active || !g_wm.scene) {
        return;
    }
    gfx_scene_t* scene = g_wm.scene;
    for (uint32 oi = 0; oi < g_wm.order_count; oi++) {
        uint32 slot = g_wm.order[oi];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (!w->id) continue;
        uint8 vis = (w->visible && !w->minimized) ? 1u : 0u;
        gfx_rect_t cr;
        wm_get_client_rect(w, &cr);
        if (cr.w == 0 || cr.h == 0) continue;

        if (w->client_node == 0) {
            w->client_node = gfx_scene_add_surface(scene, &w->client_surface,
                                                   cr.x, cr.y, 255, vis);
            if (w->client_node == 0) continue;
            w->chrome_node = gfx_scene_add_surface(scene, &w->chrome_surface,
                                                   (sint32)w->x, (sint32)w->y,
                                                   255, vis);
            if (w->chrome_node == 0) {
                (void)gfx_scene_remove(scene, w->client_node);
                w->client_node = 0;
                continue;
            }
        } else {
            gfx_scene_node_t* cnode = gfx_scene_find(scene, w->client_node);
            if (cnode) {
                cnode->surface = &w->client_surface;
                if (cnode->x != cr.x || cnode->y != cr.y) {
                    (void)gfx_scene_move(scene, w->client_node, cr.x, cr.y);
                }
                if (cnode->w != cr.w || cnode->h != cr.h) {
                    (void)gfx_scene_resize(scene, w->client_node,
                                           cr.w, cr.h);
                }
                if (cnode->visible != vis) {
                    (void)gfx_scene_set_visible(scene, w->client_node, vis);
                }
            }
            if (w->chrome_node != 0) {
                gfx_scene_node_t* hnode = gfx_scene_find(scene, w->chrome_node);
                if (hnode) {
                    hnode->surface = &w->chrome_surface;
                    if (hnode->x != (sint32)w->x ||
                        hnode->y != (sint32)w->y) {
                        (void)gfx_scene_move(scene, w->chrome_node,
                                             (sint32)w->x, (sint32)w->y);
                    }
                    if (hnode->w != w->width || hnode->h != w->height) {
                        (void)gfx_scene_resize(scene, w->chrome_node,
                                               w->width, w->height);
                    }
                    if (hnode->visible != vis) {
                        (void)gfx_scene_set_visible(scene, w->chrome_node,
                                                    vis);
                    }
                }
            }
        }
    }

    /* Z-order pass: windows live in scene indices base + 2*z / +1. */
    for (uint32 z = 0; z < g_wm.order_count; z++) {
        uint32 slot = g_wm.order[z];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (!w->id || w->client_node == 0 || w->chrome_node == 0) continue;
        uint32 target_c = g_wm.base_index + 2u * z;
        uint32 target_h = target_c + 1u;
        uint32 cur = wm_scene_node_index(scene, w->client_node);
        if (cur != target_c) {
            (void)gfx_scene_restack(scene, w->client_node, target_c);
        }
        cur = wm_scene_node_index(scene, w->chrome_node);
        if (cur != target_h) {
            (void)gfx_scene_restack(scene, w->chrome_node, target_h);
        }
    }

    /* Redraw dirty client/chrome surfaces; moves/focus only touch geometry. */
    for (uint32 oi = 0; oi < g_wm.order_count; oi++) {
        uint32 slot = g_wm.order[oi];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (!w->id) continue;
        if (w->client_dirty) {
            wm_draw_client(w);
        } else if (w->client_rect_count > 0) {
            wm_draw_client_rects(w);
        }
        if (w->chrome_dirty) {
            wm_draw_chrome(w);
        }
    }
}

void wm_tick(void) {
    if (!g_wm.active || !g_wm.scene) {
        return;
    }
    uint32 ids[WM_MAX_WINDOWS];
    uint32 count = 0;
    for (uint32 i = 0; i < g_wm.order_count; i++) {
        uint32 slot = g_wm.order[i];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (w->id && w->visible && !w->minimized && !w->close_requested &&
            w->on_event && count < WM_MAX_WINDOWS) {
            ids[count++] = w->id;
        }
    }
    for (uint32 i = 0; i < count; i++) {
        wm_window_t* w = wm_window_by_id(ids[i]);
        if (!w || !w->on_event) continue;
        gfx_event_t ev;
        gfx_event_init(&ev, GFX_EVENT_TIMER);
        ev.timestamp = (uint32)g_timer_ticks;
        ev.data.timer.id = w->id;
        (void)w->on_event(w, &ev);
    }
}

/* ------------------------------------------------------------------ */
/* Pointer routing                                                    */
/* ------------------------------------------------------------------ */

static wm_window_t* wm_capture_window(void) {
    if (!g_wm.capture_active) return NULL;
    return wm_find_by_id_gen(g_wm.capture_id, g_wm.capture_gen);
}

static void wm_capture_clear(void) {
    g_wm.capture_active = 0;
    g_wm.capture_id = 0;
    g_wm.capture_gen = 0;
    g_wm.capture_region = WM_HIT_NONE;
    g_wm.capture_dragging = 0;
}

static void wm_dispatch_controls_pointer(wm_window_t* w, uint32 type,
                                         sint32 x, sint32 y,
                                         uint32 buttons, sint32 wheel) {
    if (!w) return;
    wm_controls_layout(w);
    gfx_event_t ev;
    gfx_event_init_pointer(&ev, type, x - (sint32)w->x,
                           y - (sint32)w->y, buttons, wheel);
    if (gfx_widget_tree_dispatch(&w->controls_tree, &ev)) {
        w->chrome_dirty = 1;
    }
}

void wm_pointer_press(uint32 id, wm_hit_region_t region, sint32 x, sint32 y,
                      uint32 buttons) {
    if (!g_wm.active) return;
    wm_window_t* w = wm_window_by_id(id);
    if (!wm_validate_ptr(w) || w->minimized || !w->visible) {
        return;
    }
    if (region == WM_HIT_NONE) {
        region = wm_hit_test_window(w, x, y);
        if (region == WM_HIT_NONE) return;
    }
    if ((buttons & 1u) == 0) {
        return;
    }

    if (region == WM_HIT_CLOSE || region == WM_HIT_MAXIMIZE) {
        if (region == WM_HIT_MAXIMIZE) {
            if (wm_focus_internal(w, 1u)) {
                wm_notify_change();
            }
            w = wm_window_by_id(id);
            if (!wm_validate_ptr(w)) return;
        }
        wm_controls_layout(w);
        w->captured_drag = 0;
        g_wm.capture_active = 1;
        g_wm.capture_id = w->id;
        g_wm.capture_gen = w->generation;
        g_wm.capture_region = (uint8)region;
        g_wm.capture_dragging = 0;
        gfx_event_t ev;
        gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_DOWN,
                               x - (sint32)w->x, y - (sint32)w->y,
                               buttons, 0);
        if (gfx_widget_tree_dispatch(&w->controls_tree, &ev)) {
            w->chrome_dirty = 1;
            return;
        }
        wm_capture_clear();
        if (region == WM_HIT_CLOSE) {
            (void)wm_close_window(id);
        } else {
            (void)wm_toggle_maximize(w);
        }
        return;
    }

    if (region == WM_HIT_TITLEBAR || region == WM_HIT_RESIZE ||
        region == WM_HIT_CLIENT) {
        if (wm_focus_internal(w, 1u)) {
            wm_notify_change();
        }
        w = wm_window_by_id(id);
        if (!wm_validate_ptr(w)) return;
        g_wm.capture_active = 1;
        g_wm.capture_id = w->id;
        g_wm.capture_gen = w->generation;
        g_wm.capture_region = (uint8)region;
        g_wm.capture_dragging = 0;
        g_wm.capture_press_x = x;
        g_wm.capture_press_y = y;
        g_wm.drag_offset_x = x - (sint32)w->x;
        g_wm.drag_offset_y = y - (sint32)w->y;
        g_wm.capture_origin_w = w->width;
        g_wm.capture_origin_h = w->height;
        w->captured_drag = 0;
        if (region == WM_HIT_CLIENT) {
            wm_client_pointer(w, GFX_EVENT_POINTER_DOWN, x, y,
                              buttons, 0, 0);
        }
    }
}

void wm_pointer_move(sint32 x, sint32 y, uint32 buttons) {
    if (!g_wm.active || !g_wm.capture_active) return;
    wm_window_t* w = wm_capture_window();
    if (!w) {
        wm_capture_clear();
        return;
    }
    if (g_wm.capture_region == WM_HIT_CLOSE ||
        g_wm.capture_region == WM_HIT_MAXIMIZE) {
        wm_dispatch_controls_pointer(w, GFX_EVENT_POINTER_MOVE, x, y,
                                     buttons, 0);
    } else if (g_wm.capture_region == WM_HIT_CLIENT) {
        wm_client_pointer(w, GFX_EVENT_POINTER_MOVE, x, y,
                          buttons, 0, 1);
    }
}

static void wm_capture_drag_update(sint32 x, sint32 y, uint32 buttons) {
    wm_window_t* w = wm_capture_window();
    if (!w) {
        wm_capture_clear();
        return;
    }
    if (g_wm.capture_region == WM_HIT_CLOSE ||
        g_wm.capture_region == WM_HIT_MAXIMIZE) {
        wm_dispatch_controls_pointer(w, GFX_EVENT_POINTER_MOVE, x, y,
                                     buttons, 0);
        return;
    }
    if (g_wm.capture_region == WM_HIT_CLIENT) {
        wm_client_pointer(w, GFX_EVENT_POINTER_MOVE, x, y,
                          buttons, 0, 1);
        return;
    }
    if (g_wm.capture_region == WM_HIT_TITLEBAR) {
        if ((w->flags & WM_WINDOW_FLAG_DRAGGABLE) &&
            !(w->flags & WM_WINDOW_FLAG_MAXIMIZED)) {
            sint32 tx = x - g_wm.drag_offset_x;
            sint32 ty = y - g_wm.drag_offset_y;
            (void)wm_move_window(w, tx, ty);
        }
        return;
    }
    if (g_wm.capture_region == WM_HIT_RESIZE) {
        if ((w->flags & WM_WINDOW_FLAG_RESIZABLE) &&
            !(w->flags & WM_WINDOW_FLAG_MAXIMIZED)) {
            sint64 nw = (sint64)g_wm.capture_origin_w +
                        ((sint64)x - g_wm.capture_press_x);
            sint64 nh = (sint64)g_wm.capture_origin_h +
                        ((sint64)y - g_wm.capture_press_y);
            uint32 min_w = w->min_width ? w->min_width : wm_min_width_default();
            uint32 min_h = w->min_height ? w->min_height : wm_min_height_default();
            if (nw < (sint64)min_w) nw = (sint64)min_w;
            if (nh < (sint64)min_h) nh = (sint64)min_h;
            sint64 max_w = (sint64)g_wm.ws_x + g_wm.ws_w - (sint64)w->x;
            sint64 max_h = (sint64)g_wm.ws_y + g_wm.ws_h - (sint64)w->y;
            if (max_w < (sint64)min_w) max_w = (sint64)min_w;
            if (max_h < (sint64)min_h) max_h = (sint64)min_h;
            if (nw > max_w) nw = max_w;
            if (nh > max_h) nh = max_h;
            (void)wm_resize_window(w, (uint32)nw, (uint32)nh);
        }
    }
}

void wm_pointer_drag_start(sint32 x, sint32 y, uint32 buttons) {
    if (!g_wm.active || !g_wm.capture_active) return;
    wm_window_t* w = wm_capture_window();
    if (!w) {
        wm_capture_clear();
        return;
    }
    g_wm.capture_dragging = 1;
    w->captured_drag = 1;
    if (g_wm.capture_region == WM_HIT_TITLEBAR ||
        g_wm.capture_region == WM_HIT_RESIZE) {
        wm_log_prefix("drag-start id=");
        wm_print_u32(w->id);
        debug_print(" region=");
        debug_print(g_wm.capture_region == WM_HIT_TITLEBAR ?
                    "titlebar" : "resize");
        debug_print("\n");
    }
    wm_capture_drag_update(x, y, buttons);
}

void wm_pointer_drag_move(sint32 x, sint32 y, uint32 buttons) {
    if (!g_wm.active || !g_wm.capture_active) return;
    wm_window_t* w = wm_capture_window();
    if (!w) {
        wm_capture_clear();
        return;
    }
    if (!g_wm.capture_dragging) {
        g_wm.capture_dragging = 1;
        w->captured_drag = 1;
        if (g_wm.capture_region == WM_HIT_TITLEBAR ||
            g_wm.capture_region == WM_HIT_RESIZE) {
            wm_log_prefix("drag-start id=");
            wm_print_u32(w->id);
            debug_print(" region=");
            debug_print(g_wm.capture_region == WM_HIT_TITLEBAR ?
                        "titlebar" : "resize");
            debug_print("\n");
        }
    }
    wm_capture_drag_update(x, y, buttons);
}

void wm_pointer_release(sint32 x, sint32 y, uint32 buttons) {
    if (!g_wm.active || !g_wm.capture_active) return;
    uint32 id = g_wm.capture_id;
    uint32 gen = g_wm.capture_gen;
    uint8 region = g_wm.capture_region;
    uint8 was_dragging = g_wm.capture_dragging;
    wm_capture_clear();

    wm_window_t* w = wm_find_by_id_gen(id, gen);
    if (!w) {
        return;
    }
    if (was_dragging &&
        (region == WM_HIT_TITLEBAR || region == WM_HIT_RESIZE)) {
        wm_log_prefix("drag-end id=");
        wm_print_u32(w->id);
        debug_print("\n");
    }
    if (region == WM_HIT_CLOSE || region == WM_HIT_MAXIMIZE) {
        /* Set dirty before dispatch: the close action may free this window. */
        w->chrome_dirty = 1;
        wm_controls_layout(w);
        gfx_event_t ev;
        gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_UP,
                               x - (sint32)w->x, y - (sint32)w->y,
                               buttons, 0);
        (void)gfx_widget_tree_dispatch(&w->controls_tree, &ev);
        return;
    }
    if (region == WM_HIT_CLIENT) {
        wm_client_pointer(w, GFX_EVENT_POINTER_UP, x, y,
                          buttons, 0, 1);
    }
}

void wm_pointer_cancel(void) {
    if (!g_wm.active || !g_wm.capture_active) {
        return;
    }
    uint32 id = g_wm.capture_id;
    uint32 gen = g_wm.capture_gen;
    uint8 region = g_wm.capture_region;
    wm_capture_clear();
    wm_window_t* w = wm_find_by_id_gen(id, gen);
    if (!w) return;
    if (region == WM_HIT_CLOSE || region == WM_HIT_MAXIMIZE) {
        w->chrome_dirty = 1;
        wm_controls_layout(w);
        gfx_event_t ev;
        gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_UP,
                               -10000, -10000, 0, 0);
        (void)gfx_widget_tree_dispatch(&w->controls_tree, &ev);
    }
}

void wm_pointer_wheel(uint32 id, sint32 x, sint32 y, uint32 buttons,
                      sint32 delta) {
    if (!g_wm.active) return;
    wm_window_t* w = wm_window_by_id(id);
    if (!wm_validate_ptr(w) || w->minimized || !w->visible) return;
    gfx_rect_t cr;
    wm_get_client_rect(w, &cr);
    if (!wm_point_in_rect(x, y, cr.x, cr.y, cr.w, cr.h)) return;
    wm_client_pointer(w, GFX_EVENT_POINTER_WHEEL, x, y,
                      buttons, delta, 0);
}

void wm_pointer_double_click(uint32 id, sint32 x, sint32 y) {
    if (!g_wm.active) return;
    wm_window_t* w = wm_window_by_id(id);
    if (!wm_validate_ptr(w) || w->minimized || !w->visible) return;
    if (!(w->flags & WM_WINDOW_FLAG_DRAGGABLE)) return;
    wm_hit_region_t hit = wm_hit_test_window(w, x, y);
    if (hit == WM_HIT_TITLEBAR) {
        (void)wm_toggle_maximize(w);
    } else if (hit == WM_HIT_CLIENT) {
        wm_client_pointer(w, GFX_EVENT_POINTER_DOUBLE_CLICK, x, y,
                          GFX_POINTER_BUTTON_LEFT, 0, 0);
    }
}

void wm_update_hover(sint32 x, sint32 y) {
    if (!g_wm.active) return;
    wm_window_t* top = NULL;
    uint32 id = 0, gen = 0;
    (void)wm_hit_test(x, y, &id, &gen);
    if (id != 0) {
        top = wm_find_by_id_gen(id, gen);
    }
    for (uint32 oi = 0; oi < g_wm.order_count; oi++) {
        uint32 slot = g_wm.order[oi];
        if (slot >= WM_MAX_WINDOWS) continue;
        wm_window_t* w = &g_wm.windows[slot];
        if (!w->id || !w->controls_tree.root) continue;
        uint32 desired = GFX_WINDOW_CONTROL_NONE;
        if (top == w) {
            wm_controls_layout(w);
            sint32 lx = x - (sint32)w->x;
            sint32 ly = y - (sint32)w->y;
            uint32 titlebar = wm_titlebar_height();
            if (titlebar > w->height) titlebar = w->height;
            if (lx >= 0 && ly >= 0 &&
                (uint32)lx < w->width &&
                (uint32)ly < titlebar) {
                if (wm_rect_contains(lx, ly, &w->controls.close_rect)) {
                    desired = GFX_WINDOW_CONTROL_CLOSE;
                } else if (wm_rect_contains(lx, ly,
                                             &w->controls.maximize_rect)) {
                    desired = GFX_WINDOW_CONTROL_MAXIMIZE;
                }
            }
        }
        if (w->controls.hover_action == desired) continue;
        gfx_event_t ev;
        if (desired != GFX_WINDOW_CONTROL_NONE) {
            gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_MOVE,
                                   x - (sint32)w->x, y - (sint32)w->y, 0, 0);
        } else {
            gfx_event_init_pointer(&ev, GFX_EVENT_POINTER_MOVE,
                                   -10000, -10000, 0, 0);
        }
        (void)gfx_widget_tree_dispatch(&w->controls_tree, &ev);
        w->chrome_dirty = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Offscreen selftest                                                 */
/* ------------------------------------------------------------------ */

#define WM_ST_W 320u
#define WM_ST_H 240u

static gfx_color_t g_wm_st_target_pixels[WM_ST_W * WM_ST_H];
static gfx_color_t g_wm_st_wall_pixels[WM_ST_W * WM_ST_H];

typedef struct wm_st_client {
    gfx_color_t fill;
    uint32 draws;
    uint32 resizes;
    uint32 events;
    uint32 closes;
    uint32 last_w;
    uint32 last_h;
} wm_st_client_t;

static void wm_st_draw(wm_window_t* w, gfx_surface_t* s) {
    wm_st_client_t* c = (wm_st_client_t*)w->user_data;
    if (!c) return;
    c->draws++;
    gfx_fill(s, gfx_rect_make(0, 0, s->width, s->height), c->fill);
    if (s->width > 8 && s->height > 8) {
        gfx_pixel(s, 2, 2, GFX_COLOR_WHITE);
    }
}

static int wm_st_event(wm_window_t* w, const gfx_event_t* ev) {
    wm_st_client_t* c = (wm_st_client_t*)w->user_data;
    if (!c || !ev) return 0;
    c->events++;
    return 1;
}

static void wm_st_resize(wm_window_t* w, uint32 cw, uint32 ch) {
    wm_st_client_t* c = (wm_st_client_t*)w->user_data;
    if (!c) return;
    c->resizes++;
    c->last_w = cw;
    c->last_h = ch;
}

static void wm_st_close(wm_window_t* w) {
    wm_st_client_t* c = (wm_st_client_t*)w->user_data;
    if (c) c->closes++;
}

static gfx_color_t wm_st_pixel(const gfx_surface_t* s, sint32 x, sint32 y) {
    if (!s || !s->pixels || x < 0 || y < 0 ||
        (uint32)x >= s->width || (uint32)y >= s->height) {
        return 0;
    }
    return s->pixels[(uint64)y * s->stride + (uint64)x];
}

static int wm_st_fail(const char* reason) {
    debug_print("WM: selftest FAIL ");
    debug_print(reason ? reason : "unknown");
    debug_print("\n");
    return -1;
}

static int wm_st_render(const gfx_scene_t* scene, gfx_surface_t* target) {
    gfx_surface_reset_clip(target);
    gfx_scene_render(scene, target,
                     gfx_rect_make(0, 0, target->width, target->height));
    return 0;
}

int wm_selftest(void) {
    gfx_surface_t target;
    gfx_surface_t wall;
    gfx_scene_t scene;
    gfx_layout_t layout;
    gfx_alloc_stats_t baseline;
    gfx_alloc_stats_t after;

    if (gfx_surface_init(&target, WM_ST_W, WM_ST_H, WM_ST_W,
                         g_wm_st_target_pixels) != 0) {
        return wm_st_fail("target-init");
    }
    if (gfx_surface_init(&wall, WM_ST_W, WM_ST_H, WM_ST_W,
                         g_wm_st_wall_pixels) != 0) {
        return wm_st_fail("wall-init");
    }
    memset(g_wm_st_target_pixels, 0, sizeof(g_wm_st_target_pixels));
    gfx_fill(&wall, gfx_rect_make(0, 0, WM_ST_W, WM_ST_H),
             GFX_RGB(10, 20, 30));
    gfx_surface_reset_clip(&target);
    gfx_surface_reset_clip(&wall);

    gfx_scene_init(&scene);
    uint32 wall_node = gfx_scene_add_surface(&scene, &wall, 0, 0, 255, 1);
    if (wall_node == 0) {
        return wm_st_fail("wall-node");
    }

    gfx_theme_layout(WM_ST_W, WM_ST_H, &layout);
    gfx_alloc_get_stats(&baseline);
    if (wm_init(&scene, 1u, 0, 0, WM_ST_W, WM_ST_H, &layout) != 0) {
        return wm_st_fail("init");
    }

    wm_st_client_t ca = { GFX_RGB(200, 48, 48), 0, 0, 0, 0, 0, 0 };
    wm_st_client_t cb = { GFX_RGB(48, 180, 72), 0, 0, 0, 0, 0, 0 };
    wm_st_client_t cc = { GFX_RGB(56, 104, 220), 0, 0, 0, 0, 0, 0 };

    wm_window_t* wa = wm_create_window("Alpha", 8, 8, 150, 112);
    wm_window_t* wb = wm_create_window("Bravo", 55, 45, 140, 105);
    wm_window_t* wc = wm_create_window("Charlie", 100, 78, 130, 100);
    if (!wa || !wb || !wc) {
        wm_shutdown();
        return wm_st_fail("create");
    }
    uint32 ida = wa->id, idb = wb->id, idc = wc->id;
    wa->on_draw = wm_st_draw;
    wa->on_event = wm_st_event;
    wa->on_resize = wm_st_resize;
    wa->on_close = wm_st_close;
    wa->user_data = &ca;
    wb->on_draw = wm_st_draw;
    wb->on_event = wm_st_event;
    wb->on_resize = wm_st_resize;
    wb->on_close = wm_st_close;
    wb->user_data = &cb;
    wc->on_draw = wm_st_draw;
    wc->on_event = wm_st_event;
    wc->on_resize = wm_st_resize;
    wc->on_close = wm_st_close;
    wc->user_data = &cc;
    wm_reconcile();

    if (wm_window_count() != 3u || wm_focused()->id != idc) {
        wm_shutdown();
        return wm_st_fail("create-state");
    }
    if (scene.count != 7u ||
        scene.nodes[0].id != wall_node ||
        scene.nodes[1].surface != &wa->client_surface ||
        scene.nodes[2].surface != &wa->chrome_surface ||
        scene.nodes[3].surface != &wb->client_surface ||
        scene.nodes[4].surface != &wb->chrome_surface ||
        scene.nodes[5].surface != &wc->client_surface ||
        scene.nodes[6].surface != &wc->chrome_surface) {
        wm_shutdown();
        return wm_st_fail("scene-order");
    }

    uint32 cw_a = wm_client_width(wa);
    uint32 ch_a = wm_client_height(wa);
    if (wa->client_surface.width != cw_a ||
        wa->client_surface.height != ch_a ||
        wa->chrome_surface.width != wa->width ||
        wa->chrome_surface.height != wa->height ||
        wm_client_width(wa) == wa->width) {
        wm_shutdown();
        return wm_st_fail("client-sizing");
    }

    (void)wm_st_render(&scene, &target);
    if (wm_st_pixel(&target, 3, 3) != GFX_RGB(10, 20, 30) ||
        wm_st_pixel(&target, 30, 80) != ca.fill ||
        wm_st_pixel(&target, 75, 110) != cb.fill ||
        wm_st_pixel(&target, 160, 140) != cc.fill) {
        wm_shutdown();
        return wm_st_fail("overlap");
    }
    if (wm_st_pixel(&target, 8, 80) != gfx_theme_get()->colors.border ||
        wm_st_pixel(&target, 229, 140) != gfx_theme_get()->colors.accent) {
        wm_shutdown();
        return wm_st_fail("chrome");
    }
    if (ca.draws != 1u || cb.draws != 1u || cc.draws != 1u) {
        wm_shutdown();
        return wm_st_fail("draw-count");
    }

    /* Move Charlie across the other windows: retained surfaces must reveal
     * the old area without redrawing any client. */
    if (wm_move_window(wc, 30, 35) != 0) {
        wm_shutdown();
        return wm_st_fail("move");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    if (wm_st_pixel(&target, 200, 140) != GFX_RGB(10, 20, 30) ||
        wm_st_pixel(&target, 50, 80) != cc.fill) {
        wm_shutdown();
        return wm_st_fail("move-reveal");
    }
    if (ca.draws != 1u || cb.draws != 1u || cc.draws != 1u) {
        wm_shutdown();
        return wm_st_fail("move-redraw");
    }

    /* Focus/raise Alpha: client callbacks must not run, chrome redraws. */
    if (wm_focus_window(ida) != 0 || wm_focused()->id != ida) {
        wm_shutdown();
        return wm_st_fail("focus");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    if (wm_st_pixel(&target, 50, 80) != ca.fill ||
        wm_z_index(wa) != 3u) {
        wm_shutdown();
        return wm_st_fail("focus-raise");
    }
    if (ca.draws != 1u || cb.draws != 1u || cc.draws != 1u) {
        wm_shutdown();
        return wm_st_fail("focus-redraw");
    }

    /* Maximize/restore Charlie, verifying geometry, callbacks and pixels. */
    wc = wm_window_by_id(idc);
    if (!wc || wm_focus_window(idc) != 0) {
        wm_shutdown();
        return wm_st_fail("focus-charlie");
    }
    if (wm_toggle_maximize(wc) != 0) {
        wm_shutdown();
        return wm_st_fail("maximize");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    sint32 inset = (sint32)layout.padding_small;
    if (inset < 2) inset = 2;
    uint32 max_w = WM_ST_W - (uint32)(inset * 2);
    uint32 max_h = WM_ST_H - (uint32)(inset * 2);
    if (wc->x != (uint32)inset || wc->y != (uint32)inset ||
        wc->width != max_w || wc->height != max_h ||
        wc->client_surface.width != max_w - 2u ||
        wc->client_surface.height != max_h - layout.titlebar_height - 1u ||
        !(wc->flags & WM_WINDOW_FLAG_MAXIMIZED) ||
        wm_st_pixel(&target, 160, 120) != cc.fill ||
        cc.resizes != 1u || cc.draws != 2u) {
        wm_shutdown();
        return wm_st_fail("maximize-state");
    }
    if (wm_toggle_maximize(wc) != 0) {
        wm_shutdown();
        return wm_st_fail("restore");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    if (wc->x != 30u || wc->y != 35u ||
        wc->width != 130u || wc->height != 100u ||
        (wc->flags & WM_WINDOW_FLAG_MAXIMIZED) ||
        wm_st_pixel(&target, 50, 80) != cc.fill ||
        wm_st_pixel(&target, 10, 50) != ca.fill ||
        cc.resizes != 2u || cc.draws != 3u) {
        wm_shutdown();
        return wm_st_fail("restore-state");
    }

    /* Resize Bravo via the WM path. */
    wb = wm_window_by_id(idb);
    if (!wb || wm_resize_window(wb, 160, 120) != 0) {
        wm_shutdown();
        return wm_st_fail("resize");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    if (wb->width != 160u || wb->height != 120u ||
        wb->client_surface.width != 158u ||
        wb->client_surface.height != 120u - layout.titlebar_height - 1u ||
        cb.resizes != 1u || cb.draws != 2u ||
        wm_st_pixel(&target, 170, 150) != cb.fill) {
        wm_shutdown();
        return wm_st_fail("resize-state");
    }
    if (wb->client_node == 0 || wb->chrome_node == 0) {
        wm_shutdown();
        return wm_st_fail("resize-nodes");
    }
    gfx_scene_node_t* bn_c = gfx_scene_find(&scene, wb->client_node);
    gfx_scene_node_t* bn_h = gfx_scene_find(&scene, wb->chrome_node);
    if (!bn_c || !bn_h || bn_c->w != 158u ||
        bn_c->h != 120u - layout.titlebar_height - 1u ||
        bn_h->w != 160u || bn_h->h != 120u) {
        wm_shutdown();
        return wm_st_fail("resize-scene");
    }

    /* Client pointer/key routing and callback dispatch through the focused
     * window (Alpha is currently behind Charlie; use its client point). */
    wm_window_t* waf = wm_window_by_id(ida);
    if (!waf) {
        wm_shutdown();
        return wm_st_fail("find-alpha");
    }
    if (wm_focus_window(ida) != 0) {
        wm_shutdown();
        return wm_st_fail("focus-alpha2");
    }
    wm_pointer_press(ida, WM_HIT_CLIENT, 20, 80, 1u);
    wm_pointer_release(20, 80, 0);
    wm_reconcile();
    if (ca.events != 2u || wm_focused_id() != ida) {
        wm_shutdown();
        return wm_st_fail("input");
    }

    /* Close Charlie: focused remaining top window must take focus and the
     * underlying retained content must be restored. */
    wm_window_t* wcr = wm_window_by_id(idc);
    if (!wcr || wm_close_window(idc) != 0) {
        wm_shutdown();
        return wm_st_fail("close");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    if (cc.closes != 1u || wm_window_count() != 2u ||
        scene.count != 5u || wm_focused_id() != ida ||
        wm_st_pixel(&target, 50, 80) != ca.fill) {
        wm_shutdown();
        return wm_st_fail("close-state");
    }
    if (wm_close_window(idc) == 0 || cc.closes != 1u) {
        wm_shutdown();
        return wm_st_fail("close-gen");
    }
    if (wm_focus_window(99999u) == 0) {
        wm_shutdown();
        return wm_st_fail("focus-invalid");
    }

    if (wm_close_window(idb) != 0 || wm_close_window(ida) != 0) {
        wm_shutdown();
        return wm_st_fail("close-rest");
    }
    wm_reconcile();
    (void)wm_st_render(&scene, &target);
    if (cb.closes != 1u || ca.closes != 1u ||
        wm_window_count() != 0u || wm_focused() != NULL ||
        scene.count != 1u ||
        wm_st_pixel(&target, 160, 120) != GFX_RGB(10, 20, 30)) {
        wm_shutdown();
        return wm_st_fail("baseline-scene");
    }
    wm_shutdown();
    gfx_alloc_get_stats(&after);
    if (after.current != baseline.current ||
        after.page_count != baseline.page_count) {
        return wm_st_fail("alloc-baseline");
    }
    debug_print("WM: selftest PASS\n");
    return 0;
}
