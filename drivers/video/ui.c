#include "ui.h"
#include "string.h"

/*
 * Legacy textbox/focus UI compile shim.
 *
 * All rendering in Phase 5 goes through gfx_widget.c; these functions keep
 * focus/textbox state only and never draw or touch the framebuffer.
 */

static focus_state_t g_focus_state = {FOCUS_NONE, NULL, 0};
static uint32 g_caret_blink_ticks = 0;
#define CARET_BLINK_RATE 25

void ui_init(void) {
    g_focus_state.type = FOCUS_NONE;
    g_focus_state.element = NULL;
    g_focus_state.caret_visible = 1;
    g_caret_blink_ticks = 0;
}

void textbox_init(textbox_t* box, uint32 x, uint32 y, uint32 w, uint32 h) {
    if (!box) return;
    box->x = x;
    box->y = y;
    box->w = w;
    box->h = h;
    box->cursor_pos = 0;
    box->focused = 0;
    box->border_color = 0;
    box->text_color = 0;
    memset(box->buffer, 0, TEXTBOX_MAX_LEN);
}

void textbox_render(textbox_t* box) {
    /* Inert: legacy textbox drawing is retired. */
    (void)box;
}

void textbox_handle_char(textbox_t* box, char ch) {
    if (!box || !box->focused) return;
    if (ch < 32 || ch > 126) return;
    if (box->cursor_pos >= TEXTBOX_MAX_LEN - 1u) return;
    box->buffer[box->cursor_pos] = ch;
    box->cursor_pos++;
    box->buffer[box->cursor_pos] = '\0';
}

void textbox_handle_backspace(textbox_t* box) {
    if (!box || !box->focused) return;
    if (box->cursor_pos > 0) {
        box->cursor_pos--;
        box->buffer[box->cursor_pos] = '\0';
    }
}

void textbox_clear(textbox_t* box) {
    if (!box) return;
    memset(box->buffer, 0, TEXTBOX_MAX_LEN);
    box->cursor_pos = 0;
}

const char* textbox_get_text(textbox_t* box) {
    return box ? box->buffer : NULL;
}

void textbox_set_text(textbox_t* box, const char* text) {
    if (!box) return;
    memset(box->buffer, 0, TEXTBOX_MAX_LEN);
    box->cursor_pos = 0;
    if (!text) return;
    while (*text && box->cursor_pos < TEXTBOX_MAX_LEN - 1u) {
        box->buffer[box->cursor_pos++] = *text++;
    }
    box->buffer[box->cursor_pos] = '\0';
}

void ui_set_focus(focus_type_t type, void* element) {
    if (g_focus_state.type == FOCUS_TEXTBOX && g_focus_state.element) {
        textbox_t* prev = (textbox_t*)g_focus_state.element;
        prev->focused = 0;
    }
    g_focus_state.type = type;
    g_focus_state.element = element;
    if (type == FOCUS_TEXTBOX && element) {
        textbox_t* box = (textbox_t*)element;
        box->focused = 1;
    }
}

void* ui_get_focused_element(void) {
    return g_focus_state.element;
}

focus_type_t ui_get_focus_type(void) {
    return g_focus_state.type;
}

void ui_update_caret_blink(void) {
    g_caret_blink_ticks++;
    if (g_caret_blink_ticks >= CARET_BLINK_RATE) {
        g_caret_blink_ticks = 0;
        g_focus_state.caret_visible = g_focus_state.caret_visible ? 0 : 1;
    }
}

void ui_render_caret(void) {
    /* Inert: Phase 5 focus/caret drawing lives in the widget toolkit. */
}
