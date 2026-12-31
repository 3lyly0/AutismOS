#include "gfx_widget.h"
#include "string.h"
#include "video.h"

/*
 * Phase 5 retained widget/event toolkit.
 *
 * All state is caller-owned; no heap allocation occurs here.  Drawing uses the
 * gfx surface raster API only, suppresses per-primitive damage while inside a
 * widget callback, clips to widget bounds, and marks each widget's clipped
 * bounds dirty exactly once per draw.
 */

static gfx_rect_t widget_rect_intersect(gfx_rect_t a, gfx_rect_t b) {
    sint64 ax0 = a.x;
    sint64 ay0 = a.y;
    sint64 ax1 = ax0 + (sint64)a.w;
    sint64 ay1 = ay0 + (sint64)a.h;
    sint64 bx0 = b.x;
    sint64 by0 = b.y;
    sint64 bx1 = bx0 + (sint64)b.w;
    sint64 by1 = by0 + (sint64)b.h;
    sint64 x0 = ax0 > bx0 ? ax0 : bx0;
    sint64 y0 = ay0 > by0 ? ay0 : by0;
    sint64 x1 = ax1 < bx1 ? ax1 : bx1;
    sint64 y1 = ay1 < by1 ? ay1 : by1;
    if (x1 <= x0 || y1 <= y0) {
        return gfx_rect_make(0, 0, 0, 0);
    }
    return gfx_rect_make((sint32)x0, (sint32)y0,
                         (uint32)(x1 - x0), (uint32)(y1 - y0));
}

static int widget_rect_contains(gfx_rect_t r, sint32 x, sint32 y) {
    return x >= r.x && y >= r.y &&
           (sint64)x < (sint64)r.x + (sint64)r.w &&
           (sint64)y < (sint64)r.y + (sint64)r.h;
}

static gfx_color_t theme_role_color(const gfx_theme_t* theme, uint32 role) {
    if (!theme) {
        return GFX_COLOR_WHITE;
    }
    switch (role) {
        case GFX_TEXT_ROLE_MUTED:     return theme->colors.muted_text;
        case GFX_TEXT_ROLE_ACCENT:    return theme->colors.accent;
        case GFX_TEXT_ROLE_SUCCESS:   return theme->colors.success;
        case GFX_TEXT_ROLE_WARNING:   return theme->colors.warning;
        case GFX_TEXT_ROLE_ERROR:     return theme->colors.error;
        case GFX_TEXT_ROLE_DISABLED:  return theme->colors.disabled;
        case GFX_TEXT_ROLE_SELECTION: return theme->colors.selection;
        case GFX_TEXT_ROLE_TEXT:
        default:                      return theme->colors.text;
    }
}

static uint32 widget_text_scale(const gfx_layout_t* layout, uint32 requested) {
    if (requested != 0) {
        return requested;
    }
    if (layout && layout->font_scale != 0) {
        return layout->font_scale;
    }
    return 1;
}

/* Count characters of one line that fit in max_chars and stop at newline. */
static uint32 text_run_len(const char* text, uint32 max_chars) {
    uint32 n = 0;
    if (!text) {
        return 0;
    }
    while (n < max_chars && text[n] != '\0' && text[n] != '\n') {
        n++;
    }
    return n;
}

/*
 * Draw a single clipped line.  Per-character gfx_char calls plus an explicit
 * clip keep glyphs inside area; damage is suppressed by the caller.
 */
static void draw_text_run(gfx_surface_t* s, gfx_rect_t area, sint32 x,
                          sint32 y, const char* text, gfx_color_t color,
                          uint32 scale, uint32 max_chars) {
    if (!s || !s->pixels || !text || scale == 0 || max_chars == 0) {
        return;
    }
    gfx_rect_t old_clip = s->clip;
    gfx_surface_intersect_clip(s, area);
    sint32 cx = x;
    for (uint32 i = 0; i < max_chars; i++) {
        char ch = text[i];
        if (ch == '\0' || ch == '\n') {
            break;
        }
        gfx_char(s, cx, y, ch, color, scale);
        cx += (sint32)(8u * scale);
    }
    s->clip = old_clip;
}

static void draw_text_box(gfx_surface_t* s, gfx_rect_t area, const char* text,
                          gfx_color_t color, uint32 scale, uint32 halign,
                          uint32 valign) {
    if (!s || !text || scale == 0 || area.w == 0 || area.h == 0) {
        return;
    }
    uint32 cell_w = 8u * scale;
    uint32 cell_h = 8u * scale;
    uint32 max_chars = area.w / cell_w;
    if (max_chars == 0 || area.h < 7u * scale) {
        return;
    }
    uint32 shown = text_run_len(text, max_chars);
    if (shown == 0) {
        return;
    }
    uint32 line_w = shown * cell_w;
    sint32 tx = area.x;
    if (halign == GFX_ALIGN_CENTER) {
        tx = area.x + (sint32)((area.w > line_w ? (area.w - line_w) / 2u : 0u));
    } else if (halign == GFX_ALIGN_RIGHT) {
        tx = area.x + (sint32)(area.w > line_w ? area.w - line_w : 0u);
    }
    sint32 ty = area.y;
    if (valign == GFX_VALIGN_MIDDLE) {
        ty = area.y + (sint32)(area.h > cell_h ? (area.h - cell_h) / 2u : 0u);
    } else if (valign == GFX_VALIGN_BOTTOM) {
        ty = area.y + (sint32)(area.h > cell_h ? area.h - cell_h : 0u);
    }
    draw_text_run(s, area, tx, ty, text, color, scale, shown);
}

/* ------------------------------------------------------------------ */
/* Base widget and tree API                                           */
/* ------------------------------------------------------------------ */

void gfx_widget_init(gfx_widget_t* w, uint32 kind, uint32 id) {
    if (!w) {
        return;
    }
    memset(w, 0, sizeof(*w));
    w->kind = kind;
    w->id = id;
    w->visible = 1;
    w->enabled = 1;
    w->activate_on_release = 0;
    w->state = GFX_WIDGET_STATE_NORMAL;
}

void gfx_widget_set_id(gfx_widget_t* w, uint32 id) {
    if (w) {
        w->id = id;
    }
}

void gfx_widget_set_bounds(gfx_widget_t* w, gfx_rect_t bounds) {
    if (w) {
        w->bounds = bounds;
    }
}

void gfx_widget_set_visible(gfx_widget_t* w, uint8 visible) {
    if (w) {
        w->visible = visible ? 1 : 0;
    }
}

void gfx_widget_set_enabled(gfx_widget_t* w, uint8 enabled) {
    if (!w) {
        return;
    }
    w->enabled = enabled ? 1 : 0;
    if (w->enabled) {
        w->state &= ~GFX_WIDGET_STATE_DISABLED;
    } else {
        w->state |= GFX_WIDGET_STATE_DISABLED;
    }
}

void gfx_widget_set_focusable(gfx_widget_t* w, uint8 focusable) {
    if (w) {
        w->focusable = focusable ? 1 : 0;
    }
}

void gfx_widget_set_scroll(gfx_widget_t* w, sint32 x, sint32 y) {
    if (!w) {
        return;
    }
    w->scroll_x = x;
    w->scroll_y = y;
}

void gfx_widget_set_state(gfx_widget_t* w, uint32 state) {
    if (!w) {
        return;
    }
    if (!w->enabled) {
        state |= GFX_WIDGET_STATE_DISABLED;
    }
    w->state = state;
}

void gfx_widget_set_state_flag(gfx_widget_t* w, uint32 flag, uint8 on) {
    if (!w) {
        return;
    }
    if (on) {
        w->state |= flag;
    } else {
        w->state &= ~flag;
    }
    if (!w->enabled) {
        w->state |= GFX_WIDGET_STATE_DISABLED;
    }
}

uint8 gfx_widget_has_state(const gfx_widget_t* w, uint32 flag) {
    if (!w) {
        return 0;
    }
    return (w->state & flag) != 0;
}

int gfx_widget_add_child(gfx_widget_t* parent, gfx_widget_t* child) {
    if (!parent || !child || parent == child) {
        return -1;
    }
    if (parent->child_count >= GFX_WIDGET_MAX_CHILDREN) {
        return -1;
    }
    if (child->parent == parent) {
        for (uint32 i = 0; i < parent->child_count; i++) {
            if (parent->children[i] == child) {
                return 0;
            }
        }
    }
    if (child->parent != NULL) {
        gfx_widget_remove_child(child->parent, child);
    }
    parent->children[parent->child_count++] = child;
    child->parent = parent;
    return 0;
}

int gfx_widget_remove_child(gfx_widget_t* parent, gfx_widget_t* child) {
    if (!parent || !child) {
        return -1;
    }
    for (uint32 i = 0; i < parent->child_count; i++) {
        if (parent->children[i] == child) {
            for (uint32 j = i; j + 1u < parent->child_count; j++) {
                parent->children[j] = parent->children[j + 1u];
            }
            parent->child_count--;
            child->parent = NULL;
            return 0;
        }
    }
    return -1;
}

static int widget_interactive(const gfx_widget_t* w) {
    if (!w) {
        return 0;
    }
    return w->focusable || w->on_activate != NULL ||
           w->on_event != NULL || w->activate_on_release;
}

static gfx_widget_t* widget_resolve_target(gfx_widget_t* w) {
    while (w && !widget_interactive(w)) {
        w = w->parent;
    }
    return w;
}

static gfx_widget_t* hit_recursive(gfx_widget_t* w, sint32 pcx, sint32 pcy,
                                   gfx_rect_t clip, int clipped,
                                   sint32 x, sint32 y) {
    if (!w || !w->visible || !w->enabled) {
        return NULL;
    }
    sint32 wx = pcx + w->bounds.x;
    sint32 wy = pcy + w->bounds.y;
    if (clipped && !widget_rect_contains(clip, x, y)) {
        return NULL;
    }
    gfx_rect_t own = gfx_rect_make(wx, wy, w->bounds.w, w->bounds.h);
    int in_own = widget_rect_contains(own, x, y);

    gfx_rect_t child_clip = clip;
    int child_clipped = clipped;
    if (w->clip_children) {
        child_clip = clipped ? widget_rect_intersect(clip, own) : own;
        child_clipped = 1;
    }
    for (uint32 i = w->child_count; i > 0; i--) {
        gfx_widget_t* child = w->children[i - 1u];
        gfx_widget_t* hit = hit_recursive(child, wx - w->scroll_x,
                                          wy - w->scroll_y, child_clip,
                                          child_clipped, x, y);
        if (hit) {
            return hit;
        }
    }
    if (in_own) {
        return w;
    }
    return NULL;
}

gfx_widget_t* gfx_widget_find_at(gfx_widget_t* root, sint32 x, sint32 y) {
    if (!root) {
        return NULL;
    }
    return hit_recursive(root, 0, 0, gfx_rect_make(0, 0, 0, 0), 0, x, y);
}

gfx_widget_t* gfx_widget_find_by_id(gfx_widget_t* root, uint32 id) {
    if (!root) {
        return NULL;
    }
    if (root->id == id) {
        return root;
    }
    for (uint32 i = 0; i < root->child_count; i++) {
        gfx_widget_t* found = gfx_widget_find_by_id(root->children[i], id);
        if (found) {
            return found;
        }
    }
    return NULL;
}

void gfx_widget_abs_origin(const gfx_widget_t* w, sint32* x, sint32* y) {
    if (!w) {
        if (x) *x = 0;
        if (y) *y = 0;
        return;
    }
    if (!w->parent) {
        if (x) *x = w->bounds.x;
        if (y) *y = w->bounds.y;
        return;
    }
    sint32 px = 0;
    sint32 py = 0;
    gfx_widget_abs_origin(w->parent, &px, &py);
    if (x) *x = px - w->parent->scroll_x + w->bounds.x;
    if (y) *y = py - w->parent->scroll_y + w->bounds.y;
}

gfx_rect_t gfx_widget_abs_bounds(const gfx_widget_t* w) {
    if (!w) {
        return gfx_rect_make(0, 0, 0, 0);
    }
    sint32 x = 0;
    sint32 y = 0;
    gfx_widget_abs_origin(w, &x, &y);
    return gfx_rect_make(x, y, w->bounds.w, w->bounds.h);
}

void gfx_widget_invalidate(gfx_widget_t* w, gfx_surface_t* surface) {
    if (!w || !surface || !surface->pixels) {
        return;
    }
    gfx_rect_t old_clip = surface->clip;
    gfx_surface_reset_clip(surface);
    gfx_surface_mark_dirty(surface, gfx_widget_abs_bounds(w));
    surface->clip = old_clip;
}

void gfx_widget_invalidate_tree(gfx_widget_t* root, gfx_surface_t* surface) {
    if (!root || !surface) {
        return;
    }
    gfx_widget_invalidate(root, surface);
    for (uint32 i = 0; i < root->child_count; i++) {
        gfx_widget_invalidate_tree(root->children[i], surface);
    }
}

static void draw_recursive(gfx_widget_t* w, gfx_surface_t* surface,
                           const gfx_theme_t* theme,
                           const gfx_layout_t* layout,
                           sint32 pcx, sint32 pcy, gfx_rect_t parent_clip) {
    if (!w || !w->visible) {
        return;
    }
    sint32 wx = pcx + w->bounds.x;
    sint32 wy = pcy + w->bounds.y;
    gfx_rect_t own = gfx_rect_make(wx, wy, w->bounds.w, w->bounds.h);
    gfx_rect_t my_clip = widget_rect_intersect(parent_clip, own);
    if (gfx_rect_empty(my_clip)) {
        return;
    }

    gfx_rect_t old_clip = surface->clip;
    gfx_damage_t* old_damage = surface->damage;
    surface->damage = NULL;
    gfx_surface_set_clip(surface, my_clip);

    gfx_widget_draw_ctx_t ctx;
    ctx.surface = surface;
    ctx.theme = theme;
    ctx.layout = layout;
    ctx.x = wx;
    ctx.y = wy;
    ctx.clip = my_clip;

    if (w->draw) {
        w->draw(w, &ctx);
    }

    gfx_rect_t child_clip = w->clip_children ? my_clip : parent_clip;
    for (uint32 i = 0; i < w->child_count; i++) {
        draw_recursive(w->children[i], surface, theme, layout,
                       wx - w->scroll_x, wy - w->scroll_y, child_clip);
    }

    surface->clip = old_clip;
    surface->damage = old_damage;
    gfx_surface_mark_dirty(surface, my_clip);
}

void gfx_widget_draw(gfx_widget_t* w, gfx_surface_t* surface,
                     const gfx_theme_t* theme, const gfx_layout_t* layout) {
    if (!w || !surface || !surface->pixels) {
        return;
    }
    gfx_rect_t root_clip = surface->clip;
    draw_recursive(w, surface, theme, layout, 0, 0, root_clip);
}

void gfx_widget_relayout(gfx_widget_t* w, gfx_rect_t bounds,
                         const gfx_theme_t* theme,
                         const gfx_layout_t* layout) {
    if (!w) {
        return;
    }
    w->bounds = bounds;
    if (w->on_layout) {
        w->on_layout(w, bounds, theme, layout);
    }
    for (uint32 i = 0; i < w->child_count; i++) {
        gfx_widget_t* child = w->children[i];
        gfx_widget_relayout(child, child->bounds, theme, layout);
    }
}

void gfx_widget_activate(gfx_widget_t* w) {
    if (!w || !w->enabled || !w->visible) {
        return;
    }
    if (w->on_activate) {
        w->on_activate(w, w->user_data);
    }
}

void gfx_widget_tree_init(gfx_widget_tree_t* tree, gfx_widget_t* root,
                          gfx_surface_t* surface) {
    if (!tree) {
        return;
    }
    memset(tree, 0, sizeof(*tree));
    tree->root = root;
    tree->surface = surface;
}

void gfx_widget_tree_set_root(gfx_widget_tree_t* tree, gfx_widget_t* root) {
    if (!tree) {
        return;
    }
    tree->root = root;
    tree->focused = NULL;
    tree->hovered = NULL;
    tree->captured = NULL;
    tree->pointer_down = 0;
}

void gfx_widget_tree_set_surface(gfx_widget_tree_t* tree,
                                 gfx_surface_t* surface) {
    if (tree) {
        tree->surface = surface;
    }
}

void gfx_widget_tree_draw(gfx_widget_tree_t* tree, gfx_surface_t* surface,
                          const gfx_theme_t* theme,
                          const gfx_layout_t* layout) {
    if (!tree || !tree->root) {
        return;
    }
    if (!surface) {
        surface = tree->surface;
    }
    gfx_widget_draw(tree->root, surface, theme, layout);
}

void gfx_widget_tree_relayout(gfx_widget_tree_t* tree, gfx_rect_t bounds,
                              const gfx_theme_t* theme,
                              const gfx_layout_t* layout) {
    if (!tree || !tree->root) {
        return;
    }
    gfx_widget_relayout(tree->root, bounds, theme, layout);
}

static int dispatch_bubble(gfx_widget_t* w, const gfx_event_t* event) {
    for (gfx_widget_t* cur = w; cur; cur = cur->parent) {
        if (cur->on_event && cur->on_event(cur, event)) {
            return 1;
        }
    }
    return 0;
}

static void tree_invalidate_widget(gfx_widget_tree_t* tree, gfx_widget_t* w) {
    if (tree && tree->surface && w) {
        gfx_widget_invalidate(w, tree->surface);
    }
}

static void tree_set_hover(gfx_widget_tree_t* tree, gfx_widget_t* w) {
    if (!tree) {
        return;
    }
    if (tree->hovered == w) {
        return;
    }
    gfx_widget_t* old = tree->hovered;
    if (old) {
        old->state &= ~GFX_WIDGET_STATE_HOVERED;
        tree_invalidate_widget(tree, old);
    }
    tree->hovered = w;
    if (w) {
        w->state |= GFX_WIDGET_STATE_HOVERED;
        tree_invalidate_widget(tree, w);
    }
}

static void tree_focus_collect(gfx_widget_t* w, gfx_widget_t** list,
                               uint32* count, uint32 max) {
    if (!w || !w->visible || !w->enabled) {
        return;
    }
    if (w->focusable && *count < max) {
        list[(*count)++] = w;
    }
    for (uint32 i = 0; i < w->child_count; i++) {
        tree_focus_collect(w->children[i], list, count, max);
    }
}

int gfx_widget_tree_focus(gfx_widget_tree_t* tree, gfx_widget_t* widget) {
    if (!tree || !widget || !widget->visible || !widget->enabled) {
        return -1;
    }
    if (!widget->focusable) {
        return -1;
    }
    if (tree->focused == widget) {
        return 0;
    }
    gfx_widget_t* old = tree->focused;
    if (old) {
        old->state &= ~GFX_WIDGET_STATE_FOCUSED;
        gfx_event_t ev;
        gfx_event_init(&ev, GFX_EVENT_FOCUS_OUT);
        dispatch_bubble(old, &ev);
        tree_invalidate_widget(tree, old);
    }
    tree->focused = widget;
    widget->state |= GFX_WIDGET_STATE_FOCUSED;
    gfx_event_t ev;
    gfx_event_init(&ev, GFX_EVENT_FOCUS_IN);
    dispatch_bubble(widget, &ev);
    tree_invalidate_widget(tree, widget);
    return 0;
}

static gfx_widget_t* tree_focus_step(gfx_widget_tree_t* tree, int forward) {
    if (!tree || !tree->root) {
        return NULL;
    }
    gfx_widget_t* list[64];
    uint32 count = 0;
    tree_focus_collect(tree->root, list, &count, 64);
    if (count == 0) {
        return NULL;
    }
    sint32 index = -1;
    for (uint32 i = 0; i < count; i++) {
        if (list[i] == tree->focused) {
            index = (sint32)i;
            break;
        }
    }
    if (index < 0) {
        index = forward ? 0 : (sint32)count - 1;
    } else if (forward) {
        index = (index + 1) % (sint32)count;
    } else {
        index = (index + (sint32)count - 1) % (sint32)count;
    }
    gfx_widget_t* next = list[index];
    if (gfx_widget_tree_focus(tree, next) != 0) {
        return NULL;
    }
    return next;
}

gfx_widget_t* gfx_widget_tree_focus_next(gfx_widget_tree_t* tree) {
    return tree_focus_step(tree, 1);
}

gfx_widget_t* gfx_widget_tree_focus_prev(gfx_widget_tree_t* tree) {
    return tree_focus_step(tree, 0);
}

gfx_widget_t* gfx_widget_tree_get_focused(const gfx_widget_tree_t* tree) {
    return tree ? tree->focused : NULL;
}

int gfx_widget_tree_dispatch(gfx_widget_tree_t* tree,
                             const gfx_event_t* event) {
    if (!tree || !event || !tree->root) {
        return 0;
    }
    switch (event->type) {
        case GFX_EVENT_POINTER_MOVE: {
            if (tree->pointer_down && tree->captured) {
                gfx_widget_t* c = tree->captured;
                gfx_rect_t cb = gfx_widget_abs_bounds(c);
                int over = widget_rect_contains(cb, event->data.pointer.x,
                                                event->data.pointer.y) &&
                           c->enabled && c->visible;
                if (over) {
                    c->state |= GFX_WIDGET_STATE_PRESSED;
                } else {
                    c->state &= ~GFX_WIDGET_STATE_PRESSED;
                }
                int handled = dispatch_bubble(c, event);
                if (handled) {
                    tree_invalidate_widget(tree, c);
                }
                return handled;
            }
            gfx_widget_t* hit = gfx_widget_find_at(tree->root,
                                                   event->data.pointer.x,
                                                   event->data.pointer.y);
            gfx_widget_t* target = widget_resolve_target(hit);
            tree_set_hover(tree, target);
            if (target) {
                int handled = dispatch_bubble(target, event);
                if (handled) {
                    tree_invalidate_widget(tree, target);
                }
                return handled;
            }
            return 0;
        }
        case GFX_EVENT_POINTER_DOWN: {
            gfx_widget_t* hit = gfx_widget_find_at(tree->root,
                                                   event->data.pointer.x,
                                                   event->data.pointer.y);
            gfx_widget_t* target = widget_resolve_target(hit);
            if (!target || !target->enabled) {
                return 0;
            }
            tree_set_hover(tree, target);
            if (target->focusable) {
                gfx_widget_tree_focus(tree, target);
            }
            tree->captured = target;
            tree->pointer_down = 1;
            target->state |= GFX_WIDGET_STATE_PRESSED;
            tree_invalidate_widget(tree, target);
            dispatch_bubble(target, event);
            return 1;
        }
        case GFX_EVENT_POINTER_UP: {
            if (!tree->captured) {
                return 0;
            }
            gfx_widget_t* c = tree->captured;
            gfx_rect_t cb = gfx_widget_abs_bounds(c);
            int over = widget_rect_contains(cb, event->data.pointer.x,
                                            event->data.pointer.y) &&
                       c->enabled && c->visible;
            c->state &= ~GFX_WIDGET_STATE_PRESSED;
            tree->captured = NULL;
            tree->pointer_down = 0;
            dispatch_bubble(c, event);
            if (over && c->activate_on_release) {
                gfx_widget_activate(c);
            }
            tree_invalidate_widget(tree, c);
            return 1;
        }
        case GFX_EVENT_POINTER_WHEEL: {
            gfx_widget_t* hit = gfx_widget_find_at(tree->root,
                                                   event->data.pointer.x,
                                                   event->data.pointer.y);
            gfx_widget_t* target = widget_resolve_target(hit);
            if (!target) {
                return 0;
            }
            int handled = dispatch_bubble(target, event);
            if (handled) {
                tree_invalidate_widget(tree, target);
            }
            return handled;
        }
        case GFX_EVENT_KEY_DOWN: {
            uint32 key = event->data.key.keycode;
            if (key == GFX_KEY_TAB) {
                gfx_widget_t* next = (event->data.key.modifiers & GFX_MOD_SHIFT) ?
                    gfx_widget_tree_focus_prev(tree) :
                    gfx_widget_tree_focus_next(tree);
                return next != NULL;
            }
            gfx_widget_t* focused = tree->focused;
            if (!focused) {
                return 0;
            }
            int handled = dispatch_bubble(focused, event);
            if (!handled && (key == GFX_KEY_ENTER || key == GFX_KEY_SPACE)) {
                gfx_widget_activate(focused);
                handled = 1;
            }
            if (handled) {
                tree_invalidate_widget(tree, focused);
            }
            return handled;
        }
        case GFX_EVENT_KEY_UP: {
            gfx_widget_t* focused = tree->focused;
            if (!focused) {
                return 0;
            }
            int handled = dispatch_bubble(focused, event);
            if (handled) {
                tree_invalidate_widget(tree, focused);
            }
            return handled;
        }
        default: {
            gfx_widget_t* target = tree->focused ? tree->focused : tree->root;
            int handled = dispatch_bubble(target, event);
            if (handled) {
                tree_invalidate_widget(tree, target);
            }
            return handled;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Built-in widgets: panel, label, button, list row, list view        */
/* ------------------------------------------------------------------ */

static void panel_draw(gfx_widget_t* w, const gfx_widget_draw_ctx_t* ctx) {
    gfx_panel_t* panel = (gfx_panel_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    gfx_rect_t r = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (!theme || gfx_rect_empty(r)) {
        return;
    }
    if (panel->fill) {
        gfx_fill(ctx->surface, r, theme->colors.surface);
    }
    if (panel->titlebar && panel->title) {
        uint32 th = layout ? layout->titlebar_height : 24;
        uint32 border = layout ? layout->border : 1;
        if (th > r.h) {
            th = r.h;
        }
        gfx_fill(ctx->surface, gfx_rect_make(r.x, r.y, r.w, th),
                 theme->colors.titlebar_active);
        uint32 scale = widget_text_scale(layout, 0);
        uint32 pad = layout ? layout->padding : 8;
        gfx_rect_t tr = gfx_rect_make(r.x + (sint32)pad, r.y,
                                      r.w > pad ? r.w - pad : 0, th);
        draw_text_box(ctx->surface, tr, panel->title, theme->colors.text,
                      scale, GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
        if (panel->border) {
            uint32 bw = border ? border : 1;
            gfx_fill(ctx->surface, gfx_rect_make(r.x, r.y + (sint32)th - 1,
                                                 r.w, bw), theme->colors.border);
        }
    }
    if (panel->border) {
        uint32 border = layout ? layout->border : 1;
        if (border == 0) {
            border = 1;
        }
        for (uint32 i = 0; i < border; i++) {
            gfx_rect_t b = gfx_rect_make(r.x + (sint32)i, r.y + (sint32)i,
                                         r.w > 2u * i ? r.w - 2u * i : 0,
                                         r.h > 2u * i ? r.h - 2u * i : 0);
            if (!gfx_rect_empty(b)) {
                gfx_stroke_rect(ctx->surface, b, theme->colors.border);
            }
        }
    }
}

void gfx_panel_init(gfx_panel_t* panel, uint32 id, const char* title) {
    if (!panel) {
        return;
    }
    memset(panel, 0, sizeof(*panel));
    gfx_widget_init(&panel->base, GFX_WIDGET_KIND_PANEL, id);
    panel->title = title;
    panel->fill = 1;
    panel->border = 1;
    panel->titlebar = 0;
    panel->base.draw = panel_draw;
    panel->base.clip_children = 0;
}

void gfx_panel_set_title(gfx_panel_t* panel, const char* title) {
    if (panel) {
        panel->title = title;
    }
}

static void label_draw(gfx_widget_t* w, const gfx_widget_draw_ctx_t* ctx) {
    gfx_label_t* label = (gfx_label_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme || !label->text) {
        return;
    }
    gfx_color_t color;
    if (!w->enabled) {
        color = theme->colors.disabled;
    } else if (label->use_override) {
        color = label->color_override;
    } else {
        color = theme_role_color(theme, label->color_role);
    }
    uint32 scale = widget_text_scale(layout, label->scale);
    gfx_rect_t area = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    draw_text_box(ctx->surface, area, label->text, color, scale,
                  label->halign, label->valign);
}

void gfx_label_init(gfx_label_t* label, uint32 id, const char* text,
                    uint32 color_role) {
    if (!label) {
        return;
    }
    memset(label, 0, sizeof(*label));
    gfx_widget_init(&label->base, GFX_WIDGET_KIND_LABEL, id);
    label->text = text;
    label->color_role = (uint8)color_role;
    label->halign = GFX_ALIGN_LEFT;
    label->valign = GFX_VALIGN_MIDDLE;
    label->scale = 0;
    label->base.draw = label_draw;
}

void gfx_label_set_text(gfx_label_t* label, const char* text) {
    if (label) {
        label->text = text;
    }
}

void gfx_label_set_color_role(gfx_label_t* label, uint32 color_role) {
    if (label) {
        label->color_role = (uint8)color_role;
    }
}

void gfx_label_set_color_override(gfx_label_t* label, gfx_color_t color,
                                  uint8 enabled) {
    if (!label) {
        return;
    }
    label->color_override = color;
    label->use_override = enabled ? 1 : 0;
}

void gfx_label_set_align(gfx_label_t* label, uint32 halign, uint32 valign) {
    if (!label) {
        return;
    }
    label->halign = (uint8)halign;
    label->valign = (uint8)valign;
}

static void button_draw(gfx_widget_t* w, const gfx_widget_draw_ctx_t* ctx) {
    gfx_button_t* button = (gfx_button_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme) {
        return;
    }
    gfx_rect_t r = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (gfx_rect_empty(r)) {
        return;
    }
    gfx_color_t bg;
    gfx_color_t border;
    gfx_color_t fg;
    if (!w->enabled) {
        bg = theme->colors.surface;
        border = theme->colors.disabled;
        fg = theme->colors.disabled;
    } else {
        if (w->state & GFX_WIDGET_STATE_PRESSED) {
            bg = theme->colors.pressed;
        } else if (w->state & GFX_WIDGET_STATE_HOVERED) {
            bg = theme->colors.hover;
        } else if (w->state & GFX_WIDGET_STATE_SELECTED) {
            bg = theme->colors.selection;
        } else {
            bg = theme->colors.surface;
        }
        border = (w->state & GFX_WIDGET_STATE_FOCUSED) ?
            theme->colors.accent : theme->colors.border;
        fg = theme->colors.text;
    }
    gfx_fill(ctx->surface, r, bg);
    gfx_stroke_rect(ctx->surface, r, border);
    if ((w->state & GFX_WIDGET_STATE_FOCUSED) && r.w > 2 && r.h > 2) {
        gfx_stroke_rect(ctx->surface,
                        gfx_rect_make(r.x + 1, r.y + 1, r.w - 2u, r.h - 2u),
                        theme->colors.accent);
    }
    uint32 scale = widget_text_scale(layout, 0);
    uint32 pad = layout ? layout->padding_small : 4;
    gfx_rect_t tr = gfx_rect_make(r.x + (sint32)pad, r.y,
                                  r.w > 2u * pad ? r.w - 2u * pad : 0, r.h);
    draw_text_box(ctx->surface, tr, button->text, fg, scale,
                  GFX_ALIGN_CENTER, GFX_VALIGN_MIDDLE);
}

void gfx_button_init(gfx_button_t* button, uint32 id, const char* text,
                     gfx_widget_activate_fn on_activate, void* user_data) {
    if (!button) {
        return;
    }
    memset(button, 0, sizeof(*button));
    gfx_widget_init(&button->base, GFX_WIDGET_KIND_BUTTON, id);
    button->text = text;
    button->base.draw = button_draw;
    button->base.focusable = 1;
    button->base.activate_on_release = 1;
    button->base.on_activate = on_activate;
    button->base.user_data = user_data;
}

void gfx_button_set_text(gfx_button_t* button, const char* text) {
    if (button) {
        button->text = text;
    }
}

static void list_row_draw(gfx_widget_t* w, const gfx_widget_draw_ctx_t* ctx) {
    gfx_list_row_t* row = (gfx_list_row_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme) {
        return;
    }
    gfx_rect_t r = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (gfx_rect_empty(r)) {
        return;
    }
    gfx_color_t bg = GFX_ARGB(0, 0, 0, 0);
    if (!w->enabled) {
        bg = theme->colors.surface;
    } else if (w->state & GFX_WIDGET_STATE_SELECTED) {
        bg = theme->colors.selection;
    } else if (w->state & GFX_WIDGET_STATE_PRESSED) {
        bg = theme->colors.pressed;
    } else if (w->state & GFX_WIDGET_STATE_HOVERED) {
        bg = theme->colors.hover;
    }
    if (GFX_ALPHA(bg) != 0) {
        gfx_fill(ctx->surface, r, bg);
    }
    uint32 scale = widget_text_scale(layout, 0);
    uint32 pad = layout ? layout->padding_small : 4;
    gfx_color_t fg = w->enabled ? theme->colors.text : theme->colors.disabled;
    sint32 tx = r.x + (sint32)pad;
    if (row->show_icon && r.w > pad * 3u) {
        uint32 ic = 8u * scale;
        gfx_rect_t ir = gfx_rect_make(r.x + (sint32)pad,
                                      r.y + (sint32)((r.h > ic ? (r.h - ic) / 2u : 0u)),
                                      ic, ic);
        gfx_fill(ctx->surface, ir, theme->colors.accent);
        tx += (sint32)(ic + pad);
    }
    if (r.x + (sint32)r.w > tx) {
        uint32 avail = (uint32)(r.x + (sint32)r.w - tx);
        if (avail > 2u * pad) {
            avail -= 2u * pad;
        }
        gfx_rect_t tr = gfx_rect_make(tx, r.y, avail, r.h);
        draw_text_box(ctx->surface, tr, row->text, fg, scale,
                      GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    }
    if (row->detail) {
        gfx_rect_t dr = gfx_rect_make(r.x + (sint32)pad, r.y,
                                      r.w > 2u * pad ? r.w - 2u * pad : 0, r.h);
        draw_text_box(ctx->surface, dr, row->detail, theme->colors.muted_text,
                      scale, GFX_ALIGN_RIGHT, GFX_VALIGN_MIDDLE);
    }
}

void gfx_list_row_init(gfx_list_row_t* row, uint32 id, const char* text,
                       const char* detail) {
    if (!row) {
        return;
    }
    memset(row, 0, sizeof(*row));
    gfx_widget_init(&row->base, GFX_WIDGET_KIND_LIST_ROW, id);
    row->text = text;
    row->detail = detail;
    row->show_icon = 1;
    row->base.draw = list_row_draw;
    row->base.focusable = 1;
}

/* ---- list view ---- */

static uint32 list_row_height(const gfx_list_view_t* list,
                              const gfx_layout_t* layout) {
    if (list->row_height != 0) {
        return list->row_height;
    }
    if (layout && layout->list_row_height != 0) {
        return layout->list_row_height;
    }
    return 16;
}

static uint32 list_visible_rows_for(const gfx_list_view_t* list, uint32 h,
                                    const gfx_layout_t* layout) {
    uint32 rh = list_row_height(list, layout);
    if (rh == 0) {
        rh = 1;
    }
    uint32 rows = h / rh;
    if (rows == 0) {
        rows = 1;
    }
    return rows;
}

static uint32 list_max_first(const gfx_list_view_t* list) {
    if (list->visible_rows == 0 || list->item_count <= list->visible_rows) {
        return 0;
    }
    return list->item_count - list->visible_rows;
}

static void list_clamp_first(gfx_list_view_t* list) {
    uint32 max_first = list_max_first(list);
    if (list->first_row > max_first) {
        list->first_row = max_first;
    }
}

static void list_view_layout(gfx_widget_t* w, gfx_rect_t bounds,
                             const gfx_theme_t* theme,
                             const gfx_layout_t* layout) {
    (void)theme;
    gfx_list_view_t* list = (gfx_list_view_t*)w;
    if (list->row_height == 0 && layout && layout->list_row_height != 0) {
        list->row_height = layout->list_row_height;
    }
    list->visible_rows = list_visible_rows_for(list, bounds.h, layout);
    list_clamp_first(list);
}

static void list_view_draw_rows(gfx_widget_t* w,
                                const gfx_widget_draw_ctx_t* ctx) {
    gfx_list_view_t* list = (gfx_list_view_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme) {
        return;
    }
    gfx_rect_t r = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (gfx_rect_empty(r)) {
        return;
    }
    gfx_fill(ctx->surface, r, theme->colors.surface);
    uint32 rh = list_row_height(list, layout);
    if (rh == 0) {
        rh = 1;
    }
    uint32 visible = list_visible_rows_for(list, r.h, layout);
    list->visible_rows = visible;
    list_clamp_first(list);
    uint32 sbw = 0;
    if (list->show_scrollbar && layout && layout->scrollbar_width < r.w) {
        sbw = layout->scrollbar_width;
    }
    uint32 content_w = r.w > sbw ? r.w - sbw : r.w;
    uint32 scale = widget_text_scale(layout, 0);
    uint32 pad = layout ? layout->padding_small : 4;
    for (uint32 row = 0; row < visible; row++) {
        uint32 index = list->first_row + row;
        if (index >= list->item_count) {
            break;
        }
        const gfx_list_item_t* item = &list->items[index];
        gfx_rect_t rr = gfx_rect_make(r.x, r.y + (sint32)(row * rh),
                                      content_w, rh);
        gfx_color_t fg = theme->colors.text;
        if (index == list->selected) {
            gfx_fill(ctx->surface, rr, theme->colors.selection);
        } else if (index == list->hover_row) {
            gfx_fill(ctx->surface, rr, theme->colors.hover);
        }
        gfx_rect_t tr = gfx_rect_make(rr.x + (sint32)pad, rr.y,
                                      rr.w > 2u * pad ? rr.w - 2u * pad : 0,
                                      rr.h);
        draw_text_box(ctx->surface, tr, item->text, fg, scale,
                      GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    }
    if (sbw != 0) {
        gfx_rect_t track = gfx_rect_make(r.x + (sint32)content_w, r.y,
                                         sbw, r.h);
        gfx_fill(ctx->surface, track, theme->colors.background);
        gfx_stroke_rect(ctx->surface, track, theme->colors.border);
        uint32 max_first = list_max_first(list);
        uint32 track_h = track.h > 2u ? track.h - 2u : track.h;
        uint32 thumb_h;
        if (list->item_count == 0 || list->item_count <= visible) {
            thumb_h = track_h;
        } else {
            thumb_h = (track_h * visible) / list->item_count;
            if (thumb_h < 8u) {
                thumb_h = track_h > 8u ? 8u : track_h;
            }
        }
        sint32 thumb_y = (sint32)(track.y + 1);
        if (max_first > 0 && track_h > thumb_h) {
            thumb_y += (sint32)(((track_h - thumb_h) * list->first_row) /
                                max_first);
        }
        gfx_rect_t thumb = gfx_rect_make(track.x + 1, thumb_y,
                                         track.w > 2u ? track.w - 2u : track.w,
                                         thumb_h);
        gfx_fill(ctx->surface, thumb, theme->colors.accent);
    }
}

static int list_row_at(const gfx_list_view_t* list, sint32 lx, sint32 ly,
                       const gfx_layout_t* layout) {
    if (lx < 0 || ly < 0) {
        return -1;
    }
    if ((uint32)lx >= list->base.bounds.w || (uint32)ly >= list->base.bounds.h) {
        return -1;
    }
    uint32 rh = list_row_height(list, layout);
    if (rh == 0) {
        rh = 1;
    }
    uint32 row = (uint32)ly / rh;
    if (row >= list->visible_rows) {
        return -1;
    }
    uint32 index = list->first_row + row;
    if (index >= list->item_count) {
        return -1;
    }
    return (int)index;
}

static void list_point_local(gfx_widget_t* w, const gfx_event_t* event,
                             sint32* lx, sint32* ly) {
    sint32 ax = 0;
    sint32 ay = 0;
    gfx_widget_abs_origin(w, &ax, &ay);
    *lx = event->data.pointer.x - ax;
    *ly = event->data.pointer.y - ay;
}

static int list_view_event(gfx_widget_t* w, const gfx_event_t* event) {
    gfx_list_view_t* list = (gfx_list_view_t*)w;
    switch (event->type) {
        case GFX_EVENT_POINTER_MOVE: {
            sint32 lx = 0, ly = 0;
            list_point_local(w, event, &lx, &ly);
            int row = list_row_at(list, lx, ly, NULL);
            uint32 hover = row >= 0 ? (uint32)row : GFX_LIST_NONE;
            if (list->hover_row != hover) {
                list->hover_row = hover;
                return 1;
            }
            return 1;
        }
        case GFX_EVENT_POINTER_DOWN: {
            if ((event->data.pointer.buttons & GFX_POINTER_BUTTON_LEFT) == 0 &&
                event->data.pointer.buttons != 0) {
                return 0;
            }
            sint32 lx = 0, ly = 0;
            list_point_local(w, event, &lx, &ly);
            int row = list_row_at(list, lx, ly, NULL);
            if (row >= 0) {
                gfx_list_view_set_selected(list, (uint32)row);
                w->state |= GFX_WIDGET_STATE_PRESSED;
                return 1;
            }
            return 0;
        }
        case GFX_EVENT_POINTER_UP: {
            w->state &= ~GFX_WIDGET_STATE_PRESSED;
            sint32 lx = 0, ly = 0;
            list_point_local(w, event, &lx, &ly);
            int row = list_row_at(list, lx, ly, NULL);
            if (row >= 0 && (uint32)row == list->selected &&
                w->on_activate) {
                w->on_activate(w, w->user_data);
            }
            return 1;
        }
        case GFX_EVENT_POINTER_WHEEL: {
            sint32 delta = event->data.pointer.wheel_delta;
            if (delta == 0) {
                return 0;
            }
            sint32 rows = delta / 120;
            if (rows == 0) {
                rows = delta > 0 ? 1 : -1;
            }
            gfx_list_view_scroll_rows(list, -rows);
            return 1;
        }
        case GFX_EVENT_KEY_DOWN: {
            uint32 key = event->data.key.keycode;
            uint32 count = list->item_count;
            if (count == 0) {
                return 0;
            }
            sint32 selected = list->selected == GFX_LIST_NONE ?
                -1 : (sint32)list->selected;
            uint32 visible = list->visible_rows ? list->visible_rows : 1;
            if (key == GFX_KEY_DOWN) {
                if (selected < 0) {
                    gfx_list_view_set_selected(list, 0);
                } else if ((uint32)selected + 1u < count) {
                    gfx_list_view_set_selected(list, (uint32)selected + 1u);
                }
                return 1;
            }
            if (key == GFX_KEY_UP) {
                if (selected > 0) {
                    gfx_list_view_set_selected(list, (uint32)selected - 1u);
                }
                return 1;
            }
            if (key == GFX_KEY_PAGEDOWN) {
                uint32 next = selected < 0 ? 0 :
                    (uint32)selected + visible;
                if (next >= count) {
                    next = count - 1u;
                }
                gfx_list_view_set_selected(list, next);
                return 1;
            }
            if (key == GFX_KEY_PAGEUP) {
                uint32 prev = selected < 0 ? 0 :
                    ((uint32)selected > visible ? (uint32)selected - visible : 0);
                gfx_list_view_set_selected(list, prev);
                return 1;
            }
            if (key == GFX_KEY_HOME) {
                gfx_list_view_set_selected(list, 0);
                return 1;
            }
            if (key == GFX_KEY_END) {
                gfx_list_view_set_selected(list, count - 1u);
                return 1;
            }
            return 0;
        }
        default:
            return 0;
    }
}

void gfx_list_view_init(gfx_list_view_t* list, uint32 id,
                        const gfx_list_item_t* items, uint32 item_count) {
    if (!list) {
        return;
    }
    memset(list, 0, sizeof(*list));
    gfx_widget_init(&list->base, GFX_WIDGET_KIND_LIST_VIEW, id);
    list->items = items;
    list->item_count = item_count;
    list->selected = item_count != 0 ? 0 : GFX_LIST_NONE;
    list->first_row = 0;
    list->visible_rows = 0;
    list->hover_row = GFX_LIST_NONE;
    list->row_height = 0;
    list->show_scrollbar = 1;
    list->base.draw = list_view_draw_rows;
    list->base.on_event = list_view_event;
    list->base.on_layout = list_view_layout;
    list->base.focusable = 1;
    list->base.clip_children = 1;
    list->base.activate_on_release = 0;
}

void gfx_list_view_set_items(gfx_list_view_t* list,
                             const gfx_list_item_t* items,
                             uint32 item_count) {
    if (!list) {
        return;
    }
    list->items = items;
    list->item_count = item_count;
    if (item_count == 0) {
        list->selected = GFX_LIST_NONE;
    } else if (list->selected >= item_count) {
        list->selected = item_count - 1u;
    }
    list->first_row = 0;
    list->hover_row = GFX_LIST_NONE;
    list_clamp_first(list);
}

int gfx_list_view_set_selected(gfx_list_view_t* list, uint32 index) {
    if (!list || index >= list->item_count) {
        return -1;
    }
    int changed = list->selected != index;
    list->selected = index;
    gfx_list_view_ensure_visible(list, index);
    if (changed && list->on_select) {
        list->on_select(&list->base, index, list->base.user_data);
    }
    return 0;
}

void gfx_list_view_set_callbacks(gfx_list_view_t* list,
                                 gfx_list_select_fn on_select,
                                 gfx_widget_activate_fn on_activate,
                                 void* user_data) {
    if (!list) {
        return;
    }
    list->on_select = on_select;
    list->on_activate = on_activate;
    list->base.user_data = user_data;
    list->base.on_activate = on_activate;
}

int gfx_list_view_scroll_rows(gfx_list_view_t* list, sint32 delta_rows) {
    if (!list) {
        return -1;
    }
    uint32 max_first = list_max_first(list);
    sint64 next = (sint64)list->first_row + (sint64)delta_rows;
    if (next < 0) {
        next = 0;
    }
    if (next > (sint64)max_first) {
        next = (sint64)max_first;
    }
    list->first_row = (uint32)next;
    return 0;
}

void gfx_list_view_ensure_visible(gfx_list_view_t* list, uint32 index) {
    if (!list || index >= list->item_count) {
        return;
    }
    uint32 visible = list->visible_rows ? list->visible_rows : 1;
    if (index < list->first_row) {
        list->first_row = index;
    } else if (index >= list->first_row + visible) {
        list->first_row = index - visible + 1u;
    }
    list_clamp_first(list);
}

uint32 gfx_list_view_first_row(const gfx_list_view_t* list) {
    return list ? list->first_row : 0;
}

uint32 gfx_list_view_visible_rows(const gfx_list_view_t* list) {
    return list ? list->visible_rows : 0;
}

uint32 gfx_list_view_selected(const gfx_list_view_t* list) {
    return list ? list->selected : GFX_LIST_NONE;
}

/* ---- scrollbar ---- */

static uint32 scrollbar_max_value(const gfx_scrollbar_t* sb) {
    if (sb->total > sb->page) {
        return sb->total - sb->page;
    }
    return 0;
}

static void scrollbar_thumb_geometry(const gfx_scrollbar_t* sb,
                                     gfx_rect_t track, gfx_rect_t* thumb,
                                     uint32* track_len, uint32* thumb_len,
                                     uint32* thumb_pos) {
    uint32 len = sb->vertical ? track.h : track.w;
    uint32 tlen;
    if (sb->total == 0 || sb->page >= sb->total) {
        tlen = len;
    } else {
        tlen = (uint32)(((uint64)len * sb->page) / sb->total);
        if (tlen < 8u) {
            tlen = len > 8u ? 8u : len;
        }
        if (tlen > len) {
            tlen = len;
        }
    }
    uint32 max_value = scrollbar_max_value(sb);
    uint32 pos = 0;
    if (max_value > 0 && len > tlen) {
        pos = (uint32)(((uint64)(len - tlen) * sb->value) / max_value);
    }
    if (track_len) *track_len = len;
    if (thumb_len) *thumb_len = tlen;
    if (thumb_pos) *thumb_pos = pos;
    if (thumb) {
        if (sb->vertical) {
            *thumb = gfx_rect_make(track.x, track.y + (sint32)pos,
                                   track.w, tlen);
        } else {
            *thumb = gfx_rect_make(track.x + (sint32)pos, track.y,
                                   tlen, track.h);
        }
    }
}

static void scrollbar_draw(gfx_widget_t* w, const gfx_widget_draw_ctx_t* ctx) {
    gfx_scrollbar_t* sb = (gfx_scrollbar_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    if (!theme) {
        return;
    }
    gfx_rect_t track = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (gfx_rect_empty(track)) {
        return;
    }
    gfx_fill(ctx->surface, track, theme->colors.background);
    gfx_stroke_rect(ctx->surface, track, theme->colors.border);
    gfx_rect_t thumb;
    scrollbar_thumb_geometry(sb, track, &thumb, NULL, NULL, NULL);
    if (gfx_rect_empty(thumb)) {
        return;
    }
    gfx_color_t tc = theme->colors.accent;
    if (sb->dragging) {
        tc = theme->colors.pressed;
    } else if (w->state & GFX_WIDGET_STATE_HOVERED) {
        tc = theme->colors.selection;
    }
    gfx_fill(ctx->surface, thumb, tc);
}

static void scrollbar_set_value(gfx_scrollbar_t* sb, uint32 value) {
    uint32 max_value = scrollbar_max_value(sb);
    if (value > max_value) {
        value = max_value;
    }
    if (value != sb->value) {
        sb->value = value;
        if (sb->on_change) {
            sb->on_change(&sb->base, value, sb->base.user_data);
        }
    }
}

static void scrollbar_drag_to(gfx_scrollbar_t* sb, sint32 lx, sint32 ly) {
    if (!sb->drag_active) {
        return;
    }
    gfx_rect_t track = gfx_rect_make(0, 0, sb->base.bounds.w,
                                     sb->base.bounds.h);
    uint32 track_len = 0, thumb_len = 0, thumb_pos = 0;
    scrollbar_thumb_geometry(sb, track, NULL, &track_len, &thumb_len,
                             &thumb_pos);
    (void)thumb_pos;
    if (track_len <= thumb_len) {
        scrollbar_set_value(sb, 0);
        return;
    }
    uint32 coord = sb->vertical ? (uint32)(ly < 0 ? 0 : ly) :
                                  (uint32)(lx < 0 ? 0 : lx);
    if (coord < sb->drag_offset) {
        coord = sb->drag_offset;
    }
    uint32 pos = coord - sb->drag_offset;
    uint32 max_pos = track_len - thumb_len;
    if (pos > max_pos) {
        pos = max_pos;
    }
    uint32 max_value = scrollbar_max_value(sb);
    uint32 value = max_pos == 0 ? 0 :
        (uint32)(((uint64)pos * max_value) / max_pos);
    scrollbar_set_value(sb, value);
}

static int scrollbar_event(gfx_widget_t* w, const gfx_event_t* event) {
    gfx_scrollbar_t* sb = (gfx_scrollbar_t*)w;
    switch (event->type) {
        case GFX_EVENT_POINTER_DOWN: {
            if (event->data.pointer.buttons != 0 &&
                !(event->data.pointer.buttons & GFX_POINTER_BUTTON_LEFT)) {
                return 0;
            }
            sint32 lx = 0, ly = 0;
            list_point_local(w, event, &lx, &ly);
            gfx_rect_t track = gfx_rect_make(0, 0, w->bounds.w, w->bounds.h);
            gfx_rect_t thumb;
            uint32 thumb_len = 0, thumb_pos = 0;
            scrollbar_thumb_geometry(sb, track, &thumb, NULL, &thumb_len,
                                     &thumb_pos);
            (void)thumb_len;
            uint32 coord = sb->vertical ? (uint32)(ly < 0 ? 0 : ly) :
                                          (uint32)(lx < 0 ? 0 : lx);
            if (!widget_rect_contains(thumb, lx, ly)) {
                sb->drag_offset = thumb_len / 2u;
                sb->dragging = 1;
                sb->drag_active = 1;
                scrollbar_drag_to(sb, lx, ly);
            } else {
                sb->drag_offset = coord - thumb_pos;
                sb->dragging = 1;
                sb->drag_active = 1;
            }
            w->state |= GFX_WIDGET_STATE_PRESSED;
            return 1;
        }
        case GFX_EVENT_POINTER_MOVE: {
            if (sb->dragging && sb->drag_active) {
                sint32 lx = 0, ly = 0;
                list_point_local(w, event, &lx, &ly);
                scrollbar_drag_to(sb, lx, ly);
                return 1;
            }
            return 0;
        }
        case GFX_EVENT_POINTER_UP: {
            sb->dragging = 0;
            sb->drag_active = 0;
            w->state &= ~GFX_WIDGET_STATE_PRESSED;
            return 1;
        }
        case GFX_EVENT_POINTER_WHEEL: {
            sint32 delta = event->data.pointer.wheel_delta;
            if (delta == 0) {
                return 0;
            }
            uint32 step = sb->page > 4u ? sb->page / 4u : 1u;
            if (delta > 0) {
                scrollbar_set_value(sb, sb->value > step ?
                                    sb->value - step : 0);
            } else {
                scrollbar_set_value(sb, sb->value + step);
            }
            return 1;
        }
        case GFX_EVENT_KEY_DOWN: {
            uint32 key = event->data.key.keycode;
            uint32 step = sb->page > 4u ? sb->page / 4u : 1u;
            if ((sb->vertical && key == GFX_KEY_DOWN) ||
                (!sb->vertical && key == GFX_KEY_RIGHT)) {
                scrollbar_set_value(sb, sb->value + step);
                return 1;
            }
            if ((sb->vertical && key == GFX_KEY_UP) ||
                (!sb->vertical && key == GFX_KEY_LEFT)) {
                scrollbar_set_value(sb, sb->value > step ?
                                    sb->value - step : 0);
                return 1;
            }
            if (key == GFX_KEY_HOME) {
                scrollbar_set_value(sb, 0);
                return 1;
            }
            if (key == GFX_KEY_END) {
                scrollbar_set_value(sb, scrollbar_max_value(sb));
                return 1;
            }
            return 0;
        }
        default:
            return 0;
    }
}

void gfx_scrollbar_init(gfx_scrollbar_t* scrollbar, uint32 id, uint8 vertical,
                        gfx_scrollbar_change_fn on_change, void* user_data) {
    if (!scrollbar) {
        return;
    }
    memset(scrollbar, 0, sizeof(*scrollbar));
    gfx_widget_init(&scrollbar->base, GFX_WIDGET_KIND_SCROLLBAR, id);
    scrollbar->base.draw = scrollbar_draw;
    scrollbar->base.on_event = scrollbar_event;
    scrollbar->base.focusable = 1;
    scrollbar->base.user_data = user_data;
    scrollbar->vertical = vertical ? 1 : 0;
    scrollbar->value = 0;
    scrollbar->page = 1;
    scrollbar->total = 1;
    scrollbar->on_change = on_change;
}

void gfx_scrollbar_set_range(gfx_scrollbar_t* scrollbar, uint32 value,
                             uint32 page, uint32 total) {
    if (!scrollbar) {
        return;
    }
    if (page == 0) {
        page = 1;
    }
    scrollbar->page = page;
    scrollbar->total = total;
    uint32 max_value = scrollbar_max_value(scrollbar);
    scrollbar->value = value > max_value ? max_value : value;
}

uint32 gfx_scrollbar_value(const gfx_scrollbar_t* scrollbar) {
    return scrollbar ? scrollbar->value : 0;
}

/* ---- text preview ---- */

static uint32 preview_line_height(const gfx_layout_t* layout) {
    if (layout && layout->line_height != 0) {
        return layout->line_height;
    }
    return 10;
}

static uint32 text_count_lines(const char* text) {
    if (!text || text[0] == '\0') {
        return 0;
    }
    uint32 lines = 1;
    for (const char* p = text; *p; p++) {
        if (*p == '\n') {
            lines++;
        }
    }
    return lines;
}

static const char* text_find_line(const char* text, uint32 line) {
    if (!text) {
        return NULL;
    }
    const char* p = text;
    while (*p && line > 0) {
        if (*p == '\n') {
            line--;
        }
        p++;
    }
    if (line > 0) {
        return NULL;
    }
    return p;
}

static void text_preview_clamp_scroll(gfx_text_preview_t* preview) {
    uint32 visible = preview->visible_lines ? preview->visible_lines : 1;
    uint32 max_scroll = preview->total_lines > visible ?
        preview->total_lines - visible : 0;
    if (preview->base.scroll_y < 0) {
        preview->base.scroll_y = 0;
    }
    if ((uint32)preview->base.scroll_y > max_scroll) {
        preview->base.scroll_y = (sint32)max_scroll;
    }
}

static void text_preview_layout(gfx_widget_t* w, gfx_rect_t bounds,
                                const gfx_theme_t* theme,
                                const gfx_layout_t* layout) {
    (void)theme;
    gfx_text_preview_t* preview = (gfx_text_preview_t*)w;
    uint32 lh = preview_line_height(layout);
    if (lh == 0) {
        lh = 1;
    }
    uint32 visible = bounds.h / lh;
    if (visible == 0) {
        visible = 1;
    }
    preview->visible_lines = visible;
    preview->total_lines = text_count_lines(preview->text);
    text_preview_clamp_scroll(preview);
}

static void text_preview_draw(gfx_widget_t* w,
                              const gfx_widget_draw_ctx_t* ctx) {
    gfx_text_preview_t* preview = (gfx_text_preview_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme) {
        return;
    }
    gfx_rect_t r = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (gfx_rect_empty(r)) {
        return;
    }
    gfx_fill(ctx->surface, r, theme->colors.surface);
    gfx_stroke_rect(ctx->surface, r, theme->colors.border);
    uint32 lh = preview_line_height(layout);
    if (lh == 0) {
        lh = 1;
    }
    uint32 visible = w->bounds.h / lh;
    if (visible == 0) {
        visible = 1;
    }
    preview->visible_lines = visible;
    preview->total_lines = text_count_lines(preview->text);
    text_preview_clamp_scroll(preview);
    if (!preview->text) {
        return;
    }
    uint32 scale = widget_text_scale(layout, 0);
    uint32 pad = layout ? layout->padding_small : 4;
    uint32 avail_w = r.w > 2u * pad ? r.w - 2u * pad : 0;
    for (uint32 row = 0; row < visible; row++) {
        uint32 line = (uint32)preview->base.scroll_y + row;
        if (line >= preview->total_lines) {
            break;
        }
        const char* start = text_find_line(preview->text, line);
        if (!start || *start == '\0') {
            continue;
        }
        gfx_rect_t line_rect = gfx_rect_make(r.x + (sint32)pad,
                                             r.y + (sint32)(row * lh),
                                             avail_w, lh);
        draw_text_box(ctx->surface, line_rect, start, theme->colors.text,
                      scale, GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    }
}

static int preview_event_scroll(gfx_widget_t* w, const gfx_event_t* event) {
    gfx_text_preview_t* preview = (gfx_text_preview_t*)w;
    uint32 visible = preview->visible_lines ? preview->visible_lines : 1;
    uint32 max_scroll = preview->total_lines > visible ?
        preview->total_lines - visible : 0;
    sint32 old = preview->base.scroll_y;
    if (event->type == GFX_EVENT_POINTER_WHEEL) {
        sint32 delta = event->data.pointer.wheel_delta;
        if (delta == 0) {
            return 0;
        }
        sint32 rows = delta / 120;
        if (rows == 0) {
            rows = delta > 0 ? 1 : -1;
        }
        preview->base.scroll_y -= rows;
    } else if (event->type == GFX_EVENT_KEY_DOWN) {
        uint32 key = event->data.key.keycode;
        if (key == GFX_KEY_DOWN) {
            preview->base.scroll_y += 1;
        } else if (key == GFX_KEY_UP) {
            preview->base.scroll_y -= 1;
        } else if (key == GFX_KEY_PAGEDOWN) {
            preview->base.scroll_y += (sint32)visible;
        } else if (key == GFX_KEY_PAGEUP) {
            preview->base.scroll_y -= (sint32)visible;
        } else if (key == GFX_KEY_HOME) {
            preview->base.scroll_y = 0;
        } else if (key == GFX_KEY_END) {
            preview->base.scroll_y = (sint32)max_scroll;
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    if (preview->base.scroll_y < 0) {
        preview->base.scroll_y = 0;
    }
    if ((uint32)preview->base.scroll_y > max_scroll) {
        preview->base.scroll_y = (sint32)max_scroll;
    }
    return preview->base.scroll_y != old || max_scroll != 0;
}

void gfx_text_preview_init(gfx_text_preview_t* preview, uint32 id,
                           const char* text) {
    if (!preview) {
        return;
    }
    memset(preview, 0, sizeof(*preview));
    gfx_widget_init(&preview->base, GFX_WIDGET_KIND_TEXT_PREVIEW, id);
    preview->text = text;
    preview->visible_lines = 0;
    preview->total_lines = text_count_lines(text);
    preview->base.draw = text_preview_draw;
    preview->base.on_event = preview_event_scroll;
    preview->base.on_layout = text_preview_layout;
    preview->base.focusable = 1;
    preview->base.clip_children = 1;
}

void gfx_text_preview_set_text(gfx_text_preview_t* preview,
                               const char* text) {
    if (!preview) {
        return;
    }
    preview->text = text;
    preview->total_lines = text_count_lines(text);
    preview->base.scroll_y = 0;
    text_preview_clamp_scroll(preview);
}

/* ---- hex preview ---- */

static uint32 hex_row_count(const gfx_hex_preview_t* preview) {
    uint32 bpr = preview->bytes_per_row ? preview->bytes_per_row : 16u;
    if (preview->size == 0) {
        return 0;
    }
    return (preview->size + bpr - 1u) / bpr;
}

static void hex_clamp_scroll(gfx_hex_preview_t* preview) {
    uint32 visible = preview->visible_rows ? preview->visible_rows : 1;
    uint32 total = preview->total_rows;
    uint32 max_scroll = total > visible ? total - visible : 0;
    if (preview->base.scroll_y < 0) {
        preview->base.scroll_y = 0;
    }
    if ((uint32)preview->base.scroll_y > max_scroll) {
        preview->base.scroll_y = (sint32)max_scroll;
    }
}

static void hex_preview_layout(gfx_widget_t* w, gfx_rect_t bounds,
                               const gfx_theme_t* theme,
                               const gfx_layout_t* layout) {
    (void)theme;
    gfx_hex_preview_t* preview = (gfx_hex_preview_t*)w;
    uint32 lh = preview_line_height(layout);
    if (lh == 0) {
        lh = 1;
    }
    uint32 visible = bounds.h / lh;
    if (visible == 0) {
        visible = 1;
    }
    preview->visible_rows = visible;
    preview->total_rows = hex_row_count(preview);
    hex_clamp_scroll(preview);
}

static char hex_digit(uint32 value) {
    value &= 0xFu;
    return (char)(value < 10u ? ('0' + value) : ('A' + (value - 10u)));
}

static void hex_format_row(const gfx_hex_preview_t* preview, uint32 row,
                           char* out, uint32 out_size) {
    uint32 bpr = preview->bytes_per_row ? preview->bytes_per_row : 16u;
    if (bpr > GFX_HEX_PREVIEW_BYTES_PER_ROW) {
        bpr = GFX_HEX_PREVIEW_BYTES_PER_ROW;
    }
    uint32 offset = preview->base_offset + row * bpr;
    uint32 pos = 0;
    for (sint32 shift = 28; shift >= 0 && pos + 1u < out_size; shift -= 4) {
        out[pos++] = hex_digit(offset >> (uint32)shift);
    }
    if (pos + 2u < out_size) {
        out[pos++] = ':';
        out[pos++] = ' ';
    }
    uint32 row_start = row * bpr;
    uint32 avail = preview->size > row_start ?
        preview->size - row_start : 0;
    if (avail > bpr) {
        avail = bpr;
    }
    for (uint32 i = 0; i < avail && pos + 3u < out_size; i++) {
        uint8_t b = preview->data ? preview->data[row_start + i] : 0;
        out[pos++] = hex_digit(b >> 4);
        out[pos++] = hex_digit(b);
        out[pos++] = ' ';
    }
    if (pos + 2u < out_size) {
        out[pos++] = '|';
    }
    for (uint32 i = 0; i < avail && pos + 1u < out_size; i++) {
        uint8_t b = preview->data ? preview->data[row_start + i] : 0;
        out[pos++] = (b >= 32u && b < 127u) ? (char)b : '.';
    }
    out[pos] = '\0';
}

static void hex_preview_draw(gfx_widget_t* w,
                             const gfx_widget_draw_ctx_t* ctx) {
    gfx_hex_preview_t* preview = (gfx_hex_preview_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme) {
        return;
    }
    gfx_rect_t r = gfx_rect_make(ctx->x, ctx->y, w->bounds.w, w->bounds.h);
    if (gfx_rect_empty(r)) {
        return;
    }
    gfx_fill(ctx->surface, r, theme->colors.surface);
    gfx_stroke_rect(ctx->surface, r, theme->colors.border);
    uint32 lh = preview_line_height(layout);
    if (lh == 0) {
        lh = 1;
    }
    uint32 visible = w->bounds.h / lh;
    if (visible == 0) {
        visible = 1;
    }
    preview->visible_rows = visible;
    preview->total_rows = hex_row_count(preview);
    hex_clamp_scroll(preview);
    uint32 scale = widget_text_scale(layout, 0);
    uint32 pad = layout ? layout->padding_small : 4;
    uint32 avail_w = r.w > 2u * pad ? r.w - 2u * pad : 0;
    for (uint32 row = 0; row < visible; row++) {
        uint32 index = (uint32)preview->base.scroll_y + row;
        if (index >= preview->total_rows) {
            break;
        }
        char buf[96];
        hex_format_row(preview, index, buf, sizeof(buf));
        gfx_rect_t line_rect = gfx_rect_make(r.x + (sint32)pad,
                                             r.y + (sint32)(row * lh),
                                             avail_w, lh);
        draw_text_box(ctx->surface, line_rect, buf, theme->colors.text,
                      scale, GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
    }
}

static int hex_preview_event(gfx_widget_t* w, const gfx_event_t* event) {
    gfx_hex_preview_t* preview = (gfx_hex_preview_t*)w;
    uint32 visible = preview->visible_rows ? preview->visible_rows : 1;
    uint32 max_scroll = preview->total_rows > visible ?
        preview->total_rows - visible : 0;
    sint32 old = preview->base.scroll_y;
    if (event->type == GFX_EVENT_POINTER_WHEEL) {
        sint32 delta = event->data.pointer.wheel_delta;
        if (delta == 0) {
            return 0;
        }
        sint32 rows = delta / 120;
        if (rows == 0) {
            rows = delta > 0 ? 1 : -1;
        }
        preview->base.scroll_y -= rows;
    } else if (event->type == GFX_EVENT_KEY_DOWN) {
        uint32 key = event->data.key.keycode;
        if (key == GFX_KEY_DOWN) {
            preview->base.scroll_y += 1;
        } else if (key == GFX_KEY_UP) {
            preview->base.scroll_y -= 1;
        } else if (key == GFX_KEY_PAGEDOWN) {
            preview->base.scroll_y += (sint32)visible;
        } else if (key == GFX_KEY_PAGEUP) {
            preview->base.scroll_y -= (sint32)visible;
        } else if (key == GFX_KEY_HOME) {
            preview->base.scroll_y = 0;
        } else if (key == GFX_KEY_END) {
            preview->base.scroll_y = (sint32)max_scroll;
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    if (preview->base.scroll_y < 0) {
        preview->base.scroll_y = 0;
    }
    if ((uint32)preview->base.scroll_y > max_scroll) {
        preview->base.scroll_y = (sint32)max_scroll;
    }
    return preview->base.scroll_y != old || max_scroll != 0;
}

void gfx_hex_preview_init(gfx_hex_preview_t* preview, uint32 id,
                          const uint8_t* data, uint32 size,
                          uint32 base_offset) {
    if (!preview) {
        return;
    }
    memset(preview, 0, sizeof(*preview));
    gfx_widget_init(&preview->base, GFX_WIDGET_KIND_HEX_PREVIEW, id);
    preview->data = data;
    preview->size = size;
    preview->base_offset = base_offset;
    preview->bytes_per_row = GFX_HEX_PREVIEW_BYTES_PER_ROW;
    preview->visible_rows = 0;
    preview->total_rows = hex_row_count(preview);
    preview->base.draw = hex_preview_draw;
    preview->base.on_event = hex_preview_event;
    preview->base.on_layout = hex_preview_layout;
    preview->base.focusable = 1;
    preview->base.clip_children = 1;
}

void gfx_hex_preview_set_data(gfx_hex_preview_t* preview,
                              const uint8_t* data, uint32 size,
                              uint32 base_offset) {
    if (!preview) {
        return;
    }
    preview->data = data;
    preview->size = size;
    preview->base_offset = base_offset;
    preview->total_rows = hex_row_count(preview);
    preview->base.scroll_y = 0;
    hex_clamp_scroll(preview);
}

/* ---- tab strip ---- */

static uint32 tab_strip_width(const gfx_tab_strip_t* tabs) {
    if (tabs->tab_count == 0) {
        return 1;
    }
    if (tabs->tab_width != 0) {
        return tabs->tab_width;
    }
    uint32 w = tabs->base.bounds.w / tabs->tab_count;
    return w != 0 ? w : 1;
}

static void tab_strip_layout(gfx_widget_t* w, gfx_rect_t bounds,
                             const gfx_theme_t* theme,
                             const gfx_layout_t* layout) {
    (void)theme;
    (void)layout;
    gfx_tab_strip_t* tabs = (gfx_tab_strip_t*)w;
    if (tabs->tab_count != 0) {
        uint32 w = bounds.w / tabs->tab_count;
        tabs->tab_width = w != 0 ? w : 1;
    } else {
        tabs->tab_width = 1;
    }
}

static void tab_strip_draw(gfx_widget_t* w,
                           const gfx_widget_draw_ctx_t* ctx) {
    gfx_tab_strip_t* tabs = (gfx_tab_strip_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    const gfx_layout_t* layout = ctx->layout;
    if (!theme || tabs->tab_count == 0) {
        return;
    }
    uint32 tw = tab_strip_width(tabs);
    uint32 h = w->bounds.h;
    uint32 scale = widget_text_scale(layout, 0);
    uint32 pad = layout ? layout->padding_small : 4;
    for (uint32 i = 0; i < tabs->tab_count; i++) {
        gfx_rect_t r = gfx_rect_make(ctx->x + (sint32)(i * tw), ctx->y,
                                     tw, h);
        if (r.x >= ctx->x + (sint32)w->bounds.w) {
            break;
        }
        gfx_color_t bg;
        if (i == tabs->active) {
            bg = theme->colors.selection;
        } else if ((sint32)i == tabs->hover_tab) {
            bg = theme->colors.hover;
        } else {
            bg = theme->colors.surface;
        }
        gfx_fill(ctx->surface, r, bg);
        gfx_stroke_rect(ctx->surface, r, theme->colors.border);
        if (i == tabs->active && r.h > 2u) {
            gfx_fill(ctx->surface,
                     gfx_rect_make(r.x + 1, r.y + 1, r.w > 2u ? r.w - 2u : 0,
                                   2u), theme->colors.accent);
        }
        gfx_rect_t tr = gfx_rect_make(r.x + (sint32)pad, r.y,
                                      r.w > 2u * pad ? r.w - 2u * pad : 0, r.h);
        draw_text_box(ctx->surface, tr, tabs->labels[i], theme->colors.text,
                      scale, GFX_ALIGN_CENTER, GFX_VALIGN_MIDDLE);
    }
}

static int tab_strip_event(gfx_widget_t* w, const gfx_event_t* event) {
    gfx_tab_strip_t* tabs = (gfx_tab_strip_t*)w;
    if (tabs->tab_count == 0) {
        return 0;
    }
    uint32 tw = tab_strip_width(tabs);
    if (event->type == GFX_EVENT_POINTER_MOVE ||
        event->type == GFX_EVENT_POINTER_DOWN) {
        sint32 lx = 0, ly = 0;
        list_point_local(w, event, &lx, &ly);
        sint32 hover = -1;
        if (lx >= 0 && ly >= 0 && (uint32)lx < w->bounds.w &&
            (uint32)ly < w->bounds.h) {
            uint32 idx = (uint32)lx / tw;
            if (idx < tabs->tab_count) {
                hover = (sint32)idx;
            }
        }
        if (event->type == GFX_EVENT_POINTER_MOVE) {
            tabs->hover_tab = hover;
            return 1;
        }
        if (event->data.pointer.buttons != 0 &&
            !(event->data.pointer.buttons & GFX_POINTER_BUTTON_LEFT)) {
            return 0;
        }
        if (hover >= 0) {
            gfx_tab_strip_set_active(tabs, (uint32)hover);
            return 1;
        }
        return 0;
    }
    if (event->type == GFX_EVENT_KEY_DOWN) {
        uint32 key = event->data.key.keycode;
        uint32 next = tabs->active;
        if (key == GFX_KEY_LEFT) {
            if (next > 0) next--;
        } else if (key == GFX_KEY_RIGHT) {
            if (next + 1u < tabs->tab_count) next++;
        } else if (key == GFX_KEY_HOME) {
            next = 0;
        } else if (key == GFX_KEY_END) {
            next = tabs->tab_count - 1u;
        } else {
            return 0;
        }
        gfx_tab_strip_set_active(tabs, next);
        return 1;
    }
    return 0;
}

void gfx_tab_strip_init(gfx_tab_strip_t* tabs, uint32 id,
                        const char* const* labels, uint32 count,
                        gfx_tab_change_fn on_change, void* user_data) {
    if (!tabs) {
        return;
    }
    memset(tabs, 0, sizeof(*tabs));
    gfx_widget_init(&tabs->base, GFX_WIDGET_KIND_TAB_STRIP, id);
    if (count > GFX_TAB_STRIP_MAX_TABS) {
        count = GFX_TAB_STRIP_MAX_TABS;
    }
    tabs->tab_count = count;
    for (uint32 i = 0; i < count; i++) {
        tabs->labels[i] = labels ? labels[i] : NULL;
    }
    tabs->active = 0;
    tabs->tab_width = 0;
    tabs->hover_tab = -1;
    tabs->on_change = on_change;
    tabs->base.draw = tab_strip_draw;
    tabs->base.on_event = tab_strip_event;
    tabs->base.on_layout = tab_strip_layout;
    tabs->base.focusable = 1;
    tabs->base.clip_children = 1;
    tabs->base.user_data = user_data;
}

int gfx_tab_strip_set_active(gfx_tab_strip_t* tabs, uint32 index) {
    if (!tabs || index >= tabs->tab_count) {
        return -1;
    }
    if (tabs->active == index) {
        return 0;
    }
    tabs->active = index;
    if (tabs->on_change) {
        tabs->on_change(&tabs->base, index, tabs->base.user_data);
    }
    return 0;
}

uint32 gfx_tab_strip_active(const gfx_tab_strip_t* tabs) {
    return tabs ? tabs->active : 0;
}

/* ---- window controls ---- */

static void controls_layout(gfx_widget_t* w, gfx_rect_t bounds,
                            const gfx_theme_t* theme,
                            const gfx_layout_t* layout) {
    gfx_window_controls_t* c = (gfx_window_controls_t*)w;
    uint32 size = layout ? layout->close_button_size : 0;
    if (size == 0 && theme) {
        size = theme->metrics.close_button_size;
    }
    if (size == 0) {
        size = 14;
    }
    uint32 gap = layout ? layout->controls_gap : 0;
    if (gap == 0) {
        gap = 4;
    }
    sint32 close_x = (sint32)bounds.w - (sint32)size - (sint32)gap;
    if (close_x < 0) {
        close_x = 0;
    }
    sint32 close_y = ((sint32)bounds.h - (sint32)size) / 2;
    if (close_y < 0) {
        close_y = 0;
    }
    sint32 max_x = close_x - (sint32)size - (sint32)gap;
    if (max_x < 0) {
        max_x = 0;
    }
    c->close_rect = gfx_rect_make(close_x, close_y, size, size);
    c->maximize_rect = gfx_rect_make(max_x, close_y, size, size);
}

static void controls_draw_button(gfx_widget_t* w,
                                 const gfx_widget_draw_ctx_t* ctx,
                                 gfx_rect_t local, uint32 action) {
    gfx_window_controls_t* c = (gfx_window_controls_t*)w;
    const gfx_theme_t* theme = ctx->theme;
    if (!theme || gfx_rect_empty(local)) {
        return;
    }
    gfx_rect_t r = gfx_rect_make(ctx->x + local.x, ctx->y + local.y,
                                 local.w, local.h);
    gfx_color_t glyph = theme->colors.text;
    if (c->pressed_action == action) {
        gfx_fill(ctx->surface, r,
                 action == GFX_WINDOW_CONTROL_CLOSE ?
                 theme->colors.error : theme->colors.pressed);
        if (action == GFX_WINDOW_CONTROL_CLOSE) {
            glyph = GFX_COLOR_WHITE;
        }
    } else if (c->hover_action == action) {
        gfx_fill(ctx->surface, r,
                 action == GFX_WINDOW_CONTROL_CLOSE ?
                 theme->colors.error : theme->colors.hover);
        if (action == GFX_WINDOW_CONTROL_CLOSE) {
            glyph = GFX_COLOR_WHITE;
        }
    }
    if (action == GFX_WINDOW_CONTROL_CLOSE) {
        if (r.w >= 6u && r.h >= 6u) {
            gfx_line(ctx->surface, r.x + 3, r.y + 3,
                     r.x + (sint32)r.w - 4, r.y + (sint32)r.h - 4, glyph);
            gfx_line(ctx->surface, r.x + (sint32)r.w - 4, r.y + 3,
                     r.x + 3, r.y + (sint32)r.h - 4, glyph);
        }
    } else if (action == GFX_WINDOW_CONTROL_MAXIMIZE) {
        if (r.w >= 8u && r.h >= 8u) {
            if (c->maximized) {
                gfx_stroke_rect(ctx->surface,
                                gfx_rect_make(r.x + 4, r.y + 2,
                                              r.w - 6u, r.h - 6u), glyph);
                gfx_stroke_rect(ctx->surface,
                                gfx_rect_make(r.x + 2, r.y + 4,
                                              r.w - 6u, r.h - 6u), glyph);
            } else {
                gfx_stroke_rect(ctx->surface,
                                gfx_rect_make(r.x + 3, r.y + 3,
                                              r.w - 6u, r.h - 6u), glyph);
            }
        }
    }
}

static void controls_draw(gfx_widget_t* w,
                          const gfx_widget_draw_ctx_t* ctx) {
    gfx_window_controls_t* c = (gfx_window_controls_t*)w;
    controls_draw_button(w, ctx, c->maximize_rect,
                         GFX_WINDOW_CONTROL_MAXIMIZE);
    controls_draw_button(w, ctx, c->close_rect, GFX_WINDOW_CONTROL_CLOSE);
}

static uint32 controls_hit(const gfx_window_controls_t* c, sint32 lx,
                           sint32 ly) {
    if (widget_rect_contains(c->close_rect, lx, ly)) {
        return GFX_WINDOW_CONTROL_CLOSE;
    }
    if (widget_rect_contains(c->maximize_rect, lx, ly)) {
        return GFX_WINDOW_CONTROL_MAXIMIZE;
    }
    return GFX_WINDOW_CONTROL_NONE;
}

static int controls_event(gfx_widget_t* w, const gfx_event_t* event) {
    gfx_window_controls_t* c = (gfx_window_controls_t*)w;
    sint32 lx = 0, ly = 0;
    list_point_local(w, event, &lx, &ly);
    if (event->type == GFX_EVENT_POINTER_MOVE) {
        uint32 action = controls_hit(c, lx, ly);
        if (c->hover_action != action) {
            c->hover_action = (uint8)action;
        }
        return 1;
    }
    if (event->type == GFX_EVENT_POINTER_DOWN) {
        if (event->data.pointer.buttons != 0 &&
            !(event->data.pointer.buttons & GFX_POINTER_BUTTON_LEFT)) {
            return 0;
        }
        uint32 action = controls_hit(c, lx, ly);
        if (action == GFX_WINDOW_CONTROL_NONE) {
            c->pressed_action = GFX_WINDOW_CONTROL_NONE;
            return 0;
        }
        c->pressed_action = (uint8)action;
        w->state |= GFX_WIDGET_STATE_PRESSED;
        return 1;
    }
    if (event->type == GFX_EVENT_POINTER_UP) {
        uint32 action = controls_hit(c, lx, ly);
        uint32 pressed = c->pressed_action;
        c->pressed_action = GFX_WINDOW_CONTROL_NONE;
        w->state &= ~GFX_WIDGET_STATE_PRESSED;
        if (pressed != GFX_WINDOW_CONTROL_NONE && action == pressed &&
            c->on_action) {
            c->on_action(w, action, w->user_data);
        }
        return pressed != GFX_WINDOW_CONTROL_NONE;
    }
    return 0;
}

void gfx_window_controls_init(gfx_window_controls_t* controls, uint32 id,
                              uint8 maximized,
                              gfx_window_control_fn on_action,
                              void* user_data) {
    if (!controls) {
        return;
    }
    memset(controls, 0, sizeof(*controls));
    gfx_widget_init(&controls->base, GFX_WIDGET_KIND_WINDOW_CONTROLS, id);
    controls->maximized = maximized ? 1 : 0;
    controls->hover_action = GFX_WINDOW_CONTROL_NONE;
    controls->pressed_action = GFX_WINDOW_CONTROL_NONE;
    controls->maximize_rect = gfx_rect_make(0, 0, 0, 0);
    controls->close_rect = gfx_rect_make(0, 0, 0, 0);
    controls->on_action = on_action;
    controls->base.draw = controls_draw;
    controls->base.on_event = controls_event;
    controls->base.on_layout = controls_layout;
    controls->base.focusable = 0;
    controls->base.user_data = user_data;
}

void gfx_window_controls_set_maximized(gfx_window_controls_t* controls,
                                       uint8 maximized) {
    if (controls) {
        controls->maximized = maximized ? 1 : 0;
    }
}

/* ------------------------------------------------------------------ */
/* Offscreen selftest                                                 */
/* ------------------------------------------------------------------ */

#define WTEST_W 192u
#define WTEST_H 128u

static gfx_color_t g_wtest_pixels[WTEST_W * WTEST_H];
static gfx_panel_t g_wtest_root;
static gfx_button_t g_wtest_btn_a;
static gfx_button_t g_wtest_btn_b;
static gfx_button_t g_wtest_btn_d;
static gfx_label_t g_wtest_label;
static gfx_list_view_t g_wtest_list;
static gfx_scrollbar_t g_wtest_scroll;
static gfx_tab_strip_t g_wtest_tabs;
static gfx_window_controls_t g_wtest_controls;
static uint32 g_wtest_count_a;
static uint32 g_wtest_count_b;
static uint32 g_wtest_count_d;
static uint32 g_wtest_list_selected;
static uint32 g_wtest_scroll_changes;
static uint32 g_wtest_tab_changes;
static uint32 g_wtest_control_actions;
static uint32 g_wtest_control_last;
static char g_wtest_hex_data[32];

static void wtest_activate_a(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    g_wtest_count_a++;
}

static void wtest_activate_b(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    g_wtest_count_b++;
}

static void wtest_activate_d(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    g_wtest_count_d++;
}

static void wtest_list_select(gfx_widget_t* w, uint32 index, void* user_data) {
    (void)w;
    (void)user_data;
    g_wtest_list_selected = index;
}

static void wtest_scroll_change(gfx_widget_t* w, uint32 value,
                                void* user_data) {
    (void)w;
    (void)user_data;
    (void)value;
    g_wtest_scroll_changes++;
}

static void wtest_tab_change(gfx_widget_t* w, uint32 index, void* user_data) {
    (void)w;
    (void)user_data;
    g_wtest_tab_changes++;
    (void)index;
}

static void wtest_control_action(gfx_widget_t* w, uint32 action,
                                 void* user_data) {
    (void)w;
    (void)user_data;
    g_wtest_control_actions++;
    g_wtest_control_last = action;
}

static int wtest_fail(const char* reason) {
    debug_print("GUI: widget selftest FAIL ");
    debug_print(reason);
    debug_print("\n");
    return -1;
}

static void wtest_dispatch_pointer(gfx_widget_tree_t* tree, uint32 type,
                                   sint32 x, sint32 y, uint32 buttons,
                                   sint32 wheel) {
    gfx_event_t ev;
    gfx_event_init_pointer(&ev, type, x, y, buttons, wheel);
    gfx_widget_tree_dispatch(tree, &ev);
}

static void wtest_dispatch_key(gfx_widget_tree_t* tree, uint32 key,
                               uint32 mods) {
    gfx_event_t ev;
    gfx_event_init_key(&ev, GFX_EVENT_KEY_DOWN, key, mods, 0);
    gfx_widget_tree_dispatch(tree, &ev);
}

static const gfx_list_item_t g_wtest_items[10] = {
    {"Alpha", "0", 0}, {"Bravo", "1", 1}, {"Charlie", "2", 2},
    {"Delta", "3", 3}, {"Echo", "4", 4}, {"Foxtrot", "5", 5},
    {"Golf", "6", 6}, {"Hotel", "7", 7}, {"India", "8", 8},
    {"Juliet", "9", 9}
};

static const char* const g_wtest_tab_labels[3] = {"One", "Two", "Three"};

int gfx_widget_selftest(void) {
    gfx_surface_t surface;
    gfx_damage_t dmg;
    gfx_widget_tree_t tree;
    gfx_layout_t layout;
    const gfx_theme_t* theme = gfx_theme_get();
    if (!theme) {
        return wtest_fail("theme");
    }
    if (gfx_surface_init(&surface, WTEST_W, WTEST_H, WTEST_W,
                         g_wtest_pixels) != 0) {
        return wtest_fail("surface");
    }
    gfx_surface_clear(&surface, GFX_RGB(1, 2, 3));
    gfx_surface_attach_damage(&surface, &dmg);
    gfx_theme_layout(1280, 800, &layout);

    g_wtest_count_a = 0;
    g_wtest_count_b = 0;
    g_wtest_count_d = 0;
    g_wtest_list_selected = GFX_LIST_NONE;
    g_wtest_scroll_changes = 0;
    g_wtest_tab_changes = 0;
    g_wtest_control_actions = 0;
    g_wtest_control_last = GFX_WINDOW_CONTROL_NONE;
    for (uint32 i = 0; i < sizeof(g_wtest_hex_data); i++) {
        g_wtest_hex_data[i] = (char)(i * 3u + 7u);
    }

    gfx_panel_init(&g_wtest_root, 1, "Root");
    g_wtest_root.base.bounds = gfx_rect_make(0, 0, WTEST_W, WTEST_H);
    gfx_button_init(&g_wtest_btn_a, 10, "A", wtest_activate_a, NULL);
    g_wtest_btn_a.base.bounds = gfx_rect_make(8, 8, 60, 22);
    gfx_button_init(&g_wtest_btn_b, 11, "B", wtest_activate_b, NULL);
    g_wtest_btn_b.base.bounds = gfx_rect_make(72, 8, 60, 22);
    gfx_button_init(&g_wtest_btn_d, 12, "D", wtest_activate_d, NULL);
    g_wtest_btn_d.base.bounds = gfx_rect_make(136, 8, 48, 22);
    gfx_widget_set_enabled(&g_wtest_btn_d.base, 0);
    gfx_label_init(&g_wtest_label, 20,
                   "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", GFX_TEXT_ROLE_TEXT);
    g_wtest_label.base.bounds = gfx_rect_make(8, 36, 80, 12);
    gfx_list_view_init(&g_wtest_list, 30, g_wtest_items, 10);
    g_wtest_list.base.bounds = gfx_rect_make(8, 54, 120, 60);
    gfx_list_view_set_callbacks(&g_wtest_list, wtest_list_select, NULL, NULL);
    gfx_scrollbar_init(&g_wtest_scroll, 40, 1, wtest_scroll_change, NULL);
    g_wtest_scroll.base.bounds = gfx_rect_make(160, 8, 12, 100);
    gfx_scrollbar_set_range(&g_wtest_scroll, 0, 10, 100);
    gfx_tab_strip_init(&g_wtest_tabs, 50, g_wtest_tab_labels, 3,
                       wtest_tab_change, NULL);
    g_wtest_tabs.base.bounds = gfx_rect_make(8, 4, 120, 18);
    gfx_window_controls_init(&g_wtest_controls, 60, 0,
                             wtest_control_action, NULL);
    g_wtest_controls.base.bounds = gfx_rect_make(40, 0, 80, 24);

    if (gfx_widget_add_child(&g_wtest_root.base, &g_wtest_btn_a.base) != 0 ||
        gfx_widget_add_child(&g_wtest_root.base, &g_wtest_btn_b.base) != 0 ||
        gfx_widget_add_child(&g_wtest_root.base, &g_wtest_btn_d.base) != 0 ||
        gfx_widget_add_child(&g_wtest_root.base, &g_wtest_label.base) != 0 ||
        gfx_widget_add_child(&g_wtest_root.base, &g_wtest_list.base) != 0 ||
        gfx_widget_add_child(&g_wtest_root.base, &g_wtest_scroll.base) != 0) {
        return wtest_fail("add-child");
    }
    /* Extra standalone widgets are tested directly, not in root tree.
     * Keep the root panel inset from the surface edge so a full-tree draw
     * exercises real partial damage instead of collapsing to full bounds. */
    gfx_widget_tree_init(&tree, &g_wtest_root.base, &surface);
    gfx_widget_tree_relayout(&tree,
                             gfx_rect_make(0, 0, WTEST_W - 16, WTEST_H - 8),
                             theme, &layout);

    gfx_damage_clear(&dmg);
    gfx_widget_tree_draw(&tree, &surface, theme, &layout);
    if (gfx_damage_empty(&dmg) || dmg.full) {
        return wtest_fail("damage-draw");
    }
    gfx_color_t surface_bg = theme->colors.surface;
    if (surface.pixels[36 * surface.stride + 90] != surface_bg ||
        surface.pixels[47 * surface.stride + 90] != surface_bg) {
        return wtest_fail("text-clip");
    }
    int lit = 0;
    for (uint32 y = 36; y < 48; y++) {
        for (uint32 x = 8; x < 88; x++) {
            if (surface.pixels[y * surface.stride + x] != surface_bg) {
                lit++;
            }
        }
    }
    if (lit == 0) {
        return wtest_fail("text-draw");
    }

    if (gfx_widget_find_at(&g_wtest_root.base, 15, 15) !=
        &g_wtest_btn_a.base) {
        return wtest_fail("hit-button");
    }
    if (gfx_widget_find_at(&g_wtest_root.base, 140, 10) ==
        &g_wtest_btn_d.base) {
        return wtest_fail("hit-disabled");
    }
    if (gfx_widget_find_by_id(&g_wtest_root.base, 30) !=
        &g_wtest_list.base) {
        return wtest_fail("find-id");
    }

    gfx_widget_t* f = gfx_widget_tree_focus_next(&tree);
    if (f != &g_wtest_btn_a.base ||
        !gfx_widget_has_state(f, GFX_WIDGET_STATE_FOCUSED)) {
        return wtest_fail("focus-first");
    }
    f = gfx_widget_tree_focus_next(&tree);
    if (f != &g_wtest_btn_b.base ||
        gfx_widget_has_state(&g_wtest_btn_a.base,
                             GFX_WIDGET_STATE_FOCUSED)) {
        return wtest_fail("focus-next");
    }
    gfx_widget_tree_focus(&tree, &g_wtest_btn_a.base);
    wtest_dispatch_key(&tree, GFX_KEY_TAB, 0);
    if (gfx_widget_tree_get_focused(&tree) != &g_wtest_btn_b.base) {
        return wtest_fail("tab-next");
    }
    wtest_dispatch_key(&tree, GFX_KEY_TAB, GFX_MOD_SHIFT);
    if (gfx_widget_tree_get_focused(&tree) != &g_wtest_btn_a.base) {
        return wtest_fail("tab-prev");
    }

    gfx_damage_clear(&dmg);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_MOVE, 20, 15, 0, 0);
    if (!gfx_widget_has_state(&g_wtest_btn_a.base,
                              GFX_WIDGET_STATE_HOVERED) ||
        gfx_damage_empty(&dmg)) {
        return wtest_fail("hover");
    }
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 20, 15,
                           GFX_POINTER_BUTTON_LEFT, 0);
    if (g_wtest_count_a != 0 ||
        !gfx_widget_has_state(&g_wtest_btn_a.base,
                              GFX_WIDGET_STATE_PRESSED)) {
        return wtest_fail("press");
    }
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 20, 15, 0, 0);
    if (g_wtest_count_a != 1) {
        return wtest_fail("activate");
    }
    if (gfx_widget_tree_get_focused(&tree) != &g_wtest_btn_a.base) {
        return wtest_fail("focus-press");
    }

    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 20, 15,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_MOVE, 90, 15,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 90, 15, 0, 0);
    if (g_wtest_count_a != 1) {
        return wtest_fail("release-outside");
    }
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 145, 15,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 145, 15, 0, 0);
    if (g_wtest_count_d != 0 ||
        gfx_widget_has_state(&g_wtest_btn_d.base, GFX_WIDGET_STATE_PRESSED)) {
        return wtest_fail("disabled-press");
    }
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_MOVE, 90, 15, 0, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 90, 15,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 90, 15, 0, 0);
    if (g_wtest_count_b != 1) {
        return wtest_fail("activate-b");
    }

    /* Wheel scrolling clamps at both ends and keys move selection. */
    for (uint32 i = 0; i < 40; i++) {
        wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_WHEEL, 20, 70, 0,
                               -120);
    }
    if (gfx_list_view_first_row(&g_wtest_list) != 8u) {
        return wtest_fail("wheel-clamp-end");
    }
    for (uint32 i = 0; i < 40; i++) {
        wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_WHEEL, 20, 70, 0, 120);
    }
    if (gfx_list_view_first_row(&g_wtest_list) != 0u) {
        return wtest_fail("wheel-clamp-start");
    }
    gfx_widget_tree_focus(&tree, &g_wtest_list.base);
    uint32 sel_before = gfx_list_view_selected(&g_wtest_list);
    wtest_dispatch_key(&tree, GFX_KEY_DOWN, 0);
    if (gfx_list_view_selected(&g_wtest_list) != sel_before + 1u ||
        g_wtest_list_selected != sel_before + 1u) {
        return wtest_fail("list-key");
    }
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 30, 80,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 30, 80, 0, 0);
    if (g_wtest_list_selected != gfx_list_view_selected(&g_wtest_list)) {
        return wtest_fail("list-click");
    }

    /* Scrollbar drag and wheel updates clamped value. */
    gfx_widget_tree_focus(&tree, &g_wtest_scroll.base);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 166, 20,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_MOVE, 166, 90,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 166, 90, 0, 0);
    if (gfx_scrollbar_value(&g_wtest_scroll) == 0 ||
        g_wtest_scroll_changes == 0) {
        return wtest_fail("scrollbar-drag");
    }
    gfx_scrollbar_set_range(&g_wtest_scroll, 90, 10, 100);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_WHEEL, 166, 50, 0, -120);
    if (gfx_scrollbar_value(&g_wtest_scroll) != 90) {
        return wtest_fail("scrollbar-clamp");
    }

    /* Resize relayout updates abs origin and virtualized visible rows. */
    gfx_widget_set_bounds(&g_wtest_list.base,
                          gfx_rect_make(8, 54, 120, 90));
    gfx_widget_tree_relayout(&tree, gfx_rect_make(4, 4, 160, 120),
                             theme, &layout);
    if (gfx_widget_abs_bounds(&g_wtest_btn_a.base).x != 12 ||
        gfx_widget_abs_bounds(&g_wtest_root.base).w != 160 ||
        gfx_list_view_visible_rows(&g_wtest_list) !=
            (90u / (layout.list_row_height ? layout.list_row_height : 16u))) {
        return wtest_fail("relayout");
    }
    gfx_widget_set_bounds(&g_wtest_root.base,
                          gfx_rect_make(0, 0, WTEST_W, WTEST_H));
    gfx_widget_set_bounds(&g_wtest_btn_a.base,
                          gfx_rect_make(8, 8, 60, 22));
    gfx_widget_tree_relayout(&tree, gfx_rect_make(0, 0, WTEST_W, WTEST_H),
                             theme, &layout);

    gfx_damage_clear(&dmg);
    gfx_widget_invalidate(&g_wtest_btn_a.base, &surface);
    if (gfx_damage_empty(&dmg)) {
        return wtest_fail("invalidate");
    }
    gfx_damage_clear(&dmg);
    gfx_widget_tree_draw(&tree, &surface, theme, &layout);
    if (gfx_damage_empty(&dmg)) {
        return wtest_fail("redraw-damage");
    }

    /* Tab strip activation and window controls action semantics. */
    gfx_widget_tree_init(&tree, &g_wtest_tabs.base, &surface);
    gfx_widget_relayout(&g_wtest_tabs.base,
                        gfx_rect_make(0, 0, 120, 18), theme, &layout);
    gfx_widget_tree_draw(&tree, &surface, theme, &layout);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN, 70, 8,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP, 70, 8, 0, 0);
    if (gfx_tab_strip_active(&g_wtest_tabs) != 1 ||
        g_wtest_tab_changes != 1) {
        return wtest_fail("tabs");
    }
    gfx_widget_tree_init(&tree, &g_wtest_controls.base, &surface);
    gfx_widget_relayout(&g_wtest_controls.base,
                        gfx_rect_make(0, 0, 80, 24), theme, &layout);
    gfx_widget_tree_draw(&tree, &surface, theme, &layout);
    gfx_rect_t close = g_wtest_controls.close_rect;
    if (gfx_rect_empty(close)) {
        return wtest_fail("controls-layout");
    }
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_DOWN,
                           close.x + (sint32)close.w / 2,
                           close.y + (sint32)close.h / 2,
                           GFX_POINTER_BUTTON_LEFT, 0);
    wtest_dispatch_pointer(&tree, GFX_EVENT_POINTER_UP,
                           close.x + (sint32)close.w / 2,
                           close.y + (sint32)close.h / 2, 0, 0);
    if (g_wtest_control_actions != 1 ||
        g_wtest_control_last != GFX_WINDOW_CONTROL_CLOSE) {
        return wtest_fail("controls-action");
    }
    gfx_window_controls_set_maximized(&g_wtest_controls, 1);
    gfx_widget_tree_draw(&tree, &surface, theme, &layout);

    debug_print("GUI: widget selftest PASS\n");
    return 0;
}
