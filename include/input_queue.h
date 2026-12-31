#ifndef INPUT_QUEUE_H
#define INPUT_QUEUE_H

#include "types.h"
#include "input_events.h"

/*
 * Bounded IRQ-safe raw input queue.
 *
 * Keyboard/mouse drivers are producers: they only enqueue a small fixed-size
 * payload inside a short interrupt-disabled critical section.  All state
 * mutation, translation, listener dispatch and GUI callbacks happen later in
 * main-loop context when input_pump() drains this queue.
 */

#define INPUT_RAW_QUEUE_SIZE 256

typedef enum {
    INPUT_RAW_NONE = 0,
    INPUT_RAW_KEY_SCANCODE,
    INPUT_RAW_MOUSE_REPORT,
    INPUT_RAW_MOUSE_WHEEL,
    INPUT_RAW_EVENT
} input_raw_type_t;

typedef struct input_raw_event {
    input_raw_type_t type;
    input_source_t source;
    uint64 timestamp;
    union {
        sint32 scancode;
        struct {
            sint32 dx;
            sint32 dy;
            uint32 buttons;
            sint32 wheel;
        } mouse;
        sint32 wheel_delta;
        input_event_t event;
    } data;
} input_raw_event_t;

typedef struct input_queue_stats {
    uint32 capacity;
    uint32 depth;
    uint32 max_depth;
    uint32 pushed;
    uint32 popped;
    uint32 overflow;    /* pushes that arrived while the ring was full */
    uint32 dropped;     /* full-ring events that could not be coalesced */
    uint32 coalesced;   /* mouse-move reports merged during overflow */
} input_queue_stats_t;

void input_queue_init(void);

uint8 input_queue_push(const input_raw_event_t* event);
uint8 input_queue_enqueue_key(input_source_t source, sint32 scancode);
uint8 input_queue_enqueue_mouse(input_source_t source, sint32 dx, sint32 dy,
                                uint32 buttons, sint32 wheel);
uint8 input_queue_enqueue_wheel(input_source_t source, sint32 delta);
uint8 input_queue_enqueue_event(input_source_t source,
                                const input_event_t* event);

/* Main-loop consumer (input_pump). */
uint8 input_queue_pop(input_raw_event_t* out_event);

uint32 input_queue_depth(void);
void input_queue_get_stats(input_queue_stats_t* out_stats);

#endif /* INPUT_QUEUE_H */
