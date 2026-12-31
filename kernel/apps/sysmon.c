#include "sysmon.h"
#include "gfx_stats.h"
#include "gfx_theme.h"
#include "gfx_widget.h"
#include "gfx_display.h"
#include "desktop.h"
#include "video.h"
#include "string.h"

/*
 * System/Debug Viewer app.
 *
 * Static storage only; no heap allocation per refresh.  The window renders a
 * tab strip, one visible section panel at a time, Refresh and Cycle Theme
 * buttons, and a status line.  Each section has a fixed grid of label lines
 * backed by bounded strings.  Timer refreshes compare formatted lines against
 * the stored text and invalidate only the bounds of changed labels.
 */

#define SM_WINDOW_X 700u
#define SM_WINDOW_Y 120u
#define SM_WINDOW_W 500u
#define SM_WINDOW_H 480u

#define SM_LINE_MAX 96u
#define SM_MAX_LINES 18u
#define SM_REFRESH_TICKS 250u
#define SM_STATUS_MAX 96u

#define SM_SECTION_DISPLAY 0u
#define SM_SECTION_FRAME   1u
#define SM_SECTION_MEMORY  2u
#define SM_SECTION_INPUT   3u
#define SM_SECTION_WINDOWS 4u
#define SM_SECTION_VFS     5u
#define SM_SECTION_COUNT   6u

#define SM_ID_ROOT        400u
#define SM_ID_TABS        401u
#define SM_ID_REFRESH     402u
#define SM_ID_THEME       403u
#define SM_ID_STATUS      404u
#define SM_ID_PANEL_BASE  410u
#define SM_ID_LABEL_BASE  500u

#define SM_DIRTY_NONE 0u
#define SM_DIRTY_RECT 1u
#define SM_DIRTY_FULL 2u

typedef struct sm_buf {
    char* dst;
    uint32 cap;
    uint32 pos;
} sm_buf_t;

typedef struct sm_writer {
    char (*lines)[SM_LINE_MAX];
    uint32 cap;
    uint32 count;
    sm_buf_t buf;
} sm_writer_t;

typedef struct sysmon_state {
    uint8 active;
    uint32 window_id;
    uint32 width;
    uint32 height;
    uint32 active_tab;
    uint32 last_refresh_tick;

    char lines[SM_SECTION_COUNT][SM_MAX_LINES][SM_LINE_MAX];
    uint32 line_count[SM_SECTION_COUNT];
    char status[SM_STATUS_MAX];

    gfx_rect_t tabs_rect;
    gfx_rect_t content_rect;
    gfx_rect_t refresh_rect;
    gfx_rect_t theme_rect;
    gfx_rect_t status_rect;
    gfx_layout_t layout;

    gfx_panel_t root_panel;
    gfx_tab_strip_t tabs;
    gfx_panel_t section_panels[SM_SECTION_COUNT];
    gfx_label_t section_labels[SM_SECTION_COUNT][SM_MAX_LINES];
    gfx_button_t refresh_button;
    gfx_button_t theme_button;
    gfx_label_t status_label;
    gfx_widget_tree_t tree;
} sysmon_state_t;

static sysmon_state_t g_sysmon;
static char g_sm_scratch[SM_MAX_LINES][SM_LINE_MAX];

static void sm_tab_change(gfx_widget_t* tabs, uint32 index, void* user_data);
static void sm_refresh_activate(gfx_widget_t* widget, void* user_data);
static void sm_theme_activate(gfx_widget_t* widget, void* user_data);

static const char* const g_sm_tab_labels[SM_SECTION_COUNT] = {
    "Display", "Frame", "Memory", "Input", "Windows", "VFS"
};

extern volatile uint64 g_timer_ticks;

/* ------------------------------------------------------------------ */
/* Bounded formatter and log helpers                                  */
/* ------------------------------------------------------------------ */

static void sm_copy_str(char* dst, uint32 cap, const char* src) {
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

static void sm_buf_init(sm_buf_t* b, char* dst, uint32 cap) {
    if (!b) {
        return;
    }
    b->dst = dst;
    b->cap = cap;
    b->pos = 0;
    if (dst && cap > 0) {
        dst[0] = '\0';
    }
}

static void sm_buf_char(sm_buf_t* b, char c) {
    if (!b || !b->dst || b->cap == 0) {
        return;
    }
    if (b->pos + 1u < b->cap) {
        b->dst[b->pos++] = c;
        b->dst[b->pos] = '\0';
    }
}

static void sm_buf_str(sm_buf_t* b, const char* s) {
    if (!b || !s) {
        return;
    }
    while (*s) {
        sm_buf_char(b, *s++);
    }
}

static void sm_buf_u64(sm_buf_t* b, uint64 value) {
    char rev[24];
    uint32 n = 0;
    if (value == 0) {
        sm_buf_char(b, '0');
        return;
    }
    while (value != 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (uint32)(value % 10u));
        value /= 10u;
    }
    while (n > 0) {
        sm_buf_char(b, rev[--n]);
    }
}

static void sm_buf_s32(sm_buf_t* b, sint32 value) {
    if (value < 0) {
        sm_buf_char(b, '-');
        sm_buf_u64(b, (uint64)(-(sint64)value));
    } else {
        sm_buf_u64(b, (uint64)value);
    }
}

static void sm_buf_hex64(sm_buf_t* b, uint64 value) {
    sm_buf_str(b, "0x");
    for (sint32 shift = 60; shift >= 0; shift -= 4) {
        uint32 nib = (uint32)((value >> (uint32)shift) & 0xFu);
        char c = (char)(nib < 10u ? ('0' + nib) : ('a' + nib - 10u));
        sm_buf_char(b, c);
    }
}

static uint32 sm_percent(uint64 part, uint64 whole) {
    if (whole == 0) {
        return 0;
    }
    uint64 pct = (part * 100u) / whole;
    if (pct > 100u) {
        pct = 100u;
    }
    return (uint32)pct;
}

static void sm_buf_bar(sm_buf_t* b, uint32 percent, uint32 width) {
    if (percent > 100u) {
        percent = 100u;
    }
    if (width == 0) {
        width = 10u;
    }
    if (width > 16u) {
        width = 16u;
    }
    uint32 filled = (percent * width + 50u) / 100u;
    if (filled > width) {
        filled = width;
    }
    sm_buf_char(b, '[');
    for (uint32 i = 0; i < width; i++) {
        sm_buf_char(b, i < filled ? '#' : '-');
    }
    sm_buf_char(b, ']');
    sm_buf_char(b, ' ');
    sm_buf_u64(b, percent);
    sm_buf_char(b, '%');
}

static sm_buf_t* sm_new_line(sm_writer_t* w) {
    if (!w || w->count >= w->cap) {
        return NULL;
    }
    sm_buf_init(&w->buf, w->lines[w->count], SM_LINE_MAX);
    return &w->buf;
}

static void sm_commit_line(sm_writer_t* w, sm_buf_t* line) {
    if (!w || !line) {
        return;
    }
    if (w->count < w->cap) {
        w->count++;
    }
}

static const char* sm_source_name(uint32 source) {
    switch (source) {
        case 1u: return "ps2";
        case 2u: return "xhci";
        case 3u: return "synthetic";
        default: return "none";
    }
}

static const char* sm_pointer_state_name(uint32 state) {
    switch (state) {
        case 1u: return "hover";
        case 2u: return "pressed";
        case 3u: return "drag";
        default: return "idle";
    }
}

static void sm_log_open(uint32 window_id) {
    char out[64];
    sm_buf_t b;
    sm_buf_init(&b, out, sizeof(out));
    sm_buf_str(&b, "[sysmon] open window=");
    sm_buf_u64(&b, window_id);
    debug_print(out);
    debug_print("\n");
}

static void sm_log_tab(uint32 section) {
    debug_print("[sysmon] tab=");
    debug_print(g_sm_tab_labels[section % SM_SECTION_COUNT]);
    debug_print("\n");
}

static void sm_log_theme(const char* name) {
    debug_print("[sysmon] theme-cycle=");
    debug_print(name ? name : "unknown");
    debug_print("\n");
}

/* ------------------------------------------------------------------ */
/* Section formatting                                                 */
/* ------------------------------------------------------------------ */

static void sm_format_display(const gfx_stats_t* st, sm_writer_t* w) {
    const gfx_display_stats_t* d = &st->display;
    sm_buf_t* l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Display");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Mode: ");
        sm_buf_u64(l, d->width);
        sm_buf_char(l, 'x');
        sm_buf_u64(l, d->height);
        sm_buf_char(l, 'x');
        sm_buf_u64(l, d->bpp);
        sm_buf_str(l, " bpp");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Backbuffer: ");
        sm_buf_u64(l, d->width);
        sm_buf_char(l, 'x');
        sm_buf_u64(l, d->height);
        sm_buf_str(l, "  pitch=");
        sm_buf_u64(l, d->pitch);
        sm_buf_str(l, " B");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Framebuffer: ");
        sm_buf_hex64(l, d->fb_base);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "GUI backend: ");
        sm_buf_str(l, d->gui_enabled ? "enabled" : "disabled");
        sm_commit_line(w, l);
    }
}

static void sm_format_frame(const gfx_stats_t* st, sm_writer_t* w) {
    const gfx_frame_stats_t* f = &st->frame;
    sm_buf_t* l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Frame");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "FPS: ");
        sm_buf_u64(l, f->fps);
        sm_buf_str(l, "  avg=");
        sm_buf_u64(l, f->avg_ms);
        sm_buf_str(l, " ms  max=");
        sm_buf_u64(l, f->max_ms);
        sm_buf_str(l, " ms");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Composite ticks: ");
        sm_buf_u64(l, f->last_composite_ticks);
        sm_buf_str(l, "  present ticks: ");
        sm_buf_u64(l, f->last_present_ticks);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Frames: ");
        sm_buf_u64(l, f->periodic_frames);
        sm_buf_str(l, "  dirty=");
        sm_buf_u64(l, f->dirty_frames);
        sm_buf_str(l, "  full=");
        sm_buf_u64(l, f->full_frames);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Last dirty: ");
        sm_buf_u64(l, f->dirty_rects);
        sm_buf_str(l, " rects, ");
        sm_buf_u64(l, f->dirty_pixels);
        sm_buf_str(l, " px");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Coalesced: ");
        sm_buf_u64(l, f->coalesced);
        sm_buf_str(l, "  full redraws: ");
        sm_buf_u64(l, f->full_redraws);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        uint32 pct = sm_percent((uint64)f->fps, 60u);
        sm_buf_str(l, "FPS:   ");
        sm_buf_bar(l, pct, 10u);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        uint64 full_px = (uint64)st->display.width *
                         (uint64)st->display.height;
        uint32 pct = sm_percent((uint64)f->dirty_pixels, full_px);
        sm_buf_str(l, "Dirty: ");
        sm_buf_bar(l, pct, 10u);
        sm_buf_str(l, " of screen");
        sm_commit_line(w, l);
    }
}

static void sm_format_memory(const gfx_stats_t* st, sm_writer_t* w) {
    const gfx_alloc_stats_t* a = &st->alloc;
    uint64 free_bytes = a->budget > a->current ? a->budget - a->current : 0;
    sm_buf_t* l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Memory");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Budget: ");
        sm_buf_u64(l, a->budget);
        sm_buf_str(l, " B");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Current: ");
        sm_buf_u64(l, a->current);
        sm_buf_str(l, " B");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Peak: ");
        sm_buf_u64(l, a->peak);
        sm_buf_str(l, " B");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Pages: ");
        sm_buf_u64(l, a->page_count);
        sm_buf_str(l, "  allocs: ");
        sm_buf_u64(l, a->alloc_count);
        sm_buf_str(l, "  fails: ");
        sm_buf_u64(l, a->fail_count);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Free: ");
        sm_buf_u64(l, free_bytes);
        sm_buf_str(l, " B");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Usage: ");
        sm_buf_bar(l, sm_percent(a->current, a->budget), 12u);
        sm_commit_line(w, l);
    }
}

static void sm_format_input(const gfx_stats_t* st, sm_writer_t* w) {
    const gfx_input_stats_t* in = &st->input;
    sm_buf_t* l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Input");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Queue: ");
        sm_buf_u64(l, in->queue_depth);
        sm_buf_char(l, '/');
        sm_buf_u64(l, in->queue_capacity);
        sm_buf_str(l, "  high=");
        sm_buf_u64(l, in->queue_high_water);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Pushed: ");
        sm_buf_u64(l, in->queue_pushed);
        sm_buf_str(l, "  popped: ");
        sm_buf_u64(l, in->queue_popped);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Dropped: ");
        sm_buf_u64(l, in->queue_dropped);
        sm_buf_str(l, "  overflow: ");
        sm_buf_u64(l, in->queue_overflow);
        sm_buf_str(l, "  coalesced: ");
        sm_buf_u64(l, in->queue_coalesced);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Source: ");
        sm_buf_str(l, sm_source_name((uint32)in->active_source));
        sm_buf_str(l, "  last key: ");
        sm_buf_u64(l, in->last_key_code);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Pointer: ");
        sm_buf_s32(l, in->pointer_x);
        sm_buf_char(l, ',');
        sm_buf_s32(l, in->pointer_y);
        sm_buf_str(l, "  buttons=");
        sm_buf_u64(l, in->pointer_buttons);
        sm_buf_str(l, "  visible=");
        sm_buf_str(l, in->pointer_visible ? "yes" : "no");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Pointer state: ");
        sm_buf_str(l, sm_pointer_state_name((uint32)in->pointer_state));
        sm_buf_str(l, "  hover=");
        sm_buf_u64(l, in->pointer_hover_target);
        sm_buf_str(l, "  capture=");
        sm_buf_u64(l, in->pointer_capture_target);
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Moves: ");
        sm_buf_u64(l, in->pointer_moves);
        sm_buf_str(l, "  presses: ");
        sm_buf_u64(l, in->pointer_presses);
        sm_buf_str(l, "  drags: ");
        sm_buf_u64(l, in->pointer_drags);
        sm_buf_str(l, "  clicks: ");
        sm_buf_u64(l, in->pointer_clicks);
        sm_commit_line(w, l);
    }
}

static void sm_format_windows(const gfx_stats_t* st, sm_writer_t* w) {
    const wm_stats_t* ws = &st->wm;
    sm_buf_t* l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Windows");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "count=");
        sm_buf_u64(l, ws->window_count);
        sm_buf_str(l, "  focused=");
        sm_buf_u64(l, ws->focused_id);
        sm_buf_str(l, "  order=");
        sm_buf_u64(l, ws->order_count);
        sm_buf_str(l, " (back->front)");
        sm_commit_line(w, l);
    }
    uint32 n = ws->order_count;
    if (n > WM_MAX_WINDOWS) {
        n = WM_MAX_WINDOWS;
    }
    for (uint32 i = 0; i < n; i++) {
        l = sm_new_line(w);
        if (!l) {
            break;
        }
        sm_buf_str(l, "  z");
        sm_buf_u64(l, i);
        sm_buf_str(l, ": id=");
        sm_buf_u64(l, ws->order_ids[i]);
        if (ws->order_ids[i] != 0 && ws->order_ids[i] == ws->focused_id) {
            sm_buf_str(l, " *focused");
        }
        sm_commit_line(w, l);
    }
}

static void sm_format_vfs(const gfx_stats_t* st, sm_writer_t* w) {
    sm_buf_t* l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "VFS");
        sm_commit_line(w, l);
    }
    l = sm_new_line(w);
    if (l) {
        sm_buf_str(l, "Mounts: ");
        sm_buf_u64(l, st->mount_count);
        sm_commit_line(w, l);
    }
    uint32 n = st->mount_count;
    if (n > VFS_MAX_MOUNTS) {
        n = VFS_MAX_MOUNTS;
    }
    for (uint32 i = 0; i < n; i++) {
        l = sm_new_line(w);
        if (!l) {
            break;
        }
        sm_buf_char(l, '[');
        sm_buf_u64(l, i);
        sm_buf_str(l, "] ");
        sm_buf_str(l, st->mounts[i].mountpoint);
        sm_buf_str(l, (st->mounts[i].flags & VFS_MOUNT_READONLY) ?
                   " ro" : " rw");
        sm_commit_line(w, l);
    }
}

static void sm_format_section(const gfx_stats_t* st, uint32 section,
                              sm_writer_t* w) {
    switch (section) {
        case SM_SECTION_DISPLAY: sm_format_display(st, w); break;
        case SM_SECTION_FRAME:   sm_format_frame(st, w); break;
        case SM_SECTION_MEMORY:  sm_format_memory(st, w); break;
        case SM_SECTION_INPUT:   sm_format_input(st, w); break;
        case SM_SECTION_WINDOWS: sm_format_windows(st, w); break;
        case SM_SECTION_VFS:     sm_format_vfs(st, w); break;
        default: break;
    }
}

/* ------------------------------------------------------------------ */
/* State updates and invalidation                                     */
/* ------------------------------------------------------------------ */

static void sm_update_status(sysmon_state_t* sm, int mark_dirty) {
    if (!sm) {
        return;
    }
    const gfx_theme_t* theme = gfx_theme_get();
    sm_buf_t b;
    sm_buf_init(&b, sm->status, sizeof(sm->status));
    sm_buf_str(&b, "4 Hz live | tab=");
    sm_buf_str(&b, g_sm_tab_labels[sm->active_tab % SM_SECTION_COUNT]);
    sm_buf_str(&b, " | theme=");
    sm_buf_str(&b, theme ? theme->name : "unknown");
    gfx_label_set_text(&sm->status_label, sm->status);
    if (mark_dirty && sm->active && sm->window_id) {
        wm_window_t* win = wm_window_by_id(sm->window_id);
        if (win) {
            wm_invalidate_client_rect(win, sm->status_rect);
        }
    }
}

static int sm_update_section(sysmon_state_t* sm, const gfx_stats_t* st,
                             uint32 section, int force, uint32 dirty_mode) {
    if (!sm || !st || section >= SM_SECTION_COUNT) {
        return 0;
    }
    sm_writer_t w;
    w.lines = g_sm_scratch;
    w.cap = SM_MAX_LINES;
    w.count = 0;
    sm_format_section(st, section, &w);
    uint32 new_count = w.count;
    if (new_count > SM_MAX_LINES) {
        new_count = SM_MAX_LINES;
    }

    wm_window_t* win = NULL;
    if (dirty_mode == SM_DIRTY_RECT && sm->active && sm->window_id) {
        win = wm_window_by_id(sm->window_id);
    }

    int changed = 0;
    for (uint32 i = 0; i < SM_MAX_LINES; i++) {
        const char* src = (i < new_count) ? g_sm_scratch[i] : "";
        int line_dirty = 0;
        if (force || strcmp(sm->lines[section][i], src) != 0) {
            sm_copy_str(sm->lines[section][i], SM_LINE_MAX, src);
            gfx_label_set_text(&sm->section_labels[section][i],
                               sm->lines[section][i]);
            changed = 1;
            line_dirty = 1;
        }
        uint8 want_visible = (i < new_count) ? 1u : 0u;
        if (sm->section_labels[section][i].base.visible != want_visible) {
            gfx_widget_set_visible(&sm->section_labels[section][i].base,
                                   want_visible);
            changed = 1;
            line_dirty = 1;
        }
        if (line_dirty && win) {
            gfx_rect_t r = gfx_widget_abs_bounds(
                &sm->section_labels[section][i].base);
            wm_invalidate_client_rect(win, r);
        }
    }
    sm->line_count[section] = new_count;

    if (dirty_mode == SM_DIRTY_FULL && sm->active && sm->window_id) {
        wm_window_t* fw = wm_window_by_id(sm->window_id);
        if (fw) {
            wm_invalidate_client_rect(fw, sm->content_rect);
        }
    }
    return changed;
}

/* ------------------------------------------------------------------ */
/* Layout and widget lifecycle                                        */
/* ------------------------------------------------------------------ */

static void sm_layout(sysmon_state_t* sm, uint32 w, uint32 h) {
    const gfx_theme_t* theme = gfx_theme_get();
    if (!sm || !theme) {
        return;
    }
    uint32 dw = gfx_display_available() ? gfx_display_width() : w;
    uint32 dh = gfx_display_available() ? gfx_display_height() : h;
    if (dw == 0) dw = w;
    if (dh == 0) dh = h;
    gfx_theme_layout(dw, dh, &sm->layout);
    gfx_layout_t* L = &sm->layout;
    if (L->padding == 0) L->padding = 8u;
    if (L->padding_small == 0) L->padding_small = 4u;
    if (L->padding_large == 0) L->padding_large = 12u;
    if (L->button_height == 0) L->button_height = 22u;
    if (L->line_height == 0) L->line_height = 12u;
    if (L->tab_height == 0) L->tab_height = 22u;
    if (L->border == 0) L->border = 1u;

    uint32 pad = L->padding;
    if (pad < 4u) pad = 4u;
    uint32 gap = L->padding_small;
    if (gap < 2u) gap = 2u;
    uint32 tab_h = L->tab_height;
    if (tab_h < 16u) tab_h = 16u;
    uint32 btn_h = L->button_height;
    if (btn_h < 16u) btn_h = 16u;
    uint32 lh = L->line_height;
    if (lh < 10u) lh = 10u;

    uint32 inner_w = w > 2u * pad ? w - 2u * pad : 0;
    uint32 tabs_y = pad;
    uint32 content_y = tabs_y + tab_h + gap;
    uint32 status_h = lh;
    uint32 status_y = h > pad + status_h ? h - pad - status_h : 0;
    uint32 btn_y = status_y > gap + btn_h ? status_y - gap - btn_h :
                   content_y;
    uint32 content_h = btn_y > gap + content_y ?
                       btn_y - gap - content_y : 0;

    sm->tabs_rect = gfx_rect_make((sint32)pad, (sint32)tabs_y, inner_w,
                                  tab_h);
    sm->content_rect = gfx_rect_make((sint32)pad, (sint32)content_y,
                                     inner_w, content_h);
    sm->status_rect = gfx_rect_make((sint32)pad, (sint32)status_y,
                                    inner_w, status_h);
    gfx_widget_set_bounds(&sm->tabs.base, sm->tabs_rect);
    gfx_widget_set_bounds(&sm->status_label.base, sm->status_rect);

    uint32 refresh_w = 92u;
    if (refresh_w > inner_w) refresh_w = inner_w;
    uint32 theme_w = 124u;
    uint32 max_theme = inner_w > refresh_w + gap ?
                       inner_w - refresh_w - gap : 0;
    if (theme_w > max_theme) theme_w = max_theme;
    sm->refresh_rect = gfx_rect_make((sint32)pad, (sint32)btn_y,
                                     refresh_w, btn_h);
    sm->theme_rect = gfx_rect_make((sint32)(pad + refresh_w + gap),
                                   (sint32)btn_y, theme_w, btn_h);
    gfx_widget_set_bounds(&sm->refresh_button.base, sm->refresh_rect);
    gfx_widget_set_bounds(&sm->theme_button.base, sm->theme_rect);

    uint32 p_pad = 6u;
    uint32 avail_w = content_h > 0 && inner_w > 2u * p_pad ?
                     inner_w - 2u * p_pad : 0;
    uint32 avail_h = content_h > 2u * p_pad ? content_h - 2u * p_pad : 0;
    uint32 pitch = lh + 2u;
    uint32 max_rows = pitch ? avail_h / pitch : 0;

    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        gfx_panel_t* panel = &sm->section_panels[s];
        gfx_widget_set_bounds(&panel->base, sm->content_rect);
        gfx_widget_set_visible(&panel->base, s == sm->active_tab ? 1u : 0u);
        for (uint32 i = 0; i < SM_MAX_LINES; i++) {
            gfx_label_t* label = &sm->section_labels[s][i];
            gfx_rect_t lb = gfx_rect_make(
                (sint32)p_pad,
                (sint32)(p_pad + i * pitch),
                avail_w, lh);
            gfx_widget_set_bounds(&label->base, lb);
            uint8 vis = (i < sm->line_count[s] && i < max_rows) ? 1u : 0u;
            gfx_widget_set_visible(&label->base, vis);
        }
    }

    gfx_widget_tree_relayout(&sm->tree, gfx_rect_make(0, 0, w, h),
                             theme, L);
}

static void sm_init_widgets(sysmon_state_t* sm) {
    gfx_panel_init(&sm->root_panel, SM_ID_ROOT, NULL);
    sm->root_panel.fill = 1;
    sm->root_panel.border = 0;
    sm->root_panel.titlebar = 0;

    gfx_tab_strip_init(&sm->tabs, SM_ID_TABS, g_sm_tab_labels,
                       SM_SECTION_COUNT, sm_tab_change, sm);

    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        gfx_panel_init(&sm->section_panels[s], SM_ID_PANEL_BASE + s, NULL);
        sm->section_panels[s].fill = 1;
        sm->section_panels[s].border = 1;
        sm->section_panels[s].titlebar = 0;
        gfx_widget_set_visible(&sm->section_panels[s].base,
                               s == sm->active_tab ? 1u : 0u);
        for (uint32 i = 0; i < SM_MAX_LINES; i++) {
            gfx_label_t* label = &sm->section_labels[s][i];
            gfx_label_init(label,
                           SM_ID_LABEL_BASE + s * SM_MAX_LINES + i,
                           "", GFX_TEXT_ROLE_TEXT);
            gfx_label_set_align(label, GFX_ALIGN_LEFT, GFX_VALIGN_MIDDLE);
            gfx_widget_set_visible(&label->base, 0u);
            (void)gfx_widget_add_child(&sm->section_panels[s].base,
                                       &label->base);
        }
    }

    gfx_button_init(&sm->refresh_button, SM_ID_REFRESH, "Refresh",
                    sm_refresh_activate, sm);
    gfx_button_init(&sm->theme_button, SM_ID_THEME, "Cycle Theme",
                    sm_theme_activate, sm);
    gfx_label_init(&sm->status_label, SM_ID_STATUS, "",
                   GFX_TEXT_ROLE_MUTED);

    (void)gfx_widget_add_child(&sm->root_panel.base, &sm->tabs.base);
    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        (void)gfx_widget_add_child(&sm->root_panel.base,
                                   &sm->section_panels[s].base);
    }
    (void)gfx_widget_add_child(&sm->root_panel.base,
                               &sm->refresh_button.base);
    (void)gfx_widget_add_child(&sm->root_panel.base,
                               &sm->theme_button.base);
    (void)gfx_widget_add_child(&sm->root_panel.base,
                               &sm->status_label.base);

    gfx_widget_tree_init(&sm->tree, &sm->root_panel.base, NULL);
}

/* ------------------------------------------------------------------ */
/* Widget callbacks                                                   */
/* ------------------------------------------------------------------ */

static void sm_tab_change(gfx_widget_t* tabs, uint32 index, void* user_data) {
    (void)tabs;
    sysmon_state_t* sm = (sysmon_state_t*)user_data;
    if (!sm || index >= SM_SECTION_COUNT) {
        return;
    }
    sm->active_tab = index;
    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        gfx_widget_set_visible(&sm->section_panels[s].base,
                               s == index ? 1u : 0u);
    }
    sm_update_status(sm, 1);
    sm_log_tab(index);
    if (sm->active) {
        gfx_stats_t st;
        gfx_stats_snapshot(&st);
        (void)sm_update_section(sm, &st, index, 1, SM_DIRTY_FULL);
    }
}

static void sm_refresh_activate(gfx_widget_t* widget, void* user_data) {
    (void)widget;
    sysmon_state_t* sm = (sysmon_state_t*)user_data;
    if (!sm || !sm->active) {
        return;
    }
    gfx_stats_t st;
    gfx_stats_snapshot(&st);
    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        uint32 mode = (s == sm->active_tab) ? SM_DIRTY_FULL : SM_DIRTY_NONE;
        (void)sm_update_section(sm, &st, s, 1, mode);
    }
    sm_update_status(sm, 0);
    debug_print("[sysmon] refresh\n");
}

static void sm_theme_activate(gfx_widget_t* widget, void* user_data) {
    (void)widget;
    sysmon_state_t* sm = (sysmon_state_t*)user_data;
    if (!sm) {
        return;
    }
    uint32 count = gfx_theme_count();
    if (count == 0) {
        return;
    }
    uint32 next = (gfx_theme_index() + 1u) % count;
    if (gfx_theme_set(next) != 0) {
        return;
    }
    const gfx_theme_t* theme = gfx_theme_get();
    sm_log_theme(theme ? theme->name : "unknown");
    sm_update_status(sm, 0);
    desktop_request_theme_apply();
}

static void sm_on_draw(wm_window_t* w, gfx_surface_t* client) {
    if (!w || !client) {
        return;
    }
    sysmon_state_t* sm = (sysmon_state_t*)w->user_data;
    if (!sm) {
        return;
    }
    sm->width = client->width;
    sm->height = client->height;
    sm_layout(sm, client->width, client->height);
    if (sm->tree.surface != client) {
        gfx_widget_tree_set_surface(&sm->tree, client);
    }
    /* Keep the surface clip set by the WM so partial redraws stay clipped. */
    gfx_widget_tree_draw(&sm->tree, client, gfx_theme_get(), &sm->layout);
}

static int sm_on_event(wm_window_t* w, const gfx_event_t* event) {
    if (!w || !event) {
        return 0;
    }
    sysmon_state_t* sm = (sysmon_state_t*)w->user_data;
    if (!sm || !sm->active || w->id != sm->window_id) {
        return 0;
    }
    if (event->type != GFX_EVENT_TIMER) {
        return 0;
    }
    if (!w->visible || w->minimized || w->close_requested) {
        return 0;
    }
    uint32 now = event->timestamp;
    if ((uint32)(now - sm->last_refresh_tick) < SM_REFRESH_TICKS) {
        return 0;
    }
    sm->last_refresh_tick = now;
    gfx_stats_t st;
    gfx_stats_snapshot(&st);
    (void)sm_update_section(sm, &st, sm->active_tab, 0, SM_DIRTY_RECT);
    return 0;
}

static void sm_on_resize(wm_window_t* w, uint32 client_w, uint32 client_h) {
    if (!w) {
        return;
    }
    sysmon_state_t* sm = (sysmon_state_t*)w->user_data;
    if (!sm || !sm->active) {
        return;
    }
    sm->width = client_w;
    sm->height = client_h;
    gfx_stats_t st;
    gfx_stats_snapshot(&st);
    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        (void)sm_update_section(sm, &st, s, 1, SM_DIRTY_NONE);
    }
    sm_update_status(sm, 0);
    sm_layout(sm, client_w, client_h);
}

static void sm_on_destroy(wm_window_t* w) {
    sysmon_state_t* sm = w ? (sysmon_state_t*)w->user_data : NULL;
    if (sm) {
        sm->active = 0;
        sm->window_id = 0;
        sm->tree.root = NULL;
        sm->tree.focused = NULL;
        sm->tree.hovered = NULL;
        sm->tree.captured = NULL;
        sm->tree.surface = NULL;
    }
    debug_print("[sysmon] close\n");
}

/* ------------------------------------------------------------------ */
/* App contract and launch                                            */
/* ------------------------------------------------------------------ */

int sysmon_init(void) {
    return 0;
}

wm_window_t* sysmon_launch(void) {
    if (!wm_available()) {
        debug_print("[sysmon] launch failed: wm unavailable\n");
        return NULL;
    }
    if (g_sysmon.window_id != 0) {
        wm_window_t* existing = wm_window_by_id(g_sysmon.window_id);
        if (existing) {
            (void)wm_focus_window(existing->id);
            wm_invalidate_client(existing);
            return existing;
        }
        g_sysmon.window_id = 0;
    }
    memset(&g_sysmon, 0, sizeof(g_sysmon));
    sm_init_widgets(&g_sysmon);

    wm_window_t* w = wm_create_window("System Monitor", SM_WINDOW_X,
                                      SM_WINDOW_Y, SM_WINDOW_W, SM_WINDOW_H);
    if (!w) {
        debug_print("[sysmon] launch failed: create window\n");
        return NULL;
    }
    g_sysmon.window_id = w->id;
    g_sysmon.active = 1;
    g_sysmon.width = w->client_surface.width;
    g_sysmon.height = w->client_surface.height;
    g_sysmon.last_refresh_tick = (uint32)g_timer_ticks;
    g_sysmon.active_tab = 0;
    w->user_data = &g_sysmon;
    w->widget_tree = &g_sysmon.tree;
    gfx_widget_tree_set_surface(&g_sysmon.tree, &w->client_surface);

    gfx_stats_t st;
    gfx_stats_snapshot(&st);
    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        (void)sm_update_section(&g_sysmon, &st, s, 1, SM_DIRTY_NONE);
    }
    sm_update_status(&g_sysmon, 0);
    sm_layout(&g_sysmon, g_sysmon.width, g_sysmon.height);
    gfx_widget_tree_focus(&g_sysmon.tree, &g_sysmon.tabs.base);
    wm_invalidate_client(w);
    sm_log_open(w->id);
    return w;
}

static const app_t g_sysmon_app = {
    "sysmon",
    "System Monitor",
    "activity",
    sysmon_init,
    sysmon_launch,
    sm_on_draw,
    sm_on_event,
    sm_on_resize,
    sm_on_destroy
};

const app_t* sysmon_app(void) {
    return &g_sysmon_app;
}

/* ------------------------------------------------------------------ */
/* Boot-time formatter/refresh sanity check                           */
/* ------------------------------------------------------------------ */

static int sm_selftest_fail(const char* reason) {
    debug_print("SYSMON: selftest FAIL ");
    debug_print(reason ? reason : "unknown");
    debug_print("\n");
    return -1;
}

int sysmon_selftest(void) {
    char small[8];
    sm_buf_t b;
    sm_buf_init(&b, small, sizeof(small));
    sm_buf_str(&b, "abcdefghijk");
    if (strcmp(small, "abcdefg") != 0 || small[7] != '\0') {
        return sm_selftest_fail("truncate");
    }
    sm_buf_init(&b, small, sizeof(small));
    sm_buf_u64(&b, 9876543210ull);
    if (strcmp(small, "9876543") != 0) {
        return sm_selftest_fail("u64");
    }
    sm_buf_init(&b, small, sizeof(small));
    sm_buf_s32(&b, -42);
    if (strcmp(small, "-42") != 0) {
        return sm_selftest_fail("s32");
    }
    char bar[32];
    sm_buf_init(&b, bar, sizeof(bar));
    sm_buf_bar(&b, 50u, 10u);
    if (strcmp(bar, "[#####-----] 50%") != 0) {
        return sm_selftest_fail("bar");
    }

    memset(&g_sysmon, 0, sizeof(g_sysmon));
    sm_init_widgets(&g_sysmon);
    g_sysmon.active_tab = 0;
    g_sysmon.width = SM_WINDOW_W - 2u;
    g_sysmon.height = SM_WINDOW_H - 25u;

    gfx_stats_t st;
    gfx_stats_snapshot(&st);
    for (uint32 s = 0; s < SM_SECTION_COUNT; s++) {
        (void)sm_update_section(&g_sysmon, &st, s, 1, SM_DIRTY_NONE);
        uint32 lines = 0;
        for (uint32 i = 0; i < SM_MAX_LINES; i++) {
            if (!g_sysmon.lines[s][i][0]) {
                break;
            }
            uint32 len = 0;
            while (len < SM_LINE_MAX && g_sysmon.lines[s][i][len]) {
                len++;
            }
            if (len == 0 || len >= SM_LINE_MAX) {
                return sm_selftest_fail("line-bounds");
            }
            lines++;
        }
        if (lines == 0 || lines != g_sysmon.line_count[s]) {
            return sm_selftest_fail("section-empty");
        }
    }
    if (sm_update_section(&g_sysmon, &st, SM_SECTION_DISPLAY, 0,
                          SM_DIRTY_NONE) != 0) {
        return sm_selftest_fail("stable");
    }
    st.display.width += 1u;
    if (sm_update_section(&g_sysmon, &st, SM_SECTION_DISPLAY, 0,
                          SM_DIRTY_NONE) != 1) {
        return sm_selftest_fail("changed");
    }
    memset(&g_sysmon, 0, sizeof(g_sysmon));
    debug_print("SYSMON: selftest PASS\n");
    return 0;
}
