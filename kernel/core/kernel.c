#include <stdint.h>
#include "kernel.h"
#include "gdt.h"
#include "idt.h"
#include "isr.h"
#include "memory.h"
#include "pmm.h"
#include "multiboot.h"
#include "multiboot2.h"
#include "xhci.h"
#include "graphics.h"
#include "video.h"
#include "keyboard.h"
#include "sound.h"
#include "timer.h"
#include "task.h"
#include "process.h"
#include "syscall.h"
#include "usermode.h"
#include "shm.h"
#include "input.h"
#include "input_manager.h"
#include "theme.h"
#include "ux.h"
#include "desktop.h"
#include "mouse.h"
#include "mouse_smooth.h"

volatile uint64 g_timer_ticks = 0;

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096
#endif



void kernel_panic(const char* message) {
    asm volatile("cli");

    print("\n\n*** KERNEL PANIC ***\n");
    print(message);
    print("\nSystem halted.\n");

    for (;;)
        asm volatile("hlt");
}



/* =========================
   Timer IRQ
   ========================= */

void timer_interrupt_handler(REGISTERS* r) {
    (void)r;
    g_timer_ticks++;
    
    // Update input manager tick
    input_tick();
}

/* =========================
   Multiboot2 helpers (UEFI path)
   ========================= */

/*
 * Walk the multiboot2 information block, feed the framebuffer tag into
 * the graphics backend and remember the memory map tag address.
 * Returns 1 when a usable linear framebuffer was found.
 */
static uint8 mb2_setup_graphics(const void* mbi) {
    uint8 found_fb = 0;

    if (!mbi) {
        debug_print("No Multiboot2 info block\n");
        return 0;
    }

    const uint8_t* info = (const uint8_t*)mbi;
    uint32 total_size = MB2_INFO_TOTAL_SIZE(info);
    if (total_size < sizeof(mb2_info_t)) {
        debug_print("Invalid Multiboot2 info size\n");
        return 0;
    }

    const uint8_t* info_end = info + total_size;
    const uint8_t* tag_ptr = info + sizeof(mb2_info_t);

    while (tag_ptr + sizeof(mb2_tag_t) <= info_end) {
        const mb2_tag_t* tag = (const mb2_tag_t*)tag_ptr;
        if (tag->type == MB2_TAG_END || tag->size < sizeof(mb2_tag_t)) {
            break;
        }
        if (tag_ptr + tag->size > info_end) {
            break;
        }

        if (tag->type == MB2_TAG_FRAMEBUFFER && !found_fb) {
            const mb2_fb_tag_t* fb = (const mb2_fb_tag_t*)tag_ptr;
            if (fb->fb_type == 1 && (fb->bpp == 32 || fb->bpp == 24) && fb->addr != 0) {
                debug_print("FB colors: R@");
                debug_print_hex(fb->color_info[0]);
                debug_print(" G@");
                debug_print_hex(fb->color_info[2]);
                debug_print(" B@");
                debug_print_hex(fb->color_info[4]);
                debug_print("\n");
                debug_print("Framebuffer (MB2): ");
                debug_print_hex((uint32)fb->width);
                debug_print("x");
                debug_print_hex((uint32)fb->height);
                debug_print("x");
                debug_print_hex((uint32)fb->bpp);
                debug_print(" @ ");
                debug_print_hex64(fb->addr);
                debug_print("\n");
                graphics_init_framebuffer_ex(
                    (uint32)(fb->addr & 0xFFFFFFFF),
                    fb->pitch,
                    fb->width,
                    fb->height,
                    fb->bpp,
                    fb->color_info[0],   /* red field position   (spec: pos, then mask size) */
                    fb->color_info[2],   /* green field position */
                    fb->color_info[4]    /* blue field position  */
                );
                found_fb = 1;
            }
        }

        const mb2_tag_t* next = mb2_next_tag(tag);
        if ((const uint8_t*)next <= tag_ptr) {
            break;
        }
        tag_ptr = (const uint8_t*)next;
    }

    if (!found_fb) {
        debug_print("No 32bpp linear framebuffer in multiboot2 info\n");
    }
    return found_fb;
}

/* Identity-map the framebuffer range after paging is enabled.
 * TODO(Step 1.10): switch to full 64-bit base + mmio_map_phys(). */
static void framebuffer_map_after_paging(void) {
    uint64 base = graphics_fb_get_base();
    uint64 size = graphics_fb_get_size();
    if (size == 0) {
        return;
    }

    uint64 end = base + size;
    debug_print("Mapping framebuffer pages: ");
    debug_print_hex64(base);
    debug_print(" - ");
    debug_print_hex64(end);
    debug_print("\n");

    uint64 count = 0;
    for (uint64 page = base & ~0xFFFULL; page < end; page += PAGE_SIZE) {
        map_page(page, page, PAGE_PRESENT | PAGE_WRITE);
        asm volatile("invlpg (%0)" : : "r"(page) : "memory");
        count++;
    }
    debug_print("FB pages mapped: ");
    debug_print_hex64(count);
    debug_print("\n");
    debug_print("PTE @0x80000000 = ");
    debug_print_hex64(get_pte(0x80000000ULL));
    debug_print("  PTE @0x80001000 = ");
    debug_print_hex64(get_pte(0x80001000ULL));
    debug_print("\n");
}

void kmain(uint64_t magic, void* boot_info) {
    uint8 using_fb = 0;
    multiboot_info_t* mbi = (multiboot_info_t*)boot_info;

    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC) {
        using_fb = mb2_setup_graphics(boot_info);
    }

    ux_init();
    ux_show_boot_screen();

    gdt_init();
    idt_init();
    isr_register_interrupt_handler(
        IRQ_BASE + IRQ0_TIMER,
        timer_interrupt_handler
    );
    timer_init(1000);

    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC) {
        memory_init_mb2(boot_info);
    } else if (magic == MULTIBOOT_MAGIC) {
        memory_init(mbi);
    } else {
        kernel_panic("Invalid multiboot magic");
    }

    /* Step 1.8 gated PMM verification (compile with -DPMM_SELFTEST). */
    pmm_dump();
#ifdef PMM_SELFTEST
    if (pmm_selftest() != 0) {
        kernel_panic("PMM selftest failed");
    }
#endif

    paging_init(boot_info);
    paging_enable();

    if (using_fb) {
        framebuffer_map_after_paging();
    }

    keyboard_init();
    syscall_init();
    usermode_init();

    uint64_t stack;
    asm volatile("mov %%rsp, %0" : "=r"(stack));
    tss_init(stack);

    shm_init();
    input_init();
    
    // Initialize the new input manager BEFORE mouse driver
    input_manager_init();
    
    // Initialize theme system
    theme_init();
    
    // Initialize PS/2 mouse driver (posts events to input_manager)
    mouse_init();
    mouse_smooth_init();
    
    task_init();
    process_init();
    usb_xhci_init();

    // Initialize desktop
    desktop_init();
    desktop_activate();

    asm volatile("sti");
    beep();
    ux_finish_boot();

    // Run desktop in main loop
    // Input is handled via input_manager listeners, just need to draw
    for (;;) {
        desktop_draw();
        usb_poll();
        usb_draw_status();
        asm volatile("hlt");
    }
}
