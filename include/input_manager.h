#ifndef INPUT_MANAGER_H
#define INPUT_MANAGER_H

#include "types.h"
#include "input_events.h"
#include "input_queue.h"
#include "gfx_pointer.h"

/*
 * Input Manager - AutismOS
 *
 * Main-loop hub for input events.  Raw keyboard/mouse reports are enqueued by
 * drivers through input_queue.c; input_pump() drains them in main-loop
 * context, updates unified state, and dispatches listeners/polled events.
 */

// ============================================================================
// Configuration
// ============================================================================

#define MAX_LISTENERS 8

// ============================================================================
// Input Manager State
// ============================================================================

typedef struct input_manager {
    // Public event queue (drained by applications with input_poll_event)
    input_queue_t queue;

    // Listeners (all callbacks invoked only from input_pump)
    input_listener_t listeners[MAX_LISTENERS];
    uint32 listener_count;

    // Current state
    mouse_state_t mouse;
    input_modifiers_t modifiers;

    // Native display bounds used for pointer clamping
    sint32 display_w;
    sint32 display_h;

    // Settings
    uint8 mouse_sensitivity;    // 1-10, level 5 = 1.0x
    uint16 mouse_sensitivity_q8; // fixed-point sensitivity, 256 = 1.0x
    uint8 mouse_acceleration;   // 0-3, 0 = off
    uint8 mouse_smoothing;      // 0-3, 0 = off

    // Smoothing state
    sint32 mouse_velocity_x;
    sint32 mouse_velocity_y;

    // Last event source / keyboard translation state
    input_source_t mouse_source;
    input_source_t keyboard_source;
    input_source_t last_source;
    uint8 extended_prefix;
    uint8 log_enabled;
    uint8 tick_synced;
    uint32 last_timer_tick;

    // Timestamp (ticks since boot, advanced from main-loop pump)
    uint32 tick_count;

    // Last pressed key code (set on key press only, never on release).
    uint32 last_key_code;
} input_manager_t;

typedef struct gfx_input_stats {
    uint32 queue_capacity;
    uint32 queue_depth;
    uint32 queue_high_water;
    uint32 queue_pushed;
    uint32 queue_popped;
    uint32 queue_overflow;
    uint32 queue_dropped;
    uint32 queue_coalesced;
    input_source_t active_source;
    sint32 pointer_x;
    sint32 pointer_y;
    uint32 pointer_buttons;
    uint8 pointer_visible;
    uint8 reserved[3];
    gfx_pointer_state_t pointer_state;
    uint32 pointer_hover_target;
    uint32 pointer_capture_target;
    uint32 pointer_moves;
    uint32 pointer_presses;
    uint32 pointer_drags;
    uint32 pointer_clicks;
    uint32 last_key_code;
} gfx_input_stats_t;

// ============================================================================
// Initialization
// ============================================================================

void input_manager_init(void);

// Main-loop pump: drains the raw queue, updates state, dispatches listeners.
void input_pump(void);

// Offscreen selftest; logs "INPUT: selftest PASS" on success.
int input_selftest(void);

// ============================================================================
// Event Posting (drivers call the raw queue helpers in input_queue.h;
// these compatibility wrappers enqueue and dispatch only from input_pump)
// ============================================================================

void input_post_event(const input_event_t* event);

void input_post_mouse_move(sint32 dx, sint32 dy);
void input_post_mouse_button(mouse_button_t button, uint8 pressed);
void input_post_mouse_wheel(sint32 delta);
void input_post_key(keycode_t keycode, uint8 pressed, char character);

// ============================================================================
// Event Consumption (main-loop context)
// ============================================================================

uint8 input_poll_event(input_event_t* out_event);
uint8 input_has_events(void);
void input_flush_events(void);

// ============================================================================
// Listeners
// ============================================================================

int input_add_listener(const char* name, input_listener_fn callback,
                       void* user_data, uint8 priority);
void input_remove_listener(const char* name);

// ============================================================================
// State Queries
// ============================================================================

const mouse_state_t* input_get_mouse_state(void);
const input_modifiers_t* input_get_modifiers(void);

sint32 input_get_mouse_x(void);
sint32 input_get_mouse_y(void);
mouse_button_t input_get_mouse_buttons(void);
uint8 input_mouse_button_down(mouse_button_t button);
input_source_t input_get_mouse_source(void);
input_source_t input_get_last_source(void);
void input_get_queue_stats(input_queue_stats_t* out_stats);
void input_get_stats(gfx_input_stats_t* out_stats);
uint32 input_get_last_key_code(void);

// ============================================================================
// Mouse Control
// ============================================================================

void input_set_mouse_position(sint32 x, sint32 y);
void input_set_mouse_visible(uint8 visible);
void input_confine_mouse(sint32 x, sint32 y, sint32 w, sint32 h);
void input_unconfine_mouse(void);

// ============================================================================
// Settings
// ============================================================================

void input_set_mouse_sensitivity(uint8 level);  // 1-10, 5 = 1.0x
void input_set_mouse_acceleration(uint8 level); // 0-3
void input_set_mouse_smoothing(uint8 level);    // 0-3

// ============================================================================
// Tick Update (called from main-loop input_pump, never from IRQ)
// ============================================================================

void input_tick(void);

#endif // INPUT_MANAGER_H
