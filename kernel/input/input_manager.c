#include "input_manager.h"
#include "input_queue.h"
#include "keyboard.h"
#include "gfx_display.h"
#include "video.h"
#include "string.h"

/*
 * Input Manager Implementation - AutismOS
 *
 * All hardware reports enter the bounded raw ring in input_queue.c.  This file
 * consumes that ring only from input_pump() in main-loop context: it updates
 * unified pointer/keyboard state, emits the public event stream, and invokes
 * registered listeners.  No listener, UI, or allocation path runs from IRQ.
 */

extern volatile uint64 g_timer_ticks;

static input_manager_t g_input;

/* Scan-code translation table (set 1, same layout as the legacy driver). */
static const char g_scan_code_chars[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,
    '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '-', 0, 0, 0, '+', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static char input_alternate_char(char ch) {
    switch (ch) {
        case '`': return '~';
        case '1': return '!';
        case '2': return '@';
        case '3': return '#';
        case '4': return '$';
        case '5': return '%';
        case '6': return '^';
        case '7': return '&';
        case '8': return '*';
        case '9': return '(';
        case '0': return ')';
        case '-': return '_';
        case '=': return '+';
        case '[': return '{';
        case ']': return '}';
        case '\\': return '|';
        case ';': return ':';
        case '\'': return '\"';
        case ',': return '<';
        case '.': return '>';
        case '/': return '?';
        case 'q': return 'Q';
        case 'w': return 'W';
        case 'e': return 'E';
        case 'r': return 'R';
        case 't': return 'T';
        case 'y': return 'Y';
        case 'u': return 'U';
        case 'i': return 'I';
        case 'o': return 'O';
        case 'p': return 'P';
        case 'a': return 'A';
        case 's': return 'S';
        case 'd': return 'D';
        case 'f': return 'F';
        case 'g': return 'G';
        case 'h': return 'H';
        case 'j': return 'J';
        case 'k': return 'K';
        case 'l': return 'L';
        case 'z': return 'Z';
        case 'x': return 'X';
        case 'c': return 'C';
        case 'v': return 'V';
        case 'b': return 'B';
        case 'n': return 'N';
        case 'm': return 'M';
        default: return ch;
    }
}

static void input_reset_state(void) {
    memset(&g_input, 0, sizeof(g_input));

    uint32 w = 0;
    uint32 h = 0;
    if (gfx_display_available()) {
        w = gfx_display_width();
        h = gfx_display_height();
    }
    if (w == 0 || h == 0) {
        w = 640;
        h = 480;
    }
    if (w < 2) w = 2;
    if (h < 2) h = 2;

    g_input.display_w = (sint32)w;
    g_input.display_h = (sint32)h;

    /* Start in the middle of the native display. */
    g_input.mouse.x = (sint32)(w / 2u);
    g_input.mouse.y = (sint32)(h / 2u);
    g_input.mouse.visible = 1;

    g_input.mouse_sensitivity = 5;       /* level 5 == 1.0x */
    g_input.mouse_sensitivity_q8 = 256;  /* fixed point 1.0 */
    g_input.mouse_acceleration = 0;      /* off by default */
    g_input.mouse_smoothing = 0;         /* off by default */

    g_input.log_enabled = 1;
    g_input.last_timer_tick = (uint32)g_timer_ticks;
    g_input.tick_synced = 0;

    input_queue_init();
}

void input_manager_init(void) {
    input_reset_state();
}

// ============================================================================
// Internal: Clamp mouse to native display/confine region
// ============================================================================

static void input_clamp_mouse(void) {
    sint32 min_x = 0;
    sint32 min_y = 0;
    sint32 max_x = g_input.display_w - 1;
    sint32 max_y = g_input.display_h - 1;

    if (max_x < min_x) max_x = min_x;
    if (max_y < min_y) max_y = min_y;

    if (g_input.mouse.confined) {
        if (g_input.mouse.confine_x > min_x) min_x = g_input.mouse.confine_x;
        if (g_input.mouse.confine_y > min_y) min_y = g_input.mouse.confine_y;
        sint32 cx1 = g_input.mouse.confine_x +
                     (g_input.mouse.confine_w > 0 ? g_input.mouse.confine_w - 1 : 0);
        sint32 cy1 = g_input.mouse.confine_y +
                     (g_input.mouse.confine_h > 0 ? g_input.mouse.confine_h - 1 : 0);
        if (cx1 < max_x) max_x = cx1;
        if (cy1 < max_y) max_y = cy1;
        if (max_x < min_x) max_x = min_x;
        if (max_y < min_y) max_y = min_y;
    }

    if (g_input.mouse.x < min_x) g_input.mouse.x = min_x;
    if (g_input.mouse.y < min_y) g_input.mouse.y = min_y;
    if (g_input.mouse.x > max_x) g_input.mouse.x = max_x;
    if (g_input.mouse.y > max_y) g_input.mouse.y = max_y;
}

// ============================================================================
// Logging (main-loop only; never called from an IRQ producer)
// ============================================================================

static const char* input_source_name(input_source_t source) {
    switch (source) {
        case INPUT_SOURCE_PS2: return "PS2";
        case INPUT_SOURCE_XHCI: return "XHCI";
        case INPUT_SOURCE_SYNTHETIC: return "SYNTH";
        case INPUT_SOURCE_NONE: return "NONE";
        default: return "UNKNOWN";
    }
}

static void input_log_dec(sint32 value) {
    char buf[16];
    uint32 pos = 0;
    uint32 mag;
    if (value < 0) {
        buf[pos++] = '-';
        mag = (uint32)(-(value + 1)) + 1u;
    } else {
        mag = (uint32)value;
    }
    char tmp[12];
    uint32 n = 0;
    if (mag == 0) {
        tmp[n++] = '0';
    } else {
        while (mag != 0 && n < 10u) {
            tmp[n++] = (char)('0' + (mag % 10u));
            mag /= 10u;
        }
    }
    while (n > 0 && pos + 1u < sizeof(buf)) {
        buf[pos++] = tmp[--n];
    }
    buf[pos] = '\0';
    debug_print(buf);
}

static void input_log_event(const input_event_t* event) {
    if (!g_input.log_enabled || !event) return;

    debug_print("[input] source=");
    debug_print(input_source_name(event->source));

    switch (event->type) {
        case INPUT_EVENT_KEY_PRESS:
        case INPUT_EVENT_KEY_RELEASE:
            debug_print(event->type == INPUT_EVENT_KEY_PRESS ?
                        " key press code=" : " key release code=");
            input_log_dec((sint32)event->data.key.keycode);
            debug_print(" char=");
            input_log_dec((sint32)(uint8)event->data.key.character);
            debug_print(" shift=");
            input_log_dec(event->data.key.shift);
            debug_print(" ctrl=");
            input_log_dec(event->data.key.ctrl);
            debug_print(" alt=");
            input_log_dec(event->data.key.alt);
            debug_print(" caps=");
            input_log_dec(event->data.key.capslock);
            debug_print("\n");
            break;
        case INPUT_EVENT_MOUSE_MOVE:
            debug_print(" mouse move x=");
            input_log_dec(event->data.mouse.x);
            debug_print(" y=");
            input_log_dec(event->data.mouse.y);
            debug_print(" dx=");
            input_log_dec(event->data.mouse.dx);
            debug_print(" dy=");
            input_log_dec(event->data.mouse.dy);
            debug_print(" buttons=");
            input_log_dec((sint32)event->data.mouse.buttons);
            debug_print("\n");
            break;
        case INPUT_EVENT_MOUSE_PRESS:
        case INPUT_EVENT_MOUSE_RELEASE:
            debug_print(event->type == INPUT_EVENT_MOUSE_PRESS ?
                        " mouse press x=" : " mouse release x=");
            input_log_dec(event->data.mouse.x);
            debug_print(" y=");
            input_log_dec(event->data.mouse.y);
            debug_print(" button=");
            input_log_dec((sint32)event->data.mouse.button_changed);
            debug_print(" buttons=");
            input_log_dec((sint32)event->data.mouse.buttons);
            debug_print("\n");
            break;
        case INPUT_EVENT_MOUSE_WHEEL:
            debug_print(" mouse wheel x=");
            input_log_dec(event->data.mouse.x);
            debug_print(" y=");
            input_log_dec(event->data.mouse.y);
            debug_print(" delta=");
            input_log_dec(event->data.mouse.wheel_delta);
            debug_print("\n");
            break;
        default:
            debug_print(" event=");
            input_log_dec((sint32)event->type);
            debug_print("\n");
            break;
    }
}

// ============================================================================
// Public Event Emission (main-loop input_pump only)
// ============================================================================

static void input_emit(const input_event_t* event) {
    if (!event) return;

    input_event_t ev = *event;
    input_queue_t* q = &g_input.queue;
    if (q->count >= INPUT_QUEUE_SIZE) {
        q->head = (q->head + 1u) % INPUT_QUEUE_SIZE;
        q->count--;
    }
    q->events[q->tail] = ev;
    q->tail = (q->tail + 1u) % INPUT_QUEUE_SIZE;
    q->count++;

    g_input.last_source = ev.source;
    if (ev.type == INPUT_EVENT_KEY_PRESS) {
        g_input.last_key_code = ev.data.key.keycode;
    }
    input_log_event(&ev);

    for (uint32 i = 0; i < g_input.listener_count; i++) {
        input_listener_t* listener = &g_input.listeners[i];
        if (listener->active && listener->callback) {
            listener->callback(&ev, listener->user_data);
        }
    }
}

// ============================================================================
// Keyboard Translation (set 1 scancodes -> key events)
// ============================================================================

static void input_process_scancode(const input_raw_event_t* raw) {
    sint32 sc = raw->data.scancode;
    if (sc <= 0 || sc > 0xFF) return;

    if ((uint8)sc == 0xE0) {
        g_input.extended_prefix = 1;
        return;
    }

    uint8 byte = (uint8)sc;
    uint8 code = (uint8)(byte & 0x7Fu);
    uint8 release = (byte & 0x80u) ? 1u : 0u;
    uint8 extended = g_input.extended_prefix;
    g_input.extended_prefix = 0;

    keycode_t keycode = (keycode_t)code;
    char ch = 0;
    uint8 enqueue_kb = 0;
    uint8 default_char = 0;

    if (extended) {
        if (code == 0x5B) {
            keycode = KEY_LWIN;
            if (!release) ch = KB_KEY_WIN;
        } else if (code == 0x5C) {
            keycode = KEY_RWIN;
            if (!release) ch = KB_KEY_WIN;
        } else if (code == 0x48) {
            keycode = KEY_UP;
            if (!release) ch = KB_KEY_UP;
        } else if (code == 0x50) {
            keycode = KEY_DOWN;
            if (!release) ch = KB_KEY_DOWN;
        } else if (code == 0x4B) {
            keycode = KEY_LEFT;
            if (!release) ch = KB_KEY_LEFT;
        } else if (code == 0x4D) {
            keycode = KEY_RIGHT;
            if (!release) ch = KB_KEY_RIGHT;
        }
        if (!release && ch) enqueue_kb = 1;
    } else if (code == 0x2A || code == 0x36) {
        keycode = KEY_SHIFT;
        g_input.modifiers.shift = release ? 0u : 1u;
    } else if (code == 0x1D) {
        keycode = KEY_CTRL;
        g_input.modifiers.ctrl = release ? 0u : 1u;
    } else if (code == 0x38) {
        keycode = KEY_ALT;
        g_input.modifiers.alt = release ? 0u : 1u;
    } else if (code == 0x3A) {
        keycode = KEY_CAPSLOCK;
        if (!release) {
            g_input.modifiers.capslock = g_input.modifiers.capslock ? 0u : 1u;
        }
    } else {
        switch (code) {
            case 0x3B:
                keycode = KEY_F1;
                if (!release) ch = KB_KEY_F1;
                break;
            case 0x3C:
                keycode = KEY_F2;
                if (!release) ch = KB_KEY_F2;
                break;
            case 0x3D:
                keycode = KEY_F3;
                if (!release) ch = KB_KEY_F3;
                break;
            case 0x3E:
                keycode = KEY_F4;
                if (!release) ch = KB_KEY_F4;
                break;
            case 0x3F:
                keycode = KEY_F5;
                if (!release) ch = KB_KEY_F5;
                break;
            case 0x44:
                keycode = KEY_F10;
                if (!release) ch = KB_KEY_F10;
                break;
            case 0x58:
                keycode = KEY_F12;
                if (!release) ch = KB_KEY_F12;
                break;
            case 0x0F:
                keycode = KEY_TAB;
                if (!release) {
                    ch = g_input.modifiers.alt ? KB_KEY_TAB : '\t';
                }
                break;
            default:
                keycode = (keycode_t)code;
                default_char = 1;
                break;
        }
    }

    if (!release && default_char) {
        ch = g_scan_code_chars[code];
        if (g_input.modifiers.capslock && ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        }
        if (g_input.modifiers.shift) {
            ch = input_alternate_char(ch);
        }
        if (g_input.modifiers.ctrl && ch != 0) {
            if (ch == 'c' || ch == 'C') {
                ch = KB_KEY_CTRL_C;
                enqueue_kb = 1;
            } else if (ch == 'q' || ch == 'Q') {
                ch = 17;
            } else if (ch == 'w' || ch == 'W') {
                ch = 23;
            } else if (ch == 'n' || ch == 'N') {
                ch = 14;
            } else if (ch == 'm' || ch == 'M') {
                ch = 13;
            } else if (ch == 't' || ch == 'T') {
                ch = 20;
            } else if (ch == 'r' || ch == 'R') {
                ch = 18;
            } else if (ch == 'i' || ch == 'I') {
                ch = 9;
            } else {
                ch = 0;
            }
        } else if (ch != 0) {
            enqueue_kb = 1;
        }
    }

    input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = release ? INPUT_EVENT_KEY_RELEASE : INPUT_EVENT_KEY_PRESS;
    ev.source = raw->source;
    ev.timestamp = (uint32)raw->timestamp;
    ev.data.key.keycode = keycode;
    ev.data.key.character = ch;
    ev.data.key.shift = g_input.modifiers.shift;
    ev.data.key.ctrl = g_input.modifiers.ctrl;
    ev.data.key.alt = g_input.modifiers.alt;
    ev.data.key.capslock = g_input.modifiers.capslock;

    if (!release && enqueue_kb && ch != 0) {
        keyboard_enqueue_char(ch);
    }

    g_input.keyboard_source = raw->source;
    g_input.last_source = raw->source;
    input_emit(&ev);
}

// ============================================================================
// Mouse Processing (raw relative reports -> native pointer stream)
// ============================================================================

static sint32 input_scale_axis(sint32 delta, sint32* velocity) {
    if (delta == 0) return 0;

    if (delta > 2048) delta = 2048;
    if (delta < -2048) delta = -2048;

    sint32 out = (delta * (sint32)g_input.mouse_sensitivity_q8) >> 8;

    if (g_input.mouse_acceleration) {
        sint32 mag = delta < 0 ? -delta : delta;
        sint32 factor = 256 + (mag * (sint32)g_input.mouse_acceleration * 16);
        if (factor > 768) factor = 768;
        out = (out * factor) >> 8;
    }

    if (g_input.mouse_smoothing) {
        sint32 s = (sint32)g_input.mouse_smoothing;
        if (s > 3) s = 3;
        out = (out * 2 + *velocity * s) / (2 + s);
        *velocity = out;
    } else {
        *velocity = 0;
    }

    if (out > 1024) out = 1024;
    if (out < -1024) out = -1024;
    return out;
}

static void input_emit_mouse_button(uint32 bit, uint32 buttons,
                                    input_source_t source, uint32 timestamp) {
    input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (buttons & bit) ? INPUT_EVENT_MOUSE_PRESS
                              : INPUT_EVENT_MOUSE_RELEASE;
    ev.source = source;
    ev.timestamp = timestamp;
    ev.data.mouse.x = g_input.mouse.x;
    ev.data.mouse.y = g_input.mouse.y;
    ev.data.mouse.buttons = (mouse_button_t)buttons;
    ev.data.mouse.button_changed = (mouse_button_t)bit;
    input_emit(&ev);
}

static void input_process_mouse_report(const input_raw_event_t* raw) {
    sint32 dx = input_scale_axis(raw->data.mouse.dx,
                                 &g_input.mouse_velocity_x);
    sint32 dy = input_scale_axis(raw->data.mouse.dy,
                                 &g_input.mouse_velocity_y);

    g_input.mouse.x += dx;
    g_input.mouse.y += dy;
    input_clamp_mouse();

    uint32 old_buttons = (uint32)g_input.mouse.buttons &
                         (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT |
                          MOUSE_BUTTON_MIDDLE);
    uint32 new_buttons = raw->data.mouse.buttons &
                         (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT |
                          MOUSE_BUTTON_MIDDLE);
    g_input.mouse.buttons = (mouse_button_t)new_buttons;
    g_input.mouse_source = raw->source;
    g_input.last_source = raw->source;

    if (dx != 0 || dy != 0) {
        input_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = INPUT_EVENT_MOUSE_MOVE;
        ev.source = raw->source;
        ev.timestamp = (uint32)raw->timestamp;
        ev.data.mouse.x = g_input.mouse.x;
        ev.data.mouse.y = g_input.mouse.y;
        ev.data.mouse.dx = dx;
        ev.data.mouse.dy = dy;
        ev.data.mouse.buttons = (mouse_button_t)new_buttons;
        input_emit(&ev);
    }

    uint32 changed = old_buttons ^ new_buttons;
    if (changed & MOUSE_BUTTON_LEFT) {
        input_emit_mouse_button(MOUSE_BUTTON_LEFT, new_buttons,
                                raw->source, (uint32)raw->timestamp);
    }
    if (changed & MOUSE_BUTTON_RIGHT) {
        input_emit_mouse_button(MOUSE_BUTTON_RIGHT, new_buttons,
                                raw->source, (uint32)raw->timestamp);
    }
    if (changed & MOUSE_BUTTON_MIDDLE) {
        input_emit_mouse_button(MOUSE_BUTTON_MIDDLE, new_buttons,
                                raw->source, (uint32)raw->timestamp);
    }

    if (raw->data.mouse.wheel != 0) {
        input_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = INPUT_EVENT_MOUSE_WHEEL;
        ev.source = raw->source;
        ev.timestamp = (uint32)raw->timestamp;
        ev.data.mouse.x = g_input.mouse.x;
        ev.data.mouse.y = g_input.mouse.y;
        ev.data.mouse.buttons = (mouse_button_t)new_buttons;
        ev.data.mouse.wheel_delta = raw->data.mouse.wheel;
        input_emit(&ev);
    }
}

static void input_process_mouse_wheel(const input_raw_event_t* raw) {
    g_input.mouse_source = raw->source;
    g_input.last_source = raw->source;

    input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = INPUT_EVENT_MOUSE_WHEEL;
    ev.source = raw->source;
    ev.timestamp = (uint32)raw->timestamp;
    ev.data.mouse.x = g_input.mouse.x;
    ev.data.mouse.y = g_input.mouse.y;
    ev.data.mouse.buttons = g_input.mouse.buttons;
    ev.data.mouse.wheel_delta = raw->data.wheel_delta;
    input_emit(&ev);
}

// ============================================================================
// Synthetic Public Event Path (compatibility input_post_*)
// ============================================================================

static void input_process_synthetic(const input_raw_event_t* raw) {
    input_event_t ev = raw->data.event;
    ev.timestamp = (uint32)raw->timestamp;
    if (ev.source == INPUT_SOURCE_NONE) {
        ev.source = raw->source;
    }
    g_input.last_source = ev.source;

    switch (ev.type) {
        case INPUT_EVENT_MOUSE_MOVE:
            g_input.mouse.x += ev.data.mouse.dx;
            g_input.mouse.y += ev.data.mouse.dy;
            input_clamp_mouse();
            g_input.mouse.buttons = (mouse_button_t)((uint32)ev.data.mouse.buttons &
                (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT | MOUSE_BUTTON_MIDDLE));
            g_input.mouse_source = ev.source;
            ev.data.mouse.x = g_input.mouse.x;
            ev.data.mouse.y = g_input.mouse.y;
            ev.data.mouse.buttons = g_input.mouse.buttons;
            break;
        case INPUT_EVENT_MOUSE_PRESS:
        case INPUT_EVENT_MOUSE_RELEASE:
            if (ev.data.mouse.button_changed) {
                if (ev.type == INPUT_EVENT_MOUSE_PRESS) {
                    g_input.mouse.buttons = (mouse_button_t)
                        ((uint32)g_input.mouse.buttons |
                         (uint32)ev.data.mouse.button_changed);
                } else {
                    g_input.mouse.buttons = (mouse_button_t)
                        ((uint32)g_input.mouse.buttons &
                         ~(uint32)ev.data.mouse.button_changed);
                }
            } else {
                g_input.mouse.buttons = ev.data.mouse.buttons;
            }
            g_input.mouse.buttons = (mouse_button_t)((uint32)g_input.mouse.buttons &
                (MOUSE_BUTTON_LEFT | MOUSE_BUTTON_RIGHT | MOUSE_BUTTON_MIDDLE));
            g_input.mouse_source = ev.source;
            ev.data.mouse.x = g_input.mouse.x;
            ev.data.mouse.y = g_input.mouse.y;
            ev.data.mouse.buttons = g_input.mouse.buttons;
            break;
        case INPUT_EVENT_MOUSE_WHEEL:
            g_input.mouse_source = ev.source;
            ev.data.mouse.x = g_input.mouse.x;
            ev.data.mouse.y = g_input.mouse.y;
            ev.data.mouse.buttons = g_input.mouse.buttons;
            break;
        case INPUT_EVENT_KEY_PRESS:
        case INPUT_EVENT_KEY_RELEASE: {
            keycode_t kc = ev.data.key.keycode;
            if (kc == KEY_SHIFT) {
                g_input.modifiers.shift = (ev.type == INPUT_EVENT_KEY_PRESS);
            } else if (kc == KEY_CTRL) {
                g_input.modifiers.ctrl = (ev.type == INPUT_EVENT_KEY_PRESS);
            } else if (kc == KEY_ALT) {
                g_input.modifiers.alt = (ev.type == INPUT_EVENT_KEY_PRESS);
            } else if (kc == KEY_CAPSLOCK &&
                       ev.type == INPUT_EVENT_KEY_PRESS) {
                g_input.modifiers.capslock = g_input.modifiers.capslock ? 0u : 1u;
            }
            ev.data.key.shift = g_input.modifiers.shift;
            ev.data.key.ctrl = g_input.modifiers.ctrl;
            ev.data.key.alt = g_input.modifiers.alt;
            ev.data.key.capslock = g_input.modifiers.capslock;
            g_input.keyboard_source = ev.source;
            break;
        }
        default:
            break;
    }

    input_emit(&ev);
}

// ============================================================================
// Main-Loop Pump
// ============================================================================

void input_pump(void) {
    input_tick();

    input_raw_event_t raw;
    uint32 budget = INPUT_RAW_QUEUE_SIZE * 4u;
    uint32 processed = 0;
    while (processed < budget && input_queue_pop(&raw)) {
        processed++;
        switch (raw.type) {
            case INPUT_RAW_KEY_SCANCODE:
                input_process_scancode(&raw);
                break;
            case INPUT_RAW_MOUSE_REPORT:
                input_process_mouse_report(&raw);
                break;
            case INPUT_RAW_MOUSE_WHEEL:
                input_process_mouse_wheel(&raw);
                break;
            case INPUT_RAW_EVENT:
                input_process_synthetic(&raw);
                break;
            default:
                break;
        }
    }
}

// ============================================================================
// Compatibility Posting Functions (enqueue only; pump dispatches)
// ============================================================================

void input_post_event(const input_event_t* event) {
    if (!event) return;
    input_source_t source = event->source != INPUT_SOURCE_NONE ?
                            event->source : INPUT_SOURCE_SYNTHETIC;
    (void)input_queue_enqueue_event(source, event);
}

void input_post_mouse_move(sint32 dx, sint32 dy) {
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_SYNTHETIC, dx, dy,
                                    (uint32)g_input.mouse.buttons, 0);
}

void input_post_mouse_button(mouse_button_t button, uint8 pressed) {
    uint32 buttons = (uint32)g_input.mouse.buttons;
    if (pressed) {
        buttons |= (uint32)button;
    } else {
        buttons &= ~(uint32)button;
    }
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_SYNTHETIC, 0, 0, buttons, 0);
}

void input_post_mouse_wheel(sint32 delta) {
    (void)input_queue_enqueue_wheel(INPUT_SOURCE_SYNTHETIC, delta);
}

void input_post_key(keycode_t keycode, uint8 pressed, char character) {
    input_event_t event;
    memset(&event, 0, sizeof(event));
    event.type = pressed ? INPUT_EVENT_KEY_PRESS : INPUT_EVENT_KEY_RELEASE;
    event.source = INPUT_SOURCE_SYNTHETIC;
    event.timestamp = g_input.tick_count;
    event.data.key.keycode = keycode;
    event.data.key.character = character;
    event.data.key.shift = g_input.modifiers.shift;
    event.data.key.ctrl = g_input.modifiers.ctrl;
    event.data.key.alt = g_input.modifiers.alt;
    event.data.key.capslock = g_input.modifiers.capslock;
    input_post_event(&event);
}

// ============================================================================
// Event Consumption
// ============================================================================

uint8 input_poll_event(input_event_t* out_event) {
    if (!out_event) return 0;

    input_queue_t* q = &g_input.queue;
    if (q->count == 0) return 0;

    *out_event = q->events[q->head];
    q->head = (q->head + 1u) % INPUT_QUEUE_SIZE;
    q->count--;
    return 1;
}

uint8 input_has_events(void) {
    return g_input.queue.count > 0;
}

void input_flush_events(void) {
    g_input.queue.head = 0;
    g_input.queue.tail = 0;
    g_input.queue.count = 0;
}

// ============================================================================
// Listeners
// ============================================================================

int input_add_listener(const char* name, input_listener_fn callback,
                       void* user_data, uint8 priority) {
    if (g_input.listener_count >= MAX_LISTENERS) {
        return -1;
    }
    if (!name || !callback) {
        return -1;
    }

    uint32 insert_at = g_input.listener_count;
    for (uint32 i = 0; i < g_input.listener_count; i++) {
        if (priority > g_input.listeners[i].priority) {
            insert_at = i;
            break;
        }
    }

    for (uint32 i = g_input.listener_count; i > insert_at; i--) {
        g_input.listeners[i] = g_input.listeners[i - 1];
    }

    input_listener_t* listener = &g_input.listeners[insert_at];
    strncpy(listener->name, name, INPUT_LISTENER_NAME_LEN - 1);
    listener->name[INPUT_LISTENER_NAME_LEN - 1] = '\0';
    listener->callback = callback;
    listener->user_data = user_data;
    listener->active = 1;
    listener->priority = priority;

    g_input.listener_count++;
    return (int)insert_at;
}

void input_remove_listener(const char* name) {
    if (!name) return;

    for (uint32 i = 0; i < g_input.listener_count; i++) {
        if (strncmp(g_input.listeners[i].name, name,
                    INPUT_LISTENER_NAME_LEN) == 0) {
            for (uint32 j = i; j < g_input.listener_count - 1; j++) {
                g_input.listeners[j] = g_input.listeners[j + 1];
            }
            g_input.listener_count--;
            return;
        }
    }
}

// ============================================================================
// State Queries
// ============================================================================

const mouse_state_t* input_get_mouse_state(void) {
    return &g_input.mouse;
}

const input_modifiers_t* input_get_modifiers(void) {
    return &g_input.modifiers;
}

sint32 input_get_mouse_x(void) {
    return g_input.mouse.x;
}

sint32 input_get_mouse_y(void) {
    return g_input.mouse.y;
}

mouse_button_t input_get_mouse_buttons(void) {
    return g_input.mouse.buttons;
}

uint8 input_mouse_button_down(mouse_button_t button) {
    return (g_input.mouse.buttons & button) != 0;
}

input_source_t input_get_mouse_source(void) {
    return g_input.mouse_source;
}

input_source_t input_get_last_source(void) {
    return g_input.last_source;
}

void input_get_queue_stats(input_queue_stats_t* out_stats) {
    input_queue_get_stats(out_stats);
}

uint32 input_get_last_key_code(void) {
    return g_input.last_key_code;
}

void input_get_stats(gfx_input_stats_t* out_stats) {
    if (!out_stats) {
        return;
    }
    memset(out_stats, 0, sizeof(*out_stats));
    input_queue_stats_t q;
    input_queue_get_stats(&q);
    out_stats->queue_capacity = q.capacity;
    out_stats->queue_depth = q.depth;
    out_stats->queue_high_water = q.max_depth;
    out_stats->queue_pushed = q.pushed;
    out_stats->queue_popped = q.popped;
    out_stats->queue_overflow = q.overflow;
    out_stats->queue_dropped = q.dropped;
    out_stats->queue_coalesced = q.coalesced;
    out_stats->active_source = g_input.last_source;
    out_stats->pointer_x = g_input.mouse.x;
    out_stats->pointer_y = g_input.mouse.y;
    out_stats->pointer_buttons = (uint32)g_input.mouse.buttons;
    out_stats->pointer_visible = g_input.mouse.visible;
    out_stats->last_key_code = g_input.last_key_code;
    gfx_pointer_stats_t p;
    gfx_pointer_get_stats(&p);
    out_stats->pointer_state = p.state;
    out_stats->pointer_hover_target = p.hover_target;
    out_stats->pointer_capture_target = p.capture_target;
    out_stats->pointer_moves = p.moves;
    out_stats->pointer_presses = p.presses;
    out_stats->pointer_drags = p.drags;
    out_stats->pointer_clicks = p.clicks;
}

// ============================================================================
// Mouse Control
// ============================================================================

void input_set_mouse_position(sint32 x, sint32 y) {
    g_input.mouse.x = x;
    g_input.mouse.y = y;
    input_clamp_mouse();
}

void input_set_mouse_visible(uint8 visible) {
    g_input.mouse.visible = visible;
}

void input_confine_mouse(sint32 x, sint32 y, sint32 w, sint32 h) {
    g_input.mouse.confined = 1;
    g_input.mouse.confine_x = x;
    g_input.mouse.confine_y = y;
    g_input.mouse.confine_w = w;
    g_input.mouse.confine_h = h;
    input_clamp_mouse();
}

void input_unconfine_mouse(void) {
    g_input.mouse.confined = 0;
    input_clamp_mouse();
}

// ============================================================================
// Settings
// ============================================================================

void input_set_mouse_sensitivity(uint8 level) {
    if (level < 1) level = 1;
    if (level > 10) level = 10;
    g_input.mouse_sensitivity = level;
    /* Level 5 maps to 1.0x (256); range 0.2x..2.0x. */
    g_input.mouse_sensitivity_q8 = (uint16)(((uint32)level * 256u + 2u) / 5u);
}

void input_set_mouse_acceleration(uint8 level) {
    if (level <= 3) {
        g_input.mouse_acceleration = level;
    }
}

void input_set_mouse_smoothing(uint8 level) {
    if (level <= 3) {
        g_input.mouse_smoothing = level;
    }
}

// ============================================================================
// Tick Update (main-loop pump only)
// ============================================================================

void input_tick(void) {
    uint32 now = (uint32)g_timer_ticks;
    if (!g_input.tick_synced) {
        g_input.tick_synced = 1;
        g_input.last_timer_tick = now;
        return;
    }
    uint32 delta = now - g_input.last_timer_tick;
    if (delta != 0) {
        g_input.last_timer_tick = now;
        g_input.tick_count += delta;
    }
}

// ============================================================================
// Offscreen Selftest
// ============================================================================

#define INPUT_TEST_MAX_EVENTS 64

static input_event_t g_input_test_events[INPUT_TEST_MAX_EVENTS];
static uint32 g_input_test_event_count;

static void input_test_listener(const input_event_t* event, void* user_data) {
    (void)user_data;
    if (g_input_test_event_count < INPUT_TEST_MAX_EVENTS) {
        g_input_test_events[g_input_test_event_count++] = *event;
    }
}

static int input_test_fail(const char* reason) {
    debug_print("INPUT: selftest FAIL ");
    debug_print(reason);
    debug_print("\n");
    return -1;
}

int input_selftest(void) {
    input_queue_init();
    input_raw_event_t raw;

    /* 1. Ring wraparound and payload/source ordering. */
    for (uint32 i = 0; i < INPUT_RAW_QUEUE_SIZE * 2u + 37u; i++) {
        input_source_t src = (i & 1u) ? INPUT_SOURCE_PS2 : INPUT_SOURCE_XHCI;
        sint32 sc = (sint32)(i % 128u);
        if (!input_queue_enqueue_key(src, sc)) {
            return input_test_fail("wrap-push");
        }
        if (!input_queue_pop(&raw)) {
            return input_test_fail("wrap-pop");
        }
        if (raw.type != INPUT_RAW_KEY_SCANCODE || raw.source != src ||
            raw.data.scancode != sc) {
            return input_test_fail("wrap-order");
        }
    }
    if (input_queue_depth() != 0) {
        return input_test_fail("wrap-depth");
    }

    /* 2. Multi-event ordering across types and sources. */
    input_queue_init();
    for (uint32 i = 0; i < 16u; i++) {
        input_source_t src = (i & 1u) ? INPUT_SOURCE_PS2 : INPUT_SOURCE_XHCI;
        uint8 ok;
        if (i & 1u) {
            ok = input_queue_enqueue_mouse(src, (sint32)i, -(sint32)i,
                                            i & 7u, 0);
        } else {
            ok = input_queue_enqueue_key(src, (sint32)i);
        }
        if (!ok) return input_test_fail("order-push");
    }
    for (uint32 i = 0; i < 16u; i++) {
        input_source_t src = (i & 1u) ? INPUT_SOURCE_PS2 : INPUT_SOURCE_XHCI;
        if (!input_queue_pop(&raw)) return input_test_fail("order-pop");
        if (raw.source != src) return input_test_fail("order-source");
        if (i & 1u) {
            if (raw.type != INPUT_RAW_MOUSE_REPORT ||
                raw.data.mouse.dx != (sint32)i ||
                raw.data.mouse.dy != -(sint32)i) {
                return input_test_fail("order-mouse");
            }
        } else {
            if (raw.type != INPUT_RAW_KEY_SCANCODE ||
                raw.data.scancode != (sint32)i) {
                return input_test_fail("order-key");
            }
        }
    }

    /* 3. Overflow accounting and safe refusal (no corruption). */
    input_queue_init();
    for (uint32 i = 0; i < INPUT_RAW_QUEUE_SIZE; i++) {
        if (!input_queue_enqueue_key(INPUT_SOURCE_PS2, (sint32)i)) {
            return input_test_fail("overflow-fill");
        }
    }
    if (input_queue_enqueue_key(INPUT_SOURCE_PS2, 999)) {
        return input_test_fail("overflow-accepted");
    }
    input_queue_stats_t stats;
    input_queue_get_stats(&stats);
    if (stats.overflow != 1 || stats.dropped != 1 ||
        stats.coalesced != 0 || stats.depth != INPUT_RAW_QUEUE_SIZE) {
        return input_test_fail("overflow-stats");
    }
    if (!input_queue_pop(&raw) || raw.data.scancode != 0) {
        return input_test_fail("overflow-pop");
    }
    if (!input_queue_enqueue_key(INPUT_SOURCE_PS2, 1234)) {
        return input_test_fail("overflow-refill");
    }
    input_queue_get_stats(&stats);
    if (stats.depth != INPUT_RAW_QUEUE_SIZE || stats.overflow != 1) {
        return input_test_fail("overflow-refill-stats");
    }

    /* 4. Mouse-move coalescing is allowed only while overflowing. */
    input_queue_init();
    for (uint32 i = 0; i < INPUT_RAW_QUEUE_SIZE - 1u; i++) {
        if (!input_queue_enqueue_key(INPUT_SOURCE_PS2, (sint32)i)) {
            return input_test_fail("coalesce-fill");
        }
    }
    if (!input_queue_enqueue_mouse(INPUT_SOURCE_XHCI, 5, 6, 1, 0)) {
        return input_test_fail("coalesce-seed");
    }
    if (!input_queue_enqueue_mouse(INPUT_SOURCE_XHCI, 7, 8, 1, 0)) {
        return input_test_fail("coalesce-push");
    }
    input_queue_get_stats(&stats);
    if (stats.overflow != 1 || stats.coalesced != 1 || stats.dropped != 0) {
        return input_test_fail("coalesce-stats");
    }
    for (uint32 i = 0; i < INPUT_RAW_QUEUE_SIZE; i++) {
        if (!input_queue_pop(&raw)) return input_test_fail("coalesce-pop");
        if (i == INPUT_RAW_QUEUE_SIZE - 1u) {
            if (raw.type != INPUT_RAW_MOUSE_REPORT ||
                raw.data.mouse.dx != 12 || raw.data.mouse.dy != 14) {
                return input_test_fail("coalesce-payload");
            }
        }
    }

    /* 5. Keyboard translation: keycode, character, modifiers, releases. */
    input_reset_state();
    g_input.log_enabled = 0;
    if (input_add_listener("input-selftest", input_test_listener, NULL, 100) < 0) {
        return input_test_fail("listener");
    }

    g_input_test_event_count = 0;
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0x2A); /* shift down */
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0x1E); /* a down */
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0x9E); /* a up */
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0xAA); /* shift up */
    input_pump();
    if (g_input_test_event_count != 4u) {
        return input_test_fail("key-count");
    }
    if (g_input_test_events[0].type != INPUT_EVENT_KEY_PRESS ||
        g_input_test_events[0].data.key.keycode != KEY_SHIFT ||
        !g_input_test_events[0].data.key.shift) {
        return input_test_fail("key-shift-down");
    }
    if (g_input_test_events[1].type != INPUT_EVENT_KEY_PRESS ||
        g_input_test_events[1].source != INPUT_SOURCE_PS2 ||
        g_input_test_events[1].data.key.keycode != (keycode_t)0x1E ||
        g_input_test_events[1].data.key.character != 'A' ||
        !g_input_test_events[1].data.key.shift) {
        return input_test_fail("key-char-shift");
    }
    if (g_input_test_events[2].type != INPUT_EVENT_KEY_RELEASE ||
        g_input_test_events[2].data.key.keycode != (keycode_t)0x1E) {
        return input_test_fail("key-release");
    }
    if (g_input_test_events[3].type != INPUT_EVENT_KEY_RELEASE ||
        g_input_test_events[3].data.key.keycode != KEY_SHIFT ||
        g_input_test_events[3].data.key.shift ||
        g_input.modifiers.shift) {
        return input_test_fail("key-shift-up");
    }

    /* Caps Lock toggles and translates letters without Shift. */
    g_input_test_event_count = 0;
    (void)input_queue_enqueue_key(INPUT_SOURCE_XHCI, 0x3A); /* caps down */
    (void)input_queue_enqueue_key(INPUT_SOURCE_XHCI, 0x30); /* b down */
    (void)input_queue_enqueue_key(INPUT_SOURCE_XHCI, 0xB0); /* b up */
    (void)input_queue_enqueue_key(INPUT_SOURCE_XHCI, 0xBA); /* caps up */
    input_pump();
    if (g_input_test_event_count != 4u ||
        g_input_test_events[1].type != INPUT_EVENT_KEY_PRESS ||
        g_input_test_events[1].source != INPUT_SOURCE_XHCI ||
        g_input_test_events[1].data.key.character != 'B' ||
        !g_input_test_events[1].data.key.capslock ||
        !g_input.modifiers.capslock) {
        return input_test_fail("key-capslock");
    }

    /* Ctrl and Alt modifier state transitions. */
    g_input_test_event_count = 0;
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0x1D); /* ctrl down */
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0x38); /* alt down */
    input_pump();
    if (g_input_test_event_count != 2u ||
        !g_input.modifiers.ctrl || !g_input.modifiers.alt ||
        !g_input_test_events[0].data.key.ctrl ||
        !g_input_test_events[1].data.key.alt) {
        return input_test_fail("mod-ctrl-alt");
    }
    g_input_test_event_count = 0;
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0xB8); /* alt up */
    (void)input_queue_enqueue_key(INPUT_SOURCE_PS2, 0x9D); /* ctrl up */
    input_pump();
    if (g_input_test_event_count != 2u ||
        g_input.modifiers.ctrl || g_input.modifiers.alt) {
        return input_test_fail("mod-release");
    }

    /* 6. Button transitions and wheel ordering. */
    g_input_test_event_count = 0;
    g_input.mouse.x = g_input.display_w / 2;
    g_input.mouse.y = g_input.display_h / 2;
    g_input.mouse.buttons = MOUSE_BUTTON_NONE;
    g_input.mouse.confined = 0;
    g_input.mouse_velocity_x = 0;
    g_input.mouse_velocity_y = 0;
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_PS2, -20, -10, 0, 0);
    input_pump();
    if (g_input_test_event_count != 1u ||
        g_input_test_events[0].type != INPUT_EVENT_MOUSE_MOVE ||
        g_input_test_events[0].data.mouse.x != g_input.display_w / 2 - 20 ||
        g_input_test_events[0].data.mouse.y != g_input.display_h / 2 - 10) {
        return input_test_fail("mouse-move");
    }

    g_input_test_event_count = 0;
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_PS2, 0, 0,
                                    MOUSE_BUTTON_LEFT, 0);
    input_pump();
    if (g_input_test_event_count != 1u ||
        g_input_test_events[0].type != INPUT_EVENT_MOUSE_PRESS ||
        g_input_test_events[0].data.mouse.button_changed != MOUSE_BUTTON_LEFT ||
        g_input.mouse.buttons != MOUSE_BUTTON_LEFT) {
        return input_test_fail("mouse-press");
    }

    g_input_test_event_count = 0;
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_PS2, 0, 0, 0, 0);
    input_pump();
    if (g_input_test_event_count != 1u ||
        g_input_test_events[0].type != INPUT_EVENT_MOUSE_RELEASE ||
        g_input_test_events[0].data.mouse.button_changed != MOUSE_BUTTON_LEFT ||
        g_input.mouse.buttons != MOUSE_BUTTON_NONE) {
        return input_test_fail("mouse-release");
    }

    g_input_test_event_count = 0;
    (void)input_queue_enqueue_wheel(INPUT_SOURCE_XHCI, 1);
    input_pump();
    if (g_input_test_event_count != 1u ||
        g_input_test_events[0].type != INPUT_EVENT_MOUSE_WHEEL ||
        g_input_test_events[0].data.mouse.wheel_delta != 1 ||
        g_input.mouse_source != INPUT_SOURCE_XHCI) {
        return input_test_fail("mouse-wheel");
    }

    /* 7. Native-coordinate clamping at all corners. */
    g_input.mouse.x = g_input.display_w / 2;
    g_input.mouse.y = g_input.display_h / 2;
    g_input.mouse.buttons = MOUSE_BUTTON_NONE;
    g_input_test_event_count = 0;
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_PS2, -100000, -100000, 0, 0);
    input_pump();
    if (g_input.mouse.x != 0 || g_input.mouse.y != 0) {
        return input_test_fail("clamp-min");
    }
    g_input.mouse.x = g_input.display_w - 8;
    g_input.mouse.y = g_input.display_h - 8;
    (void)input_queue_enqueue_mouse(INPUT_SOURCE_PS2, 100000, 100000, 0, 0);
    input_pump();
    if (g_input.mouse.x != g_input.display_w - 1 ||
        g_input.mouse.y != g_input.display_h - 1) {
        return input_test_fail("clamp-max");
    }

    input_remove_listener("input-selftest");
    input_manager_init();
    debug_print("INPUT: selftest PASS\n");
    return 0;
}
