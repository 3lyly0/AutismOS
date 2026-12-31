#include "gfx_widget.h"
#include "string.h"

void gfx_event_init(gfx_event_t* event, uint32 type) {
    if (!event) {
        return;
    }
    memset(event, 0, sizeof(*event));
    event->type = type;
}

void gfx_event_init_pointer(gfx_event_t* event, uint32 type,
                            sint32 x, sint32 y, uint32 buttons,
                            sint32 wheel_delta) {
    if (!event) {
        return;
    }
    memset(event, 0, sizeof(*event));
    event->type = type;
    event->data.pointer.x = x;
    event->data.pointer.y = y;
    event->data.pointer.buttons = buttons;
    event->data.pointer.wheel_delta = wheel_delta;
}

void gfx_event_init_key(gfx_event_t* event, uint32 type, uint32 keycode,
                        uint32 modifiers, char character) {
    if (!event) {
        return;
    }
    memset(event, 0, sizeof(*event));
    event->type = type;
    event->data.key.keycode = keycode;
    event->data.key.modifiers = modifiers;
    event->data.key.character = character;
}
