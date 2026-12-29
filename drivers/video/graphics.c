#include "graphics.h"
#include "video.h"
#include "types.h"
#include "string.h"
#include "io_ports.h"

#define VGA_MEMORY ((volatile uint8*)0xA0000)
#define FRAMEBUFFER_SIZE (SCREEN_WIDTH * SCREEN_HEIGHT)
#define FONT_WIDTH 5
#define FONT_HEIGHT 7
#define FONT_SPACING 1
#define TITLE_BAR_HEIGHT 18

static uint8 g_backbuffer[FRAMEBUFFER_SIZE];
static uint8 g_graphics_initialized = 0;

/* ---------------------------------------------------------------
   Linear framebuffer backend (Multiboot2 / UEFI GOP path).
   The whole UI keeps drawing into the 320x200 8bpp backbuffer;
   graphics_present() scales it into the firmware-provided
   framebuffer, so no UI code needs to know the real resolution.
   --------------------------------------------------------------- */
static volatile uint8* g_fb_addr = 0;
static uint32 g_fb_pitch = 0;
static uint32 g_fb_width = 0;
static uint32 g_fb_height = 0;
static uint32 g_fb_bpp = 0;
static uint8 g_fb_active = 0;

static uint8 g_pal[256][3];
static uint8 g_pal_ready = 0;

/* Classic VGA 13h colors for the 16 base palette entries */
static const uint8 g_ega_palette[16][3] = {
    {0x00,0x00,0x00},{0x00,0x00,0xA8},{0x00,0xA8,0x00},{0x00,0xA8,0xA8},
    {0xA8,0x00,0x00},{0xA8,0x00,0xA8},{0xA8,0x54,0x00},{0xA8,0xA8,0xA8},
    {0x54,0x54,0x54},{0x54,0x54,0xFC},{0x54,0xFC,0x54},{0x54,0xFC,0xFC},
    {0xFC,0x54,0x54},{0xFC,0x54,0xFC},{0xFC,0xFC,0x54},{0xFC,0xFC,0xFC}
};

static void fb_palette_init(void) {
    if (g_pal_ready) {
        return;
    }

    uint32 i;
    for (i = 0; i < 16; i++) {
        g_pal[i][0] = g_ega_palette[i][0];
        g_pal[i][1] = g_ega_palette[i][1];
        g_pal[i][2] = g_ega_palette[i][2];
    }

    /* grayscale ramp */
    for (i = 16; i < 32; i++) {
        uint8 v = (uint8)(((i - 16) * 63) / 15);
        g_pal[i][0] = v;
        g_pal[i][1] = v;
        g_pal[i][2] = v;
    }

    /* simple hue sweep for the remaining entries */
    for (i = 32; i < 250; i++) {
        uint32 h = ((i - 32) * 6) / 218;   /* 0..5 */
        uint32 t = ((i - 32) % 218) * 255 / 218;
        switch (h) {
            case 0: g_pal[i][0]=255; g_pal[i][1]=t;    g_pal[i][2]=0;    break;
            case 1: g_pal[i][0]=255-t; g_pal[i][1]=255; g_pal[i][2]=0;   break;
            case 2: g_pal[i][0]=0;    g_pal[i][1]=255;  g_pal[i][2]=t;   break;
            case 3: g_pal[i][0]=0;    g_pal[i][1]=255-t; g_pal[i][2]=255; break;
            case 4: g_pal[i][0]=t;    g_pal[i][1]=0;    g_pal[i][2]=255; break;
            default: g_pal[i][0]=255; g_pal[i][1]=0;    g_pal[i][2]=255-t; break;
        }
    }

    for (i = 250; i < 255; i++) {
        g_pal[i][0] = 0;
        g_pal[i][1] = 0;
        g_pal[i][2] = 0;
    }
    g_pal[255][0] = 0xFF;
    g_pal[255][1] = 0xFF;
    g_pal[255][2] = 0xFF;

    g_pal_ready = 1;
}

static const uint8 g_font[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7F,0x14,0x7F,0x14},{0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},{0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02},{0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},{0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00},{0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},{0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40},{0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},{0x38,0x44,0x44,0x48,0x7F},
    {0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x08,0x14,0x54,0x54,0x3C},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},
    {0x7F,0x10,0x28,0x44,0x00},{0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},{0x7C,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},
    {0x3C,0x40,0x30,0x40,0x3C},{0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},{0x00,0x00,0x7F,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00},{0x08,0x08,0x2A,0x1C,0x08}
};

static const uint8 g_mode_13h_regs[] = {
    0x63,
    0x03,0x01,0x0F,0x00,0x0E,
    0x5F,0x4F,0x50,0x82,0x54,0x80,0xBF,0x1F,0x00,0x41,0x00,0x00,0x00,0x00,0x00,0x00,0x9C,0x0E,0x8F,0x28,0x40,0x96,0xB9,0xA3,0xFF,
    0x00,0x00,0x00,0x00,0x00,0x40,0x05,0x0F,0xFF,
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F,0x41,0x00,0x0F,0x00,0x00
};

static void write_vga_regs(const uint8* regs) {
    outportb(0x3C2, *regs++);

    for (uint32 i = 0; i < 5; i++) {
        outportb(0x3C4, i);
        outportb(0x3C5, *regs++);
    }

    outportb(0x3D4, 0x03);
    outportb(0x3D5, inportb(0x3D5) | 0x80);
    outportb(0x3D4, 0x11);
    outportb(0x3D5, inportb(0x3D5) & ~0x80);

    for (uint32 i = 0; i < 25; i++) {
        outportb(0x3D4, i);
        outportb(0x3D5, *regs++);
    }

    for (uint32 i = 0; i < 9; i++) {
        outportb(0x3CE, i);
        outportb(0x3CF, *regs++);
    }

    for (uint32 i = 0; i < 21; i++) {
        inportb(0x3DA);
        outportb(0x3C0, i);
        outportb(0x3C0, *regs++);
    }

    inportb(0x3DA);
    outportb(0x3C0, 0x20);
}

static const uint8* glyph_for_char(char ch) {
    if (ch < 32 || ch > 126) {
        ch = '?';
    }
    return g_font[(uint8)ch - 32];
}

uint8 graphics_is_initialized(void) {
    return g_graphics_initialized;
}

void graphics_present(void) {
    if (!g_graphics_initialized) {
        return;
    }

    if (g_fb_active && g_fb_bpp == 32) {
        /* nearest-neighbor scale of the 320x200 backbuffer into the fb */
        for (uint32 fy = 0; fy < g_fb_height; fy++) {
            uint32 sy = (fy * SCREEN_HEIGHT) / g_fb_height;
            volatile uint8* row = g_fb_addr + fy * g_fb_pitch;
            for (uint32 fx = 0; fx < g_fb_width; fx++) {
                uint32 sx = (fx * SCREEN_WIDTH) / g_fb_width;
                uint8 c = g_backbuffer[sy * SCREEN_WIDTH + sx];
                /* direct-color GOP framebuffers (type 1) use BGRx byte order */
                volatile uint32* px = (volatile uint32*)(row + fx * 4);
                *px = ((uint32)g_pal[c][2] << 16) |
                      ((uint32)g_pal[c][1] << 8)  |
                       (uint32)g_pal[c][0];
            }
        }
        return;
    }

    if (g_fb_active && g_fb_bpp == 24) {
        for (uint32 fy = 0; fy < g_fb_height; fy++) {
            uint32 sy = (fy * SCREEN_HEIGHT) / g_fb_height;
            volatile uint8* row = g_fb_addr + fy * g_fb_pitch;
            for (uint32 fx = 0; fx < g_fb_width; fx++) {
                uint32 sx = (fx * SCREEN_WIDTH) / g_fb_width;
                uint8 c = g_backbuffer[sy * SCREEN_WIDTH + sx];
                volatile uint8* px = row + fx * 3;
                px[0] = g_pal[c][0];   /* blue */
                px[1] = g_pal[c][1];   /* green */
                px[2] = g_pal[c][2];   /* red */
            }
        }
        return;
    }

    memcpy((void*)VGA_MEMORY, g_backbuffer, FRAMEBUFFER_SIZE);
}

uint8 graphics_is_framebuffer(void) {
    return g_fb_active;
}

uint32 graphics_fb_get_base(void) {
    return (uint32)g_fb_addr;
}

uint32 graphics_fb_get_size(void) {
    if (!g_fb_active) {
        return 0;
    }
    return g_fb_pitch * g_fb_height;
}

void graphics_init_framebuffer(uint32 addr, uint32 pitch, uint32 width, uint32 height, uint32 bpp) {
    fb_palette_init();
    g_fb_addr = (volatile uint8*)addr;
    g_fb_pitch = pitch;
    g_fb_width = width;
    g_fb_height = height;
    g_fb_bpp = bpp;
    g_fb_active = 1;
    memset(g_backbuffer, COLOR_BLACK, sizeof(g_backbuffer));
    g_graphics_initialized = 1;
    graphics_present();
}

void graphics_init(void) {
    write_vga_regs(g_mode_13h_regs);
    memset(g_backbuffer, COLOR_BLACK, sizeof(g_backbuffer));
    g_graphics_initialized = 1;
    graphics_present();
}

void draw_pixel(sint32 x, sint32 y, uint8 color) {
    if (x < 0 || y < 0 || x >= SCREEN_WIDTH || y >= SCREEN_HEIGHT) {
        return;
    }

    g_backbuffer[y * SCREEN_WIDTH + x] = color;
}

void draw_line(sint32 x0, sint32 y0, sint32 x1, sint32 y1, uint8 color) {
    sint32 dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    sint32 sx = (x0 < x1) ? 1 : -1;
    sint32 dy = (y1 > y0) ? -(y1 - y0) : -(y0 - y1);
    sint32 sy = (y0 < y1) ? 1 : -1;
    sint32 err = dx + dy;

    for (;;) {
        draw_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }

        sint32 e2 = err << 1;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void graphics_clear_screen(uint8 color) {
    memset(g_backbuffer, color, sizeof(g_backbuffer));
}

void graphics_clear_region(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color) {
    if (x >= SCREEN_WIDTH || y >= SCREEN_HEIGHT) {
        return;
    }

    uint32 max_x = x + w;
    uint32 max_y = y + h;
    if (max_x > SCREEN_WIDTH) {
        max_x = SCREEN_WIDTH;
    }
    if (max_y > SCREEN_HEIGHT) {
        max_y = SCREEN_HEIGHT;
    }

    for (uint32 py = y; py < max_y; py++) {
        uint32 offset = py * SCREEN_WIDTH + x;
        memset(&g_backbuffer[offset], color, max_x - x);
    }
}

void draw_filled_rect(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color) {
    graphics_clear_region(x, y, w, h, color);
}

void draw_rect(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color) {
    if (w < 2 || h < 2) {
        return;
    }

    for (uint32 px = x; px < x + w; px++) {
        draw_pixel((sint32)px, (sint32)y, color);
        draw_pixel((sint32)px, (sint32)(y + h - 1), color);
    }

    for (uint32 py = y; py < y + h; py++) {
        draw_pixel((sint32)x, (sint32)py, color);
        draw_pixel((sint32)(x + w - 1), (sint32)py, color);
    }
}

void draw_char(uint32 x, uint32 y, char ch, uint8 color) {
    const uint8* glyph = glyph_for_char(ch);

    for (uint32 col = 0; col < FONT_WIDTH; col++) {
        uint8 column_bits = glyph[col];
        for (uint32 row = 0; row < FONT_HEIGHT; row++) {
            if (column_bits & (1 << row)) {
                draw_pixel((sint32)(x + col), (sint32)(y + row), color);
            }
        }
    }
}

void draw_text_scaled(uint32 x, uint32 y, const char* text, uint8 color, uint32 scale) {
    if (!text || scale == 0) {
        return;
    }

    uint32 cursor_x = x;
    while (*text) {
        const uint8* glyph = glyph_for_char(*text++);
        for (uint32 col = 0; col < FONT_WIDTH; col++) {
            uint8 column_bits = glyph[col];
            for (uint32 row = 0; row < FONT_HEIGHT; row++) {
                if (column_bits & (1 << row)) {
                    for (uint32 sx = 0; sx < scale; sx++) {
                        for (uint32 sy = 0; sy < scale; sy++) {
                            draw_pixel((sint32)(cursor_x + col * scale + sx), (sint32)(y + row * scale + sy), color);
                        }
                    }
                }
            }
        }
        cursor_x += (FONT_WIDTH + FONT_SPACING) * scale;
    }
}

void draw_text(uint32 x, uint32 y, const char* text, uint8 color) {
    if (!text) {
        return;
    }

    uint32 cursor_x = x;
    while (*text) {
        draw_char(cursor_x, y, *text++, color);
        cursor_x += FONT_WIDTH + FONT_SPACING;
    }
}

void draw_char_with_bg(uint32 x, uint32 y, char ch, uint8 fg_color, uint8 bg_color) {
    draw_filled_rect(x, y, FONT_WIDTH, FONT_HEIGHT, bg_color);
    draw_char(x, y, ch, fg_color);
}

void draw_text_with_bg(uint32 x, uint32 y, const char* text, uint8 fg_color, uint8 bg_color) {
    if (!text) {
        return;
    }

    uint32 cursor_x = x;
    while (*text) {
        draw_char_with_bg(cursor_x, y, *text++, fg_color, bg_color);
        cursor_x += FONT_WIDTH + FONT_SPACING;
    }
}

void draw_shadow_box(uint32 x, uint32 y, uint32 w, uint32 h, uint8 color) {
    draw_filled_rect(x + 4, y + 4, w, h, COLOR_DARK_GRAY);
    draw_filled_rect(x, y, w, h, COLOR_LIGHT_GRAY);
    draw_rect(x, y, w, h, color);
    draw_filled_rect(x, y, w, TITLE_BAR_HEIGHT, color);
}

void draw_progress_bar(uint32 x, uint32 y, uint32 w, uint32 percent, uint8 color) {
    if (w < 4) {
        return;
    }

    if (percent > 100) {
        percent = 100;
    }

    draw_rect(x, y, w, 10, COLOR_WHITE);
    draw_filled_rect(x + 1, y + 1, w - 2, 8, COLOR_DARK_GRAY);
    draw_filled_rect(x + 1, y + 1, ((w - 2) * percent) / 100, 8, color);
}

void draw_cursor(uint32 x, uint32 y, uint8 visible) {
    if (!visible) {
        return;
    }

    draw_line((sint32)x, (sint32)y, (sint32)x, (sint32)(y + 12), COLOR_WHITE);
    draw_line((sint32)x, (sint32)y, (sint32)(x + 8), (sint32)(y + 8), COLOR_WHITE);
    draw_line((sint32)(x + 2), (sint32)(y + 10), (sint32)(x + 6), (sint32)(y + 14), COLOR_WHITE);
    draw_line((sint32)(x + 5), (sint32)(y + 8), (sint32)(x + 9), (sint32)(y + 12), COLOR_WHITE);
}
