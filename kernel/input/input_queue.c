#include "input_queue.h"
#include "string.h"

extern volatile uint64 g_timer_ticks;

static input_raw_event_t g_raw_ring[INPUT_RAW_QUEUE_SIZE];
static volatile uint32 g_raw_head = 0;
static volatile uint32 g_raw_tail = 0;
static volatile uint32 g_raw_depth = 0;
static input_queue_stats_t g_raw_stats;

static uint64 input_irq_save(void) {
    uint64 flags;
    asm volatile("pushfq; popq %0" : "=r"(flags) :: "memory");
    asm volatile("cli" ::: "memory");
    return flags;
}

static void input_irq_restore(uint64 flags) {
    if (flags & (1ULL << 9)) {
        asm volatile("sti" ::: "memory");
    }
}

static sint32 sat_add_s32(sint32 a, sint32 b) {
    sint64 sum = (sint64)a + (sint64)b;
    if (sum > 2147483647LL) return 2147483647;
    if (sum < -2147483647LL - 1LL) return (sint32)(-2147483647LL - 1LL);
    return (sint32)sum;
}

void input_queue_init(void) {
    uint64 flags = input_irq_save();
    g_raw_head = 0;
    g_raw_tail = 0;
    g_raw_depth = 0;
    memset(&g_raw_stats, 0, sizeof(g_raw_stats));
    g_raw_stats.capacity = INPUT_RAW_QUEUE_SIZE;
    input_irq_restore(flags);
}

uint8 input_queue_push(const input_raw_event_t* event) {
    if (!event) return 0;

    uint64 flags = input_irq_save();
    uint8 ok = 0;

    if (g_raw_depth >= INPUT_RAW_QUEUE_SIZE) {
        g_raw_stats.overflow++;

        /* Only coalesce mouse motion while overflowing, and only when the
         * newest queued event is a compatible button/wheel-free report. */
        uint32 last = (g_raw_head + INPUT_RAW_QUEUE_SIZE - 1u) %
                      INPUT_RAW_QUEUE_SIZE;
        input_raw_event_t* prev = &g_raw_ring[last];
        if (event->type == INPUT_RAW_MOUSE_REPORT &&
            g_raw_depth != 0 &&
            prev->type == INPUT_RAW_MOUSE_REPORT &&
            prev->source == event->source &&
            prev->data.mouse.buttons == event->data.mouse.buttons &&
            prev->data.mouse.wheel == 0 &&
            event->data.mouse.wheel == 0) {
            prev->data.mouse.dx =
                sat_add_s32(prev->data.mouse.dx, event->data.mouse.dx);
            prev->data.mouse.dy =
                sat_add_s32(prev->data.mouse.dy, event->data.mouse.dy);
            prev->timestamp = (uint64)g_timer_ticks;
            g_raw_stats.coalesced++;
            g_raw_stats.pushed++;
            ok = 1;
        } else {
            g_raw_stats.dropped++;
        }
    } else {
        input_raw_event_t copy = *event;
        copy.timestamp = (uint64)g_timer_ticks;
        g_raw_ring[g_raw_tail] = copy;
        g_raw_tail = (g_raw_tail + 1u) % INPUT_RAW_QUEUE_SIZE;
        g_raw_depth++;
        if (g_raw_depth > g_raw_stats.max_depth) {
            g_raw_stats.max_depth = g_raw_depth;
        }
        g_raw_stats.pushed++;
        ok = 1;
    }

    input_irq_restore(flags);
    return ok;
}

uint8 input_queue_enqueue_key(input_source_t source, sint32 scancode) {
    input_raw_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = INPUT_RAW_KEY_SCANCODE;
    ev.source = source;
    ev.data.scancode = scancode;
    return input_queue_push(&ev);
}

uint8 input_queue_enqueue_mouse(input_source_t source, sint32 dx, sint32 dy,
                                uint32 buttons, sint32 wheel) {
    input_raw_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = INPUT_RAW_MOUSE_REPORT;
    ev.source = source;
    ev.data.mouse.dx = dx;
    ev.data.mouse.dy = dy;
    ev.data.mouse.buttons = buttons;
    ev.data.mouse.wheel = wheel;
    return input_queue_push(&ev);
}

uint8 input_queue_enqueue_wheel(input_source_t source, sint32 delta) {
    input_raw_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = INPUT_RAW_MOUSE_WHEEL;
    ev.source = source;
    ev.data.wheel_delta = delta;
    return input_queue_push(&ev);
}

uint8 input_queue_enqueue_event(input_source_t source,
                                const input_event_t* event) {
    if (!event) return 0;
    input_raw_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = INPUT_RAW_EVENT;
    ev.source = source;
    ev.data.event = *event;
    if (ev.data.event.source == INPUT_SOURCE_NONE) {
        ev.data.event.source = source;
    }
    return input_queue_push(&ev);
}

uint8 input_queue_pop(input_raw_event_t* out_event) {
    if (!out_event) return 0;

    uint64 flags = input_irq_save();
    if (g_raw_depth == 0) {
        input_irq_restore(flags);
        return 0;
    }
    *out_event = g_raw_ring[g_raw_head];
    g_raw_head = (g_raw_head + 1u) % INPUT_RAW_QUEUE_SIZE;
    g_raw_depth--;
    g_raw_stats.popped++;
    input_irq_restore(flags);
    return 1;
}

uint32 input_queue_depth(void) {
    uint64 flags = input_irq_save();
    uint32 depth = g_raw_depth;
    input_irq_restore(flags);
    return depth;
}

void input_queue_get_stats(input_queue_stats_t* out_stats) {
    if (!out_stats) return;

    uint64 flags = input_irq_save();
    *out_stats = g_raw_stats;
    out_stats->capacity = INPUT_RAW_QUEUE_SIZE;
    out_stats->depth = g_raw_depth;
    input_irq_restore(flags);
}
