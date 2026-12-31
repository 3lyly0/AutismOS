#include "gfx_compositor.h"
#include "gfx_stats.h"
#include "video.h"
#include "string.h"

extern volatile uint64 g_timer_ticks;

#define FRAME_FPS_WINDOW 128

static struct {
    uint8 active;
    uint64 next_deadline;
    uint32 interval_phase;
    uint64 present_ticks[FRAME_FPS_WINDOW];
    uint32 present_head;
    uint32 present_count;
    uint32 fps;
    uint64 last_present_tick;
    uint8 have_last_present;
    uint32 interval_sum_ms;
    uint32 interval_count;
    uint32 interval_max_ms;
    uint64 last_log_tick;
    uint32 log_count;
    uint32 frames_since_log;
    uint32 coalesced;
} g_frame;

static void frame_print_u32(uint32 v) {
    char rev[10];
    char out[11];
    uint32 n = 0;
    if (v == 0) {
        debug_print("0");
        return;
    }
    while (v > 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (uint32 i = 0; i < n; i++) {
        out[i] = rev[n - 1u - i];
    }
    out[n] = '\0';
    debug_print(out);
}

static uint32 frame_next_interval(void) {
    /* 16 + 17 + 17 = 50 ms per three frames, 60 FPS average. */
    uint32 interval = g_frame.interval_phase == 0 ? 16u : 17u;
    g_frame.interval_phase++;
    if (g_frame.interval_phase >= 3u) {
        g_frame.interval_phase = 0;
    }
    return interval;
}

void gfx_frame_init(void) {
    memset(&g_frame, 0, sizeof(g_frame));
    if (!gfx_compositor_available()) {
        g_frame.active = 0;
        return;
    }
    g_frame.active = 1;
    g_frame.next_deadline = g_timer_ticks + 16u;
}

uint32 gfx_frame_fps(void) {
    return g_frame.fps;
}

uint32 gfx_frame_avg_ms(void) {
    return g_frame.interval_count ? (g_frame.interval_sum_ms /
                                     g_frame.interval_count) : 0;
}

uint32 gfx_frame_max_ms(void) {
    return g_frame.interval_max_ms;
}

uint32 gfx_frame_coalesced(void) {
    return g_frame.coalesced;
}

void gfx_frame_get_stats(gfx_frame_stats_t* out) {
    if (!out) {
        return;
    }
    gfx_compositor_stats_t st;
    gfx_compositor_get_stats(&st);
    memset(out, 0, sizeof(*out));
    out->fps = g_frame.fps;
    out->avg_ms = g_frame.interval_count ?
        (g_frame.interval_sum_ms / g_frame.interval_count) : 0u;
    out->max_ms = g_frame.interval_max_ms;
    out->last_composite_ticks = st.composite_ticks;
    out->last_present_ticks = st.present_ticks;
    out->periodic_frames = st.periodic_frames;
    out->full_frames = st.full_frames;
    out->dirty_frames = st.dirty_frames;
    out->dirty_rects = st.rects;
    out->dirty_pixels = st.presented_pixels;
    out->coalesced = g_frame.coalesced;
    out->full_redraws = st.full_frames;
}

void gfx_stats_snapshot(gfx_stats_t* out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    gfx_display_get_stats(&out->display);
    gfx_frame_get_stats(&out->frame);
    gfx_alloc_get_stats(&out->alloc);
    input_get_stats(&out->input);
    wm_get_stats(&out->wm);
    out->mount_count = vfs_enumerate_mounts(out->mounts, VFS_MAX_MOUNTS);
}

static void frame_log_stats(void) {
    gfx_compositor_stats_t st;
    gfx_compositor_get_stats(&st);
    uint32 avg = g_frame.interval_count ?
        (g_frame.interval_sum_ms / g_frame.interval_count) : 0;
    debug_print("[gui] frame=");
    frame_print_u32(st.frame);
    debug_print(" fps=");
    frame_print_u32(g_frame.fps);
    debug_print(" avg_ms=");
    frame_print_u32(avg);
    debug_print(" max_ms=");
    frame_print_u32(g_frame.interval_max_ms);
    debug_print(" rects=");
    frame_print_u32(st.rects);
    debug_print(" px=");
    frame_print_u32(st.presented_pixels);
    debug_print(" full=");
    frame_print_u32(st.full ? 1u : 0u);
    debug_print("\n");
    g_frame.frames_since_log = 0;
    g_frame.interval_sum_ms = 0;
    g_frame.interval_count = 0;
    g_frame.interval_max_ms = 0;
    g_frame.log_count++;
}

void gfx_frame_flush_stats(void) {
    if (!g_frame.active) {
        return;
    }
    if (g_frame.frames_since_log > 0) {
        frame_log_stats();
        g_frame.last_log_tick = g_timer_ticks;
    }
}

static void frame_record_present(uint64 now) {
    g_frame.present_ticks[g_frame.present_head] = now;
    g_frame.present_head = (g_frame.present_head + 1u) % FRAME_FPS_WINDOW;
    if (g_frame.present_count < FRAME_FPS_WINDOW) {
        g_frame.present_count++;
    }
    uint32 fps = 0;
    for (uint32 i = 0; i < g_frame.present_count; i++) {
        if (now >= g_frame.present_ticks[i] &&
            now - g_frame.present_ticks[i] < 1000u) {
            fps++;
        }
    }
    g_frame.fps = fps;

    if (g_frame.have_last_present) {
        uint64 delta = now - g_frame.last_present_tick;
        /* Ignore idle gaps; only frames during active updates are frame time. */
        if (delta > 0 && delta <= 1000u) {
            uint32 ms = (uint32)delta;
            g_frame.interval_sum_ms += ms;
            g_frame.interval_count++;
            if (ms > g_frame.interval_max_ms) {
                g_frame.interval_max_ms = ms;
            }
        }
    }
    g_frame.last_present_tick = now;
    g_frame.have_last_present = 1;
    g_frame.frames_since_log++;

    if (g_frame.log_count == 0) {
        frame_log_stats();
        g_frame.last_log_tick = now;
    } else if (g_frame.frames_since_log > 0 &&
               now >= g_frame.last_log_tick &&
               now - g_frame.last_log_tick >= 1000u) {
        frame_log_stats();
        g_frame.last_log_tick = now;
    }
}

void gui_pump(void) {
    if (!g_frame.active || !gfx_compositor_available()) {
        return;
    }
    uint64 now = g_timer_ticks;
    if (now < g_frame.next_deadline) {
        return;
    }
    int damage = gfx_compositor_has_damage();
    int presented = 0;
    if (damage) {
        presented = gfx_compositor_render_frame();
    }
    uint64 after = g_timer_ticks;
    if (presented) {
        frame_record_present(after);
    }
    /* Advance past the just-handled deadline, then coalesce any missed ones. */
    g_frame.next_deadline += frame_next_interval();
    while (g_frame.next_deadline <= after) {
        g_frame.next_deadline += frame_next_interval();
        if (presented) {
            g_frame.coalesced++;
        }
    }
}
