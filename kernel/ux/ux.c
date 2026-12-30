#include "ux.h"
#include "graphics.h"
#include "boot_animation.h"
#include "desktop.h"
#include "string.h"

static ux_state_t g_ux_state;
static uint8 g_ux_paused;
static uint32 g_ux_pause_generation;

void ux_init(void) {
    memset(&g_ux_state, 0, sizeof(ux_state_t));
    g_ux_state.boot_complete = 0;
    g_ux_state.silent_mode = 0;
    g_ux_paused = 0;
    g_ux_pause_generation = 0;
    // Skip legacy VGA setup when the framebuffer backend is already active (UEFI path)
    if (!graphics_is_initialized()) {
        graphics_init();
    }
}

void ux_show_boot_screen(void) {
    boot_animation_play();
}

void ux_finish_boot(void) {
    g_ux_state.boot_complete = 1;
    g_ux_state.silent_mode = 1;
}

void ux_set_silent_mode(uint8 enabled) {
    g_ux_state.silent_mode = enabled;
}

uint8 ux_is_silent(void) {
    return g_ux_state.silent_mode;
}

void ux_handle_hotkey(char key) {
    if (!g_ux_state.boot_complete) {
        return;
    }

    // Alt+Q toggles the global pause overlay.  This may run in keyboard IRQ
    // context, so only state is updated; the desktop overlays it in the main
    // loop through retained scene nodes.
    if (key == 'q' || key == 'Q') {
        g_ux_paused = g_ux_paused ? 0u : 1u;
        g_ux_pause_generation++;
        if (g_ux_pause_generation == 0) {
            g_ux_pause_generation = 1;
        }
        desktop_set_dirty();
    }
}

uint8 ux_is_paused(void) {
    return g_ux_paused;
}

uint32 ux_pause_generation(void) {
    return g_ux_pause_generation;
}
