#ifndef GRAPHICS_H
#define GRAPHICS_H

#include "types.h"
#include "gfx.h"

// Color definitions mapped to the standard VGA 256-color palette.
#define COLOR_BLACK         0x00
#define COLOR_BLUE          0x01
#define COLOR_GREEN         0x02
#define COLOR_CYAN          0x03
#define COLOR_RED           0x04
#define COLOR_MAGENTA       0x05
#define COLOR_BROWN         0x06
#define COLOR_LIGHT_GRAY    0x07
#define COLOR_DARK_GRAY     0x08
#define COLOR_LIGHT_BLUE    0x09
#define COLOR_LIGHT_GREEN   0x0A
#define COLOR_LIGHT_CYAN    0x0B
#define COLOR_LIGHT_RED     0x0C
#define COLOR_LIGHT_MAGENTA 0x0D
#define COLOR_YELLOW        0x0E
#define COLOR_WHITE         0x0F

void graphics_init(void);
uint8 graphics_is_initialized(void);
void graphics_present(void);

// Linear framebuffer backend (Multiboot2 / UEFI GOP)
// Framebuffer physical addresses are 64-bit (may sit above 4 GiB).
void graphics_init_framebuffer(uint64 addr, uint32 pitch, uint32 width, uint32 height, uint32 bpp);
void graphics_init_framebuffer_ex(uint64 addr, uint32 pitch, uint32 width, uint32 height, uint32 bpp,
                                  uint32 red_pos, uint32 green_pos, uint32 blue_pos);
uint8 graphics_is_framebuffer(void);
uint64 graphics_fb_get_base(void);
uint64 graphics_fb_get_size(void);
uint32 graphics_fb_get_width(void);
uint32 graphics_fb_get_height(void);
uint32 graphics_fb_get_pitch(void);
uint32 graphics_fb_get_bpp(void);
uint32 graphics_fb_get_red_pos(void);
uint32 graphics_fb_get_green_pos(void);
uint32 graphics_fb_get_blue_pos(void);
void graphics_draw_text_fb_direct(uint32 x, uint32 y, const char* text,
                                  uint8 r, uint8 gr, uint8 b, uint32 scale);

// Low-level pixel primitives
void draw_pixel(sint32 x, sint32 y, uint8 color);
void draw_line(sint32 x0, sint32 y0, sint32 x1, sint32 y1, uint8 color);

// Drawing primitives
void draw_rect(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color);
void draw_filled_rect(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color);
void draw_text(uint32 x, uint32 y, const char* text, uint8 color);
void draw_text_scaled(uint32 x, uint32 y, const char* text, uint8 color, uint32 scale);
void draw_char(uint32 x, uint32 y, char ch, uint8 color);
/* Compatibility no-op: cursor is rendered only as a compositor overlay. */
void draw_cursor(uint32 x, uint32 y, uint8 visible);

void draw_text_with_bg(uint32 x, uint32 y, const char* text, uint8 fg_color, uint8 bg_color);
void draw_char_with_bg(uint32 x, uint32 y, char ch, uint8 fg_color, uint8 bg_color);
void draw_shadow_box(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color);
void draw_progress_bar(uint32 x, uint32 y, uint32 w, uint32 percent, uint8 color);

// Screen operations
void graphics_clear_screen(uint8 color);
void graphics_clear_region(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color);

// Retained-layer drawing target: legacy draw_* calls use screen coordinates
// translated by (origin_x, origin_y) into the given tracked surface.  Passing
// NULL restores the native display backbuffer.
void graphics_set_target(gfx_surface_t* surface, sint32 origin_x, sint32 origin_y);
void graphics_reset_target(void);
gfx_surface_t* graphics_get_target(void);

#endif
