#ifndef VIDEO_H
#define VIDEO_H

#include <stdint.h>

#define SCREEN_WIDTH 320
#define SCREEN_HEIGHT 200

void clear_screen();
void print(const char *str);
void update_cursor(int row, int col);
void print_hex(uint32_t num);
void print_hex64(uint64_t num);
void debug_print(const char *str);  // Print to serial only (for boot debug)
void debug_print_hex(uint32_t num); // 32-bit compatibility wrapper (serial)
void debug_print_hex64(uint64_t num); // Print 64-bit hex to serial only

#endif
