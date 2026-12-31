#include "types.h"
#include "mouse.h"
#include "input_manager.h"
#include "input_queue.h"
#include "io_ports.h"
#include "isr.h"
#include "8259_pic.h"

/*
 * Mouse Driver - AutismOS (Refactored)
 * 
 * Clean PS/2 mouse driver that posts events to the input manager.
 * No direct coupling to desktop or GUI.
 */

// ============================================================================
// PS/2 Mouse Constants
// ============================================================================

#define MOUSE_DATA_PORT    0x60
#define MOUSE_STATUS_PORT  0x64
#define MOUSE_COMMAND_PORT 0x64

// Mouse commands
#define MOUSE_CMD_ENABLE_STREAMING  0xF4
#define MOUSE_CMD_SET_DEFAULTS      0xF6
#define MOUSE_CMD_RESET             0xFF

// Status register bits
#define MOUSE_STATUS_OUTPUT_FULL    0x01
#define MOUSE_STATUS_INPUT_FULL     0x02

// Mouse packet flags
#define MOUSE_PACKET_LEFT_BTN       0x01
#define MOUSE_PACKET_RIGHT_BTN      0x02
#define MOUSE_PACKET_MIDDLE_BTN     0x04
#define MOUSE_PACKET_ALWAYS_1       0x08
#define MOUSE_PACKET_X_SIGN         0x10
#define MOUSE_PACKET_Y_SIGN         0x20
#define MOUSE_PACKET_X_OVERFLOW     0x40
#define MOUSE_PACKET_Y_OVERFLOW     0x80

// ============================================================================
// Internal State
// ============================================================================

static struct {
    uint8 packet[4];
    uint8 packet_index;
    uint8 initialized;
    uint8 wheel_mode;
} g_mouse_driver;

// ============================================================================
// PS/2 Low-Level Functions
// ============================================================================

static void mouse_wait_read(void) {
    uint32 timeout = 100000;
    while (timeout--) {
        if ((inportb(MOUSE_STATUS_PORT) & MOUSE_STATUS_OUTPUT_FULL)) {
            return;
        }
    }
}

static void mouse_wait_write(void) {
    uint32 timeout = 100000;
    while (timeout--) {
        if (!(inportb(MOUSE_STATUS_PORT) & MOUSE_STATUS_INPUT_FULL)) {
            return;
        }
    }
}

static void mouse_write_command(uint8 cmd) {
    mouse_wait_write();
    outportb(MOUSE_COMMAND_PORT, 0xD4);  // Tell controller to send to mouse
    mouse_wait_write();
    outportb(MOUSE_DATA_PORT, cmd);
}

static uint8 mouse_read_data(void) {
    mouse_wait_read();
    return inportb(MOUSE_DATA_PORT);
}

static void mouse_send_command(uint8 cmd) {
    mouse_write_command(cmd);
    mouse_read_data();  // Acknowledge
}

static void mouse_set_sample_rate(uint8 rate) {
    mouse_write_command(0xF3);
    (void)mouse_read_data();  // Acknowledge
    mouse_write_command(rate);
    (void)mouse_read_data();  // Acknowledge
}

static uint8 mouse_detect_wheel(void) {
    /* IntelliMouse magic sample-rate sequence: 200, 100, 80 then Get ID. */
    mouse_set_sample_rate(200);
    mouse_set_sample_rate(100);
    mouse_set_sample_rate(80);
    mouse_write_command(0xF2);
    uint8 ack = mouse_read_data();
    uint8 id = mouse_read_data();
    if (ack != 0xFA) {
        return 0;
    }
    return id == 0x03 ? 1u : 0u;
}

// ============================================================================
// Interrupt Handler
// ============================================================================

void mouse_handler(REGISTERS* r __attribute__((unused))) {
    if (!g_mouse_driver.initialized) {
        return;
    }
    
    // Read data byte
    uint8 data = inportb(MOUSE_DATA_PORT);

    // Drop a stray command ACK at packet boundary (e.g. leftover ACK from
    // enabling streaming) so it cannot misalign the 3-byte packet stream.
    if (g_mouse_driver.packet_index == 0 && data == 0xFA) {
        return;
    }

    // Accumulate packet (3-byte standard or 4-byte IntelliMouse with wheel).
    g_mouse_driver.packet[g_mouse_driver.packet_index++] = data;
    uint8 expected = g_mouse_driver.wheel_mode ? 4u : 3u;
    if (g_mouse_driver.packet_index < expected) {
        return;
    }
    g_mouse_driver.packet_index = 0;

    if (g_mouse_driver.wheel_mode) {
        /* IntelliMouse 4th byte carries the signed wheel delta. */
        sint32 wheel = (sint32)(sint8)(g_mouse_driver.packet[3] << 4) / 16;
        mouse_process_report_with_wheel(g_mouse_driver.packet[0],
                                        g_mouse_driver.packet[1],
                                        g_mouse_driver.packet[2],
                                        wheel, INPUT_SOURCE_PS2);
    } else {
        mouse_process_report(g_mouse_driver.packet[0],
                             g_mouse_driver.packet[1],
                             g_mouse_driver.packet[2]);
    }
}

/*
 * Process one assembled PS/2-style mouse report (buttons byte, dx, dy, wheel).
 * Shared by the PS/2 aux IRQ path and the USB HID mouse driver.
 * bit 3 of b0 must be set (callers OR it in for USB reports).
 * dy8 is positive-up; the main-loop input manager consumes screen-space
 * deltas (down positive).  This producer path only decodes and enqueues a raw
 * report tagged with its source; no state or listeners are touched here.
 */
void mouse_process_report_with_wheel(uint8 b0, uint8 dx8, uint8 dy8,
                                     sint32 wheel, input_source_t source) {
    // Validate packet: bit 3 of first byte should always be set
    if (!(b0 & MOUSE_PACKET_ALWAYS_1)) {
        return;
    }

    // Ignore overflow packets (mouse moved too fast)
    if (b0 & (MOUSE_PACKET_X_OVERFLOW | MOUSE_PACKET_Y_OVERFLOW)) {
        return;
    }

    uint32 buttons = 0;
    if (b0 & MOUSE_PACKET_LEFT_BTN) {
        buttons |= MOUSE_BUTTON_LEFT;
    }
    if (b0 & MOUSE_PACKET_RIGHT_BTN) {
        buttons |= MOUSE_BUTTON_RIGHT;
    }
    if (b0 & MOUSE_PACKET_MIDDLE_BTN) {
        buttons |= MOUSE_BUTTON_MIDDLE;
    }

    sint32 dx = dx8;
    sint32 dy = dy8;
    if (b0 & MOUSE_PACKET_X_SIGN) {
        dx |= 0xFFFFFF00;
    }
    if (b0 & MOUSE_PACKET_Y_SIGN) {
        dy |= 0xFFFFFF00;
    }

    if (dx > 127) dx = 127;
    if (dx < -127) dx = -127;
    if (dy > 127) dy = 127;
    if (dy < -127) dy = -127;

    // Protocol dy is positive-up; screen Y grows downward.
    (void)input_queue_enqueue_mouse(source, dx, -dy, buttons, wheel);
}

void mouse_process_report_source(uint8 b0, uint8 dx8, uint8 dy8,
                                 input_source_t source) {
    mouse_process_report_with_wheel(b0, dx8, dy8, 0, source);
}

void mouse_process_report(uint8 b0, uint8 dx8, uint8 dy8) {
    mouse_process_report_with_wheel(b0, dx8, dy8, 0, INPUT_SOURCE_PS2);
}

// ============================================================================
// Legacy API (for backward compatibility)
// ============================================================================

int mouse_get_x(void) {
    return input_get_mouse_x();
}

int mouse_get_y(void) {
    return input_get_mouse_y();
}

uint8 mouse_get_buttons(void) {
    return (uint8)input_get_mouse_buttons();
}

void draw_pointer(int x, int y) {
    // Deprecated: cursor drawing is handled by desktop/UI layer
    (void)x;
    (void)y;
}

void clear_pointer(int x, int y) {
    // Deprecated: cursor drawing is handled by desktop/UI layer
    (void)x;
    (void)y;
}

// ============================================================================
// Initialization
// ============================================================================

void mouse_init(void) {
    // Reset state
    g_mouse_driver.packet_index = 0;
    g_mouse_driver.initialized = 0;
    g_mouse_driver.wheel_mode = 0;
    
    // Enable auxiliary device (mouse)
    mouse_wait_write();
    outportb(MOUSE_COMMAND_PORT, 0xA8);
    
    // Enable interrupts
    mouse_wait_write();
    outportb(MOUSE_COMMAND_PORT, 0x20);
    
    uint8 status = mouse_read_data();
    status |= 0x02;  // Enable IRQ12
    status &= ~0x20; // Clear disable clock
    
    mouse_wait_write();
    outportb(MOUSE_COMMAND_PORT, 0x60);
    mouse_wait_write();
    outportb(MOUSE_DATA_PORT, status);
    
    // Set defaults
    mouse_send_command(MOUSE_CMD_SET_DEFAULTS);

    // Probe for IntelliMouse wheel support (4-byte reports).
    g_mouse_driver.wheel_mode = mouse_detect_wheel();
    mouse_set_sample_rate(100);

    // Enable streaming
    mouse_send_command(MOUSE_CMD_ENABLE_STREAMING);
    
    // Register interrupt handler (IRQ12 = 44 = 32 + 12)
    isr_register_interrupt_handler(IRQ_BASE + 12, mouse_handler);

    // Unmask IRQ12 on the slave PIC (UEFI firmware leaves it masked).
    pic8259_unmask_irq(12);

    g_mouse_driver.initialized = 1;
}
