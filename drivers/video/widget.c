#include "widget.h"
#include "string.h"

/*
 * Legacy widget API compile shim.
 *
 * Phase 5.5 moved live UI drawing to gfx_widget.c.  The old widget_* entry
 * points are kept only so legacy callers still compile; they update plain
 * state and never draw, allocate, or touch the framebuffer.
 */

static void shim_widget_init(widget_t* w, widget_type_t type) {
    if (!w) {
        return;
    }
    memset(w, 0, sizeof(*w));
    w->type = type;
    w->visible = 1;
    w->enabled = 1;
    w->needs_redraw = 1;
    w->state = WIDGET_STATE_NORMAL;
}

void widget_init(widget_t* w, widget_type_t type, const widget_class_t* vtable) {
    shim_widget_init(w, type);
    if (w) {
        w->vtable = vtable;
    }
}

void widget_set_position(widget_t* w, sint32 x, sint32 y) {
    if (!w) return;
    w->x = x;
    w->y = y;
    w->needs_redraw = 1;
}

void widget_set_size(widget_t* w, uint32 width, uint32 height) {
    if (!w) return;
    w->width = width;
    w->height = height;
    w->needs_redraw = 1;
}

void widget_set_colors(widget_t* w, uint8 bg, uint8 fg, uint8 border) {
    if (!w) return;
    w->bg_color = bg;
    w->fg_color = fg;
    w->border_color = border;
    w->needs_redraw = 1;
}

void widget_set_visible(widget_t* w, uint8 visible) {
    if (!w) return;
    w->visible = visible ? 1 : 0;
    w->needs_redraw = 1;
}

void widget_set_enabled(widget_t* w, uint8 enabled) {
    if (!w) return;
    w->enabled = enabled ? 1 : 0;
    w->state = w->enabled ? WIDGET_STATE_NORMAL : WIDGET_STATE_DISABLED;
    w->needs_redraw = 1;
}

void widget_add_child(widget_t* parent, widget_t* child) {
    if (!parent || !child) return;
    child->parent = parent;
}

void widget_remove_child(widget_t* parent, widget_t* child) {
    if (!parent || !child) return;
    if (child->parent == parent) {
        child->parent = NULL;
    }
}

void widget_draw(widget_t* w) {
    if (!w) return;
    /* Inert compatibility shim: no legacy draw callbacks are invoked. */
    w->needs_redraw = 0;
}

void widget_handle_event(widget_t* w, const input_event_t* event) {
    (void)w;
    (void)event;
}

void widget_destroy(widget_t* w) {
    (void)w;
}

uint8 widget_contains_point(widget_t* w, sint32 x, sint32 y) {
    if (!w) return 0;
    return x >= w->x && x < (sint32)(w->x + w->width) &&
           y >= w->y && y < (sint32)(w->y + w->height);
}

widget_t* widget_find_at(widget_t* root, sint32 x, sint32 y) {
    if (!root || !widget_contains_point(root, x, y)) return NULL;
    return root;
}

void label_init(label_t* label, const char* text) {
    if (!label) return;
    shim_widget_init(&label->base, WIDGET_LABEL);
    label->text = text;
    label->halign = ALIGN_LEFT;
    label->valign = ALIGN_MIDDLE;
}

void label_set_text(label_t* label, const char* text) {
    if (label) {
        label->text = text;
        label->base.needs_redraw = 1;
    }
}

void button_init(button_t* btn, const char* text) {
    if (!btn) return;
    shim_widget_init(&btn->base, WIDGET_BUTTON);
    btn->text = text;
    btn->pressed = 0;
}

void button_set_click_handler(button_t* btn, button_click_fn handler,
                              void* user_data) {
    if (!btn) return;
    btn->on_click = handler;
    btn->click_data = user_data;
}

void panel_init(panel_t* panel) {
    if (!panel) return;
    shim_widget_init(&panel->base, WIDGET_PANEL);
    panel->draw_border = 1;
    panel->fill_background = 1;
}

void panel_set_title(panel_t* panel, const char* title) {
    if (panel) {
        panel->title = title;
        panel->base.needs_redraw = 1;
    }
}

void textbox_widget_init(textbox_widget_t* tb) {
    if (!tb) return;
    shim_widget_init(&tb->base, WIDGET_TEXTBOX);
    tb->cursor_pos = 0;
    tb->cursor_visible = 1;
    tb->blink_ticks = 0;
    tb->password_mode = 0;
    tb->readonly = 0;
}

void textbox_widget_set_text(textbox_widget_t* tb, const char* text) {
    if (!tb) return;
    tb->buffer[0] = '\0';
    tb->cursor_pos = 0;
    if (!text) return;
    size_t n = strlen(text);
    if (n >= WIDGET_TEXTBOX_MAX_LEN) {
        n = WIDGET_TEXTBOX_MAX_LEN - 1u;
    }
    memcpy(tb->buffer, text, n);
    tb->buffer[n] = '\0';
    tb->cursor_pos = (uint32)n;
}

const char* textbox_widget_get_text(textbox_widget_t* tb) {
    return tb ? tb->buffer : NULL;
}

void textbox_widget_set_password_mode(textbox_widget_t* tb, uint8 enabled) {
    if (tb) tb->password_mode = enabled ? 1 : 0;
}

void textbox_widget_set_readonly(textbox_widget_t* tb, uint8 readonly) {
    if (tb) tb->readonly = readonly ? 1 : 0;
}

void checkbox_init(checkbox_t* cb, const char* label) {
    if (!cb) return;
    shim_widget_init(&cb->base, WIDGET_CHECKBOX);
    cb->label = label;
    cb->checked = 0;
}

void checkbox_set_checked(checkbox_t* cb, uint8 checked) {
    if (!cb) return;
    cb->checked = checked ? 1 : 0;
    cb->base.needs_redraw = 1;
}

uint8 checkbox_is_checked(checkbox_t* cb) {
    return cb ? cb->checked : 0;
}

void progress_init(progress_t* prog) {
    if (!prog) return;
    shim_widget_init(&prog->base, WIDGET_PROGRESS);
    prog->value = 0;
    prog->max_value = 100;
    prog->show_percent = 1;
}

void progress_set_value(progress_t* prog, uint32 value) {
    if (!prog) return;
    if (prog->max_value != 0 && value > prog->max_value) {
        value = prog->max_value;
    }
    prog->value = value;
    prog->base.needs_redraw = 1;
}

void progress_set_max(progress_t* prog, uint32 max_value) {
    if (!prog) return;
    prog->max_value = max_value;
    if (prog->value > max_value) {
        prog->value = max_value;
    }
    prog->base.needs_redraw = 1;
}

void progress_set_show_percent(progress_t* prog, uint8 show) {
    if (!prog) return;
    prog->show_percent = show ? 1 : 0;
    prog->base.needs_redraw = 1;
}

void slider_init(slider_t* slider, sint32 min, sint32 max) {
    if (!slider) return;
    shim_widget_init(&slider->base, WIDGET_SLIDER);
    slider->min_value = min;
    slider->max_value = max;
    slider->value = min;
    slider->handle_size = 8;
}

void slider_set_value(slider_t* slider, sint32 value) {
    if (!slider) return;
    if (value < slider->min_value) value = slider->min_value;
    if (value > slider->max_value) value = slider->max_value;
    if (slider->value != value) {
        slider->value = value;
        slider->base.needs_redraw = 1;
        if (slider->on_change) {
            slider->on_change(&slider->base, value);
        }
    }
}

sint32 slider_get_value(slider_t* slider) {
    return slider ? slider->value : 0;
}
