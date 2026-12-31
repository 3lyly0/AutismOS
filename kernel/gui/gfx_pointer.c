#include "gfx_pointer.h"
#include "gfx_compositor.h"
#include "video.h"
#include "string.h"

/*
 * Single pointer state machine.
 *
 * All entry points run in main-loop context.  The state machine never draws
 * and never allocates; it resolves semantic targets through the provided
 * hit-test callback and reports transitions through the dispatch callback and
 * concise serial logs (state changes only, never per-motion spam).
 */

static struct gfx_pointer_state {
    uint8 initialized;
    uint8 log_enabled;
    uint8 last_click_valid;
    uint8 reserved[5];

    gfx_pointer_hit_test_fn hit_test;
    gfx_pointer_dispatch_fn dispatch;
    void* user_data;

    uint32 drag_threshold;
    uint32 double_click_ms;
    uint32 double_click_tolerance;

    uint32 capture_target;
    uint32 press_button;
    sint32 press_x;
    sint32 press_y;
    uint32 press_tick;

    gfx_pointer_stats_t stats;

    /* Reject the previous click after a gap longer than the window. */
    uint32 last_click_time;
    uint32 last_click_target;
    uint32 last_click_button;
    sint32 last_click_x;
    sint32 last_click_y;

    /* Current input event metadata used to fill dispatched events. */
    uint32 cur_timestamp;
    input_source_t cur_source;
    sint32 cur_dx;
    sint32 cur_dy;
} g_ptr;

static void pointer_print_u32(uint32 value) {
    char buf[16];
    uint32 pos = 0;
    char tmp[12];
    uint32 n = 0;
    if (value == 0) {
        tmp[n++] = '0';
    } else {
        while (value != 0 && n < 10u) {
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

static void pointer_print_s32(sint32 value) {
    if (value < 0) {
        debug_print("-");
        uint32 mag = (uint32)(-(value + 1)) + 1u;
        pointer_print_u32(mag);
    } else {
        pointer_print_u32((uint32)value);
    }
}

static const char* pointer_state_name(gfx_pointer_state_t state) {
    switch (state) {
        case GFX_POINTER_STATE_HOVER: return "hover";
        case GFX_POINTER_STATE_PRESSED: return "pressed";
        case GFX_POINTER_STATE_DRAG: return "drag";
        case GFX_POINTER_STATE_IDLE:
        default: return "idle";
    }
}

static void pointer_log_state(gfx_pointer_state_t state) {
    if (!g_ptr.log_enabled) {
        return;
    }
    debug_print("[pointer] state=");
    debug_print(pointer_state_name(state));
    debug_print(" x=");
    pointer_print_s32(g_ptr.stats.x);
    debug_print(" y=");
    pointer_print_s32(g_ptr.stats.y);
    debug_print(" hover=");
    pointer_print_u32(g_ptr.stats.hover_target);
    debug_print(" capture=");
    pointer_print_u32(g_ptr.stats.capture_target);
    debug_print(" buttons=");
    pointer_print_u32(g_ptr.stats.buttons);
    debug_print(" clicks=");
    pointer_print_u32(g_ptr.stats.clicks);
    debug_print(" dbl=");
    pointer_print_u32(g_ptr.stats.double_clicks);
    debug_print(" drags=");
    pointer_print_u32(g_ptr.stats.drags);
    debug_print(" wheels=");
    pointer_print_u32(g_ptr.stats.wheels);
    debug_print(" last=");
    pointer_print_u32((uint32)g_ptr.stats.last_event);
    debug_print(" last_target=");
    pointer_print_u32(g_ptr.stats.last_target);
    debug_print("\n");
}

static void pointer_fill_event(gfx_pointer_event_t* ev,
                               gfx_pointer_event_type_t type,
                               uint32 target) {
    memset(ev, 0, sizeof(*ev));
    ev->type = type;
    ev->state = g_ptr.stats.state;
    ev->target = target;
    ev->hover_target = g_ptr.stats.hover_target;
    ev->x = g_ptr.stats.x;
    ev->y = g_ptr.stats.y;
    ev->dx = g_ptr.cur_dx;
    ev->dy = g_ptr.cur_dy;
    ev->press_x = g_ptr.press_x;
    ev->press_y = g_ptr.press_y;
    ev->buttons = g_ptr.stats.buttons;
    ev->timestamp = g_ptr.cur_timestamp;
    ev->source = g_ptr.cur_source;
}

static void pointer_dispatch(gfx_pointer_event_t* ev) {
    g_ptr.stats.last_event = ev->type;
    g_ptr.stats.last_target = ev->target;
    if (g_ptr.dispatch) {
        g_ptr.dispatch(ev, g_ptr.user_data);
    }
}

static uint32 pointer_hit(void) {
    if (!g_ptr.hit_test) {
        return 0;
    }
    return g_ptr.hit_test(g_ptr.stats.x, g_ptr.stats.y, g_ptr.user_data);
}

static void pointer_update_hover(void) {
    uint32 next = pointer_hit();
    if (next == g_ptr.stats.hover_target) {
        return;
    }
    g_ptr.stats.hover_target = next;
    if (g_ptr.stats.state == GFX_POINTER_STATE_IDLE ||
        g_ptr.stats.state == GFX_POINTER_STATE_HOVER) {
        g_ptr.stats.state = next ? GFX_POINTER_STATE_HOVER
                                 : GFX_POINTER_STATE_IDLE;
    }
    g_ptr.stats.hovers++;
    gfx_pointer_event_t ev;
    pointer_fill_event(&ev, GFX_POINTER_EV_HOVER, next);
    ev.hover_target = next;
    if (g_ptr.log_enabled) {
        pointer_log_state(g_ptr.stats.state);
        debug_print("[pointer] hover target=");
        pointer_print_u32(next);
        debug_print(" x=");
        pointer_print_s32(g_ptr.stats.x);
        debug_print(" y=");
        pointer_print_s32(g_ptr.stats.y);
        debug_print("\n");
    }
    pointer_dispatch(&ev);
}

static void pointer_cancel_internal(const char* reason) {
    if (g_ptr.stats.state != GFX_POINTER_STATE_PRESSED &&
        g_ptr.stats.state != GFX_POINTER_STATE_DRAG) {
        return;
    }
    uint32 target = g_ptr.capture_target;
    uint32 button = g_ptr.press_button;
    gfx_pointer_event_t ev;
    pointer_fill_event(&ev, GFX_POINTER_EV_CANCEL, target);
    ev.button = button;
    ev.button_changed = button;
    g_ptr.stats.cancels++;
    if (g_ptr.log_enabled) {
        debug_print("[pointer] cancel reason=");
        debug_print(reason ? reason : "unknown");
        debug_print(" target=");
        pointer_print_u32(target);
        debug_print(" x=");
        pointer_print_s32(g_ptr.stats.x);
        debug_print(" y=");
        pointer_print_s32(g_ptr.stats.y);
        debug_print("\n");
    }
    pointer_dispatch(&ev);

    g_ptr.capture_target = 0;
    g_ptr.press_button = 0;
    g_ptr.last_click_valid = 0;
    g_ptr.stats.capture_target = 0;
    g_ptr.stats.state = GFX_POINTER_STATE_IDLE;
    pointer_update_hover();
    g_ptr.stats.state = g_ptr.stats.hover_target ?
        GFX_POINTER_STATE_HOVER : GFX_POINTER_STATE_IDLE;
    if (g_ptr.log_enabled) {
        pointer_log_state(g_ptr.stats.state);
    }
}

void gfx_pointer_init(gfx_pointer_hit_test_fn hit_test,
                      gfx_pointer_dispatch_fn dispatch,
                      void* user_data) {
    memset(&g_ptr, 0, sizeof(g_ptr));
    g_ptr.initialized = 1;
    g_ptr.log_enabled = 1;
    g_ptr.hit_test = hit_test;
    g_ptr.dispatch = dispatch;
    g_ptr.user_data = user_data;
    g_ptr.drag_threshold = GFX_POINTER_DRAG_THRESHOLD_DEFAULT;
    g_ptr.double_click_ms = GFX_POINTER_DOUBLE_CLICK_MS_DEFAULT;
    g_ptr.double_click_tolerance =
        GFX_POINTER_DOUBLE_CLICK_TOLERANCE_DEFAULT;
}

void gfx_pointer_set_log(uint8 enabled) {
    g_ptr.log_enabled = enabled ? 1u : 0u;
}

void gfx_pointer_cancel(const char* reason) {
    if (!g_ptr.initialized) {
        return;
    }
    pointer_cancel_internal(reason ? reason : "cancel");
    g_ptr.stats.buttons = 0;
}

void gfx_pointer_get_stats(gfx_pointer_stats_t* out) {
    if (out) {
        *out = g_ptr.stats;
    }
}

void gfx_pointer_debug_query(void) {
    if (!g_ptr.log_enabled) {
        return;
    }
    pointer_log_state(g_ptr.stats.state);
}

static void pointer_handle_press(uint32 old_buttons, uint32 new_buttons,
                                 uint32 changed) {
    uint32 bit = changed & (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT |
                            MOUSE_BUTTON_MIDDLE);
    if (bit == 0) {
        bit = new_buttons & ~old_buttons;
    }
    if (bit == 0) {
        return;
    }
    uint32 lead = bit & (uint32)(-bit);
    if (g_ptr.stats.state == GFX_POINTER_STATE_PRESSED ||
        g_ptr.stats.state == GFX_POINTER_STATE_DRAG) {
        /* Additional button while captured: keep the mask consistent only. */
        return;
    }
    uint32 target = pointer_hit();
    g_ptr.stats.hover_target = target;
    g_ptr.capture_target = target;
    g_ptr.press_button = lead;
    g_ptr.press_x = g_ptr.stats.x;
    g_ptr.press_y = g_ptr.stats.y;
    g_ptr.press_tick = g_ptr.cur_timestamp;
    g_ptr.stats.capture_target = target;
    g_ptr.stats.last_press_tick = g_ptr.cur_timestamp;
    g_ptr.stats.state = GFX_POINTER_STATE_PRESSED;
    g_ptr.stats.presses++;

    gfx_pointer_event_t ev;
    pointer_fill_event(&ev, GFX_POINTER_EV_PRESS, target);
    ev.button = lead;
    ev.button_changed = bit;
    if (g_ptr.log_enabled) {
        debug_print("[pointer] press target=");
        pointer_print_u32(target);
        debug_print(" button=");
        pointer_print_u32(lead);
        debug_print(" x=");
        pointer_print_s32(g_ptr.stats.x);
        debug_print(" y=");
        pointer_print_s32(g_ptr.stats.y);
        debug_print(" buttons=");
        pointer_print_u32(new_buttons);
        debug_print("\n");
    }
    pointer_dispatch(&ev);
    if (g_ptr.log_enabled) {
        pointer_log_state(g_ptr.stats.state);
    }
}

static void pointer_handle_release(uint32 old_buttons, uint32 new_buttons,
                                   uint32 changed) {
    uint32 bit = changed & (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT |
                            MOUSE_BUTTON_MIDDLE);
    if (bit == 0) {
        bit = old_buttons & ~new_buttons;
    }
    if (g_ptr.stats.state != GFX_POINTER_STATE_PRESSED &&
        g_ptr.stats.state != GFX_POINTER_STATE_DRAG) {
        return;
    }
    if ((bit & g_ptr.press_button) == 0) {
        return;
    }

    uint32 target = g_ptr.capture_target;
    uint32 button = g_ptr.press_button;
    uint8 dragged = (g_ptr.stats.state == GFX_POINTER_STATE_DRAG) ? 1u : 0u;

    gfx_pointer_event_t ev;
    pointer_fill_event(&ev, GFX_POINTER_EV_RELEASE, target);
    ev.button = button;
    ev.button_changed = button;
    g_ptr.stats.releases++;
    if (g_ptr.log_enabled) {
        debug_print("[pointer] release target=");
        pointer_print_u32(target);
        debug_print(" dragged=");
        pointer_print_u32(dragged);
        debug_print(" x=");
        pointer_print_s32(g_ptr.stats.x);
        debug_print(" y=");
        pointer_print_s32(g_ptr.stats.y);
        debug_print("\n");
    }
    pointer_dispatch(&ev);

    g_ptr.capture_target = 0;
    g_ptr.press_button = 0;
    g_ptr.stats.capture_target = 0;
    g_ptr.stats.state = GFX_POINTER_STATE_IDLE;

    if (!dragged) {
        uint8 is_double = 0;
        uint32 click_count = 1;
        if (g_ptr.last_click_valid &&
            g_ptr.last_click_target == target &&
            g_ptr.last_click_button == button &&
            g_ptr.cur_timestamp >= g_ptr.last_click_time &&
            (g_ptr.cur_timestamp - g_ptr.last_click_time) <=
                g_ptr.double_click_ms) {
            sint64 dx = (sint64)g_ptr.stats.x - g_ptr.last_click_x;
            sint64 dy = (sint64)g_ptr.stats.y - g_ptr.last_click_y;
            sint64 tol = g_ptr.double_click_tolerance;
            if (dx * dx + dy * dy <= tol * tol) {
                is_double = 1;
                click_count = 2;
            }
        }
        if (is_double) {
            g_ptr.last_click_valid = 0;
        } else {
            g_ptr.last_click_valid = 1;
            g_ptr.last_click_time = g_ptr.cur_timestamp;
            g_ptr.last_click_target = target;
            g_ptr.last_click_button = button;
            g_ptr.last_click_x = g_ptr.stats.x;
            g_ptr.last_click_y = g_ptr.stats.y;
        }
        g_ptr.stats.clicks++;
        g_ptr.stats.last_click_count = click_count;
        ev.type = GFX_POINTER_EV_CLICK;
        ev.click_count = click_count;
        if (g_ptr.log_enabled) {
            debug_print("[pointer] click target=");
            pointer_print_u32(target);
            debug_print(" button=");
            pointer_print_u32(button);
            debug_print(" count=");
            pointer_print_u32(click_count);
            debug_print(" x=");
            pointer_print_s32(g_ptr.stats.x);
            debug_print(" y=");
            pointer_print_s32(g_ptr.stats.y);
            debug_print("\n");
        }
        pointer_dispatch(&ev);
        if (is_double) {
            g_ptr.stats.double_clicks++;
            ev.type = GFX_POINTER_EV_DOUBLE_CLICK;
            ev.click_count = 2;
            if (g_ptr.log_enabled) {
                debug_print("[pointer] double-click target=");
                pointer_print_u32(target);
                debug_print(" button=");
                pointer_print_u32(button);
                debug_print(" x=");
                pointer_print_s32(g_ptr.stats.x);
                debug_print(" y=");
                pointer_print_s32(g_ptr.stats.y);
                debug_print("\n");
            }
            pointer_dispatch(&ev);
        }
    } else {
        g_ptr.last_click_valid = 0;
    }

    pointer_update_hover();
    g_ptr.stats.state = g_ptr.stats.hover_target ?
        GFX_POINTER_STATE_HOVER : GFX_POINTER_STATE_IDLE;
    if (g_ptr.log_enabled) {
        pointer_log_state(g_ptr.stats.state);
    }
}

static void pointer_handle_move(uint32 old_buttons, uint32 new_buttons) {
    (void)old_buttons;
    g_ptr.stats.moves++;

    if (g_ptr.stats.state == GFX_POINTER_STATE_PRESSED ||
        g_ptr.stats.state == GFX_POINTER_STATE_DRAG) {
        if ((new_buttons & g_ptr.press_button) == 0) {
            pointer_cancel_internal("button-lost");
            return;
        }
    }

    if (g_ptr.stats.state == GFX_POINTER_STATE_PRESSED) {
        sint64 dx = (sint64)g_ptr.stats.x - g_ptr.press_x;
        sint64 dy = (sint64)g_ptr.stats.y - g_ptr.press_y;
        sint64 threshold = g_ptr.drag_threshold;
        if (dx * dx + dy * dy > threshold * threshold) {
            g_ptr.stats.state = GFX_POINTER_STATE_DRAG;
            g_ptr.stats.drags++;
            gfx_pointer_event_t ev;
            pointer_fill_event(&ev, GFX_POINTER_EV_DRAG_START,
                               g_ptr.capture_target);
            ev.dx = (sint32)dx;
            ev.dy = (sint32)dy;
            if (g_ptr.log_enabled) {
                debug_print("[pointer] drag-start target=");
                pointer_print_u32(g_ptr.capture_target);
                debug_print(" x=");
                pointer_print_s32(g_ptr.stats.x);
                debug_print(" y=");
                pointer_print_s32(g_ptr.stats.y);
                debug_print(" dx=");
                pointer_print_s32((sint32)dx);
                debug_print(" dy=");
                pointer_print_s32((sint32)dy);
                debug_print("\n");
            }
            pointer_dispatch(&ev);
            if (g_ptr.log_enabled) {
                pointer_log_state(g_ptr.stats.state);
            }
            pointer_fill_event(&ev, GFX_POINTER_EV_DRAG_MOVE,
                               g_ptr.capture_target);
            pointer_dispatch(&ev);
            return;
        }
        pointer_update_hover();
        gfx_pointer_event_t ev;
        pointer_fill_event(&ev, GFX_POINTER_EV_MOVE, g_ptr.capture_target);
        pointer_dispatch(&ev);
        return;
    }

    if (g_ptr.stats.state == GFX_POINTER_STATE_DRAG) {
        gfx_pointer_event_t ev;
        pointer_fill_event(&ev, GFX_POINTER_EV_DRAG_MOVE,
                           g_ptr.capture_target);
        pointer_dispatch(&ev);
        return;
    }

    pointer_update_hover();
    gfx_pointer_event_t ev;
    pointer_fill_event(&ev, GFX_POINTER_EV_MOVE,
                       g_ptr.stats.hover_target);
    pointer_dispatch(&ev);
}

static void pointer_handle_wheel(sint32 delta) {
    uint32 target = pointer_hit();
    if (g_ptr.stats.state == GFX_POINTER_STATE_IDLE ||
        g_ptr.stats.state == GFX_POINTER_STATE_HOVER) {
        if (target != g_ptr.stats.hover_target) {
            g_ptr.stats.hover_target = target;
            g_ptr.stats.state = target ? GFX_POINTER_STATE_HOVER
                                       : GFX_POINTER_STATE_IDLE;
            g_ptr.stats.hovers++;
            gfx_pointer_event_t hover_ev;
            pointer_fill_event(&hover_ev, GFX_POINTER_EV_HOVER, target);
            if (g_ptr.log_enabled) {
                pointer_log_state(g_ptr.stats.state);
                debug_print("[pointer] hover target=");
                pointer_print_u32(target);
                debug_print(" x=");
                pointer_print_s32(g_ptr.stats.x);
                debug_print(" y=");
                pointer_print_s32(g_ptr.stats.y);
                debug_print("\n");
            }
            pointer_dispatch(&hover_ev);
        }
    }
    g_ptr.stats.wheels++;
    gfx_pointer_event_t ev;
    pointer_fill_event(&ev, GFX_POINTER_EV_WHEEL, target);
    ev.wheel_delta = delta;
    if (g_ptr.log_enabled) {
        debug_print("[pointer] wheel target=");
        pointer_print_u32(target);
        debug_print(" x=");
        pointer_print_s32(g_ptr.stats.x);
        debug_print(" y=");
        pointer_print_s32(g_ptr.stats.y);
        debug_print(" delta=");
        pointer_print_s32(delta);
        debug_print("\n");
    }
    pointer_dispatch(&ev);
}

void gfx_pointer_handle_event(const input_event_t* event) {
    if (!event || !g_ptr.initialized) {
        return;
    }

    switch (event->type) {
        case INPUT_EVENT_MOUSE_MOVE:
        case INPUT_EVENT_MOUSE_PRESS:
        case INPUT_EVENT_MOUSE_RELEASE:
        case INPUT_EVENT_MOUSE_WHEEL:
            break;
        default:
            return;
    }

    uint32 old_buttons = g_ptr.stats.buttons;
    uint32 new_buttons = (uint32)event->data.mouse.buttons &
        (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT | MOUSE_BUTTON_MIDDLE);
    g_ptr.stats.buttons = new_buttons;
    g_ptr.stats.x = event->data.mouse.x;
    g_ptr.stats.y = event->data.mouse.y;
    g_ptr.cur_timestamp = event->timestamp;
    g_ptr.cur_source = event->source;
    g_ptr.cur_dx = event->data.mouse.dx;
    g_ptr.cur_dy = event->data.mouse.dy;

    switch (event->type) {
        case INPUT_EVENT_MOUSE_MOVE:
            pointer_handle_move(old_buttons, new_buttons);
            break;
        case INPUT_EVENT_MOUSE_PRESS:
            pointer_handle_press(old_buttons, new_buttons,
                                 (uint32)event->data.mouse.button_changed);
            break;
        case INPUT_EVENT_MOUSE_RELEASE:
            pointer_handle_release(old_buttons, new_buttons,
                                   (uint32)event->data.mouse.button_changed);
            break;
        case INPUT_EVENT_MOUSE_WHEEL:
            pointer_handle_wheel(event->data.mouse.wheel_delta);
            break;
        default:
            break;
    }
}

/* ---------------------------------------------------------------
 * Offscreen pointer state-machine selftest
 * --------------------------------------------------------------- */

#define PT_ST_MAX_EVENTS 64

typedef struct pt_record {
    gfx_pointer_event_type_t type;
    uint32 target;
    uint32 button;
    uint32 click_count;
    sint32 wheel_delta;
    gfx_pointer_state_t state;
} pt_record_t;

static pt_record_t g_pt_events[PT_ST_MAX_EVENTS];
static uint32 g_pt_event_count;

static uint32 pt_test_hit(sint32 x, sint32 y, void* user_data) {
    (void)user_data;
    if (y < 0 || y >= 32) {
        return 0;
    }
    return x < 32 ? 1u : 2u;
}

static void pt_test_dispatch(const gfx_pointer_event_t* ev, void* user_data) {
    (void)user_data;
    if (!ev || g_pt_event_count >= PT_ST_MAX_EVENTS) {
        return;
    }
    pt_record_t* r = &g_pt_events[g_pt_event_count++];
    r->type = ev->type;
    r->target = ev->target;
    r->button = ev->button;
    r->click_count = ev->click_count;
    r->wheel_delta = ev->wheel_delta;
    r->state = ev->state;
}

static uint32 pt_count_type(gfx_pointer_event_type_t type) {
    uint32 count = 0;
    for (uint32 i = 0; i < g_pt_event_count; i++) {
        if (g_pt_events[i].type == type) {
            count++;
        }
    }
    return count;
}

static uint8 pt_has_event(gfx_pointer_event_type_t type, uint32 target) {
    for (uint32 i = 0; i < g_pt_event_count; i++) {
        if (g_pt_events[i].type == type &&
            (target == 0xFFFFFFFFu || g_pt_events[i].target == target)) {
            return 1;
        }
    }
    return 0;
}

static input_event_t pt_make_event(input_event_type_t type,
                                   sint32 x, sint32 y, sint32 dx, sint32 dy,
                                   uint32 buttons, uint32 changed,
                                   sint32 wheel, uint32 timestamp) {
    input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.source = INPUT_SOURCE_SYNTHETIC;
    ev.timestamp = timestamp;
    ev.data.mouse.x = x;
    ev.data.mouse.y = y;
    ev.data.mouse.dx = dx;
    ev.data.mouse.dy = dy;
    ev.data.mouse.buttons = (mouse_button_t)buttons;
    ev.data.mouse.button_changed = (mouse_button_t)changed;
    ev.data.mouse.wheel_delta = wheel;
    return ev;
}

static int pt_fail(const char* name) {
    debug_print("POINTER: selftest FAIL ");
    debug_print(name);
    debug_print("\n");
    return -1;
}

int gfx_pointer_selftest(void) {
    if (gfx_cursor_selftest() != 0) {
        return pt_fail("cursor-sprite");
    }
    if (gfx_compositor_cursor_selftest() != 0) {
        return pt_fail("cursor-overlay");
    }

    struct gfx_pointer_state saved = g_ptr;
    gfx_pointer_init(pt_test_hit, pt_test_dispatch, NULL);
    gfx_pointer_set_log(0);
    g_pt_event_count = 0;

    input_event_t ev;

    /* Hover resolution and no drag before the 4 px threshold. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 10, 10, 10, 10, 0, 0, 0, 100);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_stats_t st;
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_HOVER || st.hover_target != 1u ||
        pt_count_type(GFX_POINTER_EV_HOVER) != 1u) {
        g_ptr = saved;
        return pt_fail("hover");
    }

    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 14, 12, 4, 2, 0, 0, 0, 110);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_PRESS, 14, 12, 0, 0,
                       MOUSE_BUTTON_LEFT, MOUSE_BUTTON_LEFT, 0, 200);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_PRESSED ||
        st.capture_target != 1u || st.presses != 1u) {
        g_ptr = saved;
        return pt_fail("press");
    }

    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 16, 14, 2, 2,
                       MOUSE_BUTTON_LEFT, 0, 0, 210);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_PRESSED || st.drags != 0u) {
        g_ptr = saved;
        return pt_fail("threshold");
    }

    /* Crossing the threshold enters drag and keeps the original capture even
     * after leaving the originating target region. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 44, 10, 28, -4,
                       MOUSE_BUTTON_LEFT, 0, 0, 220);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_DRAG || st.drags != 1u ||
        st.capture_target != 1u ||
        !pt_has_event(GFX_POINTER_EV_DRAG_START, 1u) ||
        !pt_has_event(GFX_POINTER_EV_DRAG_MOVE, 1u)) {
        g_ptr = saved;
        return pt_fail("drag-start");
    }

    ev = pt_make_event(INPUT_EVENT_MOUSE_RELEASE, 44, 10, 0, 0, 0,
                       MOUSE_BUTTON_LEFT, 0, 230);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_HOVER || st.hover_target != 2u ||
        st.clicks != 0u || st.releases != 1u ||
        !pt_has_event(GFX_POINTER_EV_RELEASE, 1u)) {
        g_ptr = saved;
        return pt_fail("drag-release");
    }

    /* Single click on target 1. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 10, 10, -34, 0, 0, 0, 0, 300);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_PRESS, 10, 10, 0, 0,
                       MOUSE_BUTTON_LEFT, MOUSE_BUTTON_LEFT, 0, 310);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_RELEASE, 10, 10, 0, 0, 0,
                       MOUSE_BUTTON_LEFT, 0, 330);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.clicks != 1u || st.double_clicks != 0u ||
        st.last_click_count != 1u || st.state != GFX_POINTER_STATE_HOVER ||
        pt_count_type(GFX_POINTER_EV_CLICK) != 1u) {
        g_ptr = saved;
        return pt_fail("click");
    }

    /* Second click within 400 ms and movement tolerance => double click. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_PRESS, 11, 11, 0, 0,
                       MOUSE_BUTTON_LEFT, MOUSE_BUTTON_LEFT, 0, 400);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_RELEASE, 11, 11, 0, 0, 0,
                       MOUSE_BUTTON_LEFT, 0, 420);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.clicks != 2u || st.double_clicks != 1u ||
        st.last_click_count != 2u ||
        !pt_has_event(GFX_POINTER_EV_DOUBLE_CLICK, 1u) ||
        pt_count_type(GFX_POINTER_EV_CLICK) != 2u) {
        g_ptr = saved;
        return pt_fail("double-click");
    }

    /* A click after the window expires is a fresh single click. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_PRESS, 10, 10, 0, 0,
                       MOUSE_BUTTON_LEFT, MOUSE_BUTTON_LEFT, 0, 900);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_RELEASE, 10, 10, 0, 0, 0,
                       MOUSE_BUTTON_LEFT, 0, 920);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.clicks != 3u || st.double_clicks != 1u ||
        st.last_click_count != 1u) {
        g_ptr = saved;
        return pt_fail("double-click-window");
    }

    /* Wheel over target 2. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 40, 10, 30, 0, 0, 0, 0, 1000);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_WHEEL, 40, 10, 0, 0, 0, 0, 1, 1010);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.wheels != 1u || !pt_has_event(GFX_POINTER_EV_WHEEL, 2u)) {
        g_ptr = saved;
        return pt_fail("wheel");
    }

    /* Lost release while pressed cancels capture without a click. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 10, 10, -30, 0, 0, 0, 0, 1090);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_PRESS, 10, 10, 0, 0,
                       MOUSE_BUTTON_LEFT, MOUSE_BUTTON_LEFT, 0, 1100);
    gfx_pointer_handle_event(&ev);
    ev = pt_make_event(INPUT_EVENT_MOUSE_MOVE, 12, 10, 2, 0, 0, 0, 0, 1110);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_HOVER || st.cancels != 1u ||
        st.clicks != 3u || st.capture_target != 0u ||
        !pt_has_event(GFX_POINTER_EV_CANCEL, 1u)) {
        g_ptr = saved;
        return pt_fail("lost-release");
    }

    /* Explicit focus-loss cancellation clears capture safely. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_PRESS, 12, 10, 0, 0,
                       MOUSE_BUTTON_LEFT, MOUSE_BUTTON_LEFT, 0, 1200);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_cancel("focus-loss");
    gfx_pointer_get_stats(&st);
    if (st.state != GFX_POINTER_STATE_HOVER || st.cancels != 2u ||
        st.buttons != 0u || st.clicks != 3u ||
        pt_count_type(GFX_POINTER_EV_CANCEL) != 2u) {
        g_ptr = saved;
        return pt_fail("focus-cancel");
    }

    /* A stray release without a press must not synthesize a click. */
    ev = pt_make_event(INPUT_EVENT_MOUSE_RELEASE, 12, 10, 0, 0, 0,
                       MOUSE_BUTTON_LEFT, 0, 1300);
    gfx_pointer_handle_event(&ev);
    gfx_pointer_get_stats(&st);
    if (st.clicks != 3u || st.releases != 4u) {
        g_ptr = saved;
        return pt_fail("stray-release");
    }

    g_ptr = saved;
    debug_print("POINTER: selftest PASS\n");
    return 0;
}
