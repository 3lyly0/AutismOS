#include <stdint.h>
#include "keyboard.h"
#include "idt.h"
#include "io_ports.h"
#include "isr.h"
#include "8259_pic.h"
#include "types.h"
#include "string.h"
#include "video.h"
#include "kheap.h"
#include "input_queue.h"

char g_ch = 0;

#define KB_BUFFER_SIZE 256
static char g_kb_buffer[KB_BUFFER_SIZE];
static volatile uint16_t g_kb_head = 0;
static volatile uint16_t g_kb_tail = 0;

static void kb_enqueue(char ch) {
    uint16_t next = (g_kb_head + 1) % KB_BUFFER_SIZE;
    if (next != g_kb_tail) {
        g_kb_buffer[g_kb_head] = ch;
        g_kb_head = next;
    }
}

int kb_has_char(void) {
    return g_kb_head != g_kb_tail;
}

/* Main-loop input translation delivers legacy buffered characters here. */
void keyboard_enqueue_char(char ch) {
    kb_enqueue(ch);
}

static int get_scancode() {
    int i, scancode = 0;

    for (i = 1000; i > 0; i--) {
        if ((inportb(KEYBOARD_STATUS_PORT) & 1) == 0) continue;
        scancode = inportb(KEYBOARD_DATA_PORT);
        break;
    }
    if (i > 0)
        return scancode;
    return 0;
}

void keyboard_handler(REGISTERS *r __attribute__((unused))) {
    int scancode = get_scancode();
    if (scancode > 0) {
        keyboard_process_scancode(scancode);
    }
}

/*
 * Process a set-1 scancode in producer context.
 *
 * Both the PS/2 IRQ and the xHCI polling driver call this.  It performs no
 * translation, state mutation, listener dispatch, or UI work; it only puts
 * the scancode in the bounded raw input ring with its source tag.
 */
void keyboard_process_scancode_source(int scancode, input_source_t source) {
    if (scancode <= 0 || scancode > 0xFF) {
        return;
    }
    (void)input_queue_enqueue_key(source, (sint32)scancode);
}

void keyboard_process_scancode(int scancode) {
    keyboard_process_scancode_source(scancode, INPUT_SOURCE_PS2);
}

void keyboard_init(void) {
    isr_register_interrupt_handler(IRQ_BASE + 1, keyboard_handler);
    /* UEFI firmware leaves the legacy PIC fully masked; unmask IRQ1 so the
     * PS/2 keyboard interrupt is delivered on both BIOS and UEFI boots. */
    pic8259_unmask_irq(1);
}

char kb_getchar(void) {
    while (g_kb_head == g_kb_tail) {
        asm volatile("hlt");
    }
    char c = g_kb_buffer[g_kb_tail];
    g_kb_tail = (g_kb_tail + 1) % KB_BUFFER_SIZE;
    g_ch = c;
    return c;
}

int readline_buf(char* buffer, int max_len, const char* prompt) {
    if (!buffer || max_len <= 0) return -1;
    if (prompt) {
        print(prompt);
    }

    int len = 0;
    int pos = 0;
    buffer[0] = '\0';

    while (1) {
        char ch = kb_getchar();

        // Ctrl+C: Cancel current input
        if (ch == KB_KEY_CTRL_C) {
            print("^C\n");
            buffer[0] = '\0';
            return -1;
        }

        // Enter: submit line
        if (ch == '\n' || ch == '\r') {
            print("\n");
            buffer[len] = '\0';
            return len;
        }

        // Backspace
        if (ch == '\b') {
            if (pos > 0) {
                if (pos == len) {
                    pos--;
                    len--;
                    buffer[len] = '\0';
                    print("\b \b");
                } else {
                    for (int i = pos - 1; i < len - 1; i++) {
                        buffer[i] = buffer[i + 1];
                    }
                    pos--;
                    len--;
                    buffer[len] = '\0';
                    print("\b");
                    for (int i = pos; i < len; i++) {
                        char s[2] = {buffer[i], '\0'};
                        print(s);
                    }
                    print(" ");
                    for (int i = len + 1; i > pos; i--) {
                        print("\b");
                    }
                }
            }
            continue;
        }

        // Left arrow
        if (ch == KB_KEY_LEFT) {
            if (pos > 0) {
                pos--;
                print("\b");
            }
            continue;
        }

        // Right arrow
        if (ch == KB_KEY_RIGHT) {
            if (pos < len) {
                char s[2] = {buffer[pos], '\0'};
                print(s);
                pos++;
            }
            continue;
        }

        // Regular printable character
        if (ch >= 32 && ch <= 126) {
            if (len < max_len - 1) {
                if (pos == len) {
                    buffer[pos] = ch;
                    pos++;
                    len++;
                    buffer[len] = '\0';
                    char s[2] = {ch, '\0'};
                    print(s);
                } else {
                    for (int i = len; i > pos; i--) {
                        buffer[i] = buffer[i - 1];
                    }
                    buffer[pos] = ch;
                    pos++;
                    len++;
                    buffer[len] = '\0';
                    for (int i = pos - 1; i < len; i++) {
                        char s[2] = {buffer[i], '\0'};
                        print(s);
                    }
                    for (int i = len; i > pos; i--) {
                        print("\b");
                    }
                }
            }
        }
    }
}

char* readline(const char* prompt) {
    static char s_readline_buf[256];
    int len = readline_buf(s_readline_buf, sizeof(s_readline_buf), prompt);
    if (len < 0) {
        return NULL;
    }
    char* dynamic_str = (char*)kmalloc(len + 1);
    if (dynamic_str) {
        strcpy(dynamic_str, s_readline_buf);
        return dynamic_str;
    }
    return s_readline_buf;
}
