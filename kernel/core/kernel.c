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
#include "gfx.h"
#include "gfx_alloc.h"
#include "gfx_display.h"
#include "gfx_scene.h"
#include "gfx_compositor.h"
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
#include "gfx_theme.h"
#include "gfx_widget.h"
#include "gfx_pointer.h"
#include "wm.h"
#include "app.h"
#include "file_manager.h"
#include "sysmon.h"
#include "ux.h"
#include "desktop.h"
#include "mouse.h"
#include "mouse_smooth.h"
#include "vfs.h"
#include "blockdev.h"
#include "ramdisk.h"
#include "fat.h"
#include "ata.h"

volatile uint64 g_timer_ticks = 0;
static gfx_scene_t g_gui_scene;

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
    /* Input timing state (input_tick) is advanced only from the main-loop
     * input_pump(); never mutate input state or dispatch listeners here. */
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

        if (tag->type == MB2_TAG_FRAMEBUFFER && !found_fb &&
            tag->size >= sizeof(mb2_fb_tag_t)) {
            const mb2_fb_tag_t* fb = (const mb2_fb_tag_t*)tag_ptr;
            if (fb->fb_type == 1 && (fb->bpp == 32 || fb->bpp == 24) &&
                fb->addr != 0 && fb->pitch != 0 && fb->width != 0 && fb->height != 0) {
                uint64 fb_size = (uint64)fb->pitch * (uint64)fb->height;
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
                debug_print(" pitch=");
                debug_print_hex64((uint64)fb->pitch);
                debug_print(" size=");
                debug_print_hex64(fb_size);
                debug_print(" base=");
                debug_print_hex64(fb->addr);
                debug_print("\n");
                graphics_init_framebuffer_ex(
                    fb->addr,
                    fb->pitch,
                    fb->width,
                    fb->height,
                    fb->bpp,
                    fb->color_info[0],   /* red field position   (spec: pos, then mask size) */
                    fb->color_info[2],   /* green field position */
                    fb->color_info[4]    /* blue field position  */
                );
                found_fb = graphics_is_framebuffer();
            } else {
                debug_print("FB tag unusable: type=");
                debug_print_hex((uint32)fb->fb_type);
                debug_print(" bpp=");
                debug_print_hex((uint32)fb->bpp);
                debug_print(" base=");
                debug_print_hex64(fb->addr);
                debug_print("\n");
            }
        }

        const mb2_tag_t* next = mb2_next_tag(tag);
        if ((const uint8_t*)next <= tag_ptr) {
            break;
        }
        tag_ptr = (const uint8_t*)next;
    }

    if (!found_fb) {
        debug_print("No 24/32bpp linear framebuffer in multiboot2 info; falling back to legacy VGA mode 13h\n");
    }
    return found_fb;
}

/* Map the entire framebuffer (pitch * native height) uncached after paging
 * is enabled, splitting any 2 MiB identity page covering it. */
static void framebuffer_map_after_paging(void) {
    if (!graphics_is_framebuffer()) {
        return;
    }

    uint64 base = graphics_fb_get_base();
    uint64 size = graphics_fb_get_size();
    if (size == 0) {
        debug_print("FB: zero-sized framebuffer, skipping map\n");
        return;
    }
    if (base + size < base) {
        kernel_panic("Framebuffer range overflows 64-bit address space");
    }

    uint64 end = base + size;
    uint64 aligned_base = base & ~0xFFFULL;
    uint64 aligned_end = (end + 0xFFFULL) & ~0xFFFULL;
    uint64 pages = (aligned_end - aligned_base) >> 12;

    debug_print("FB mapping: base=");
    debug_print_hex64(base);
    debug_print(" size=");
    debug_print_hex64(size);
    debug_print(" aligned_base=");
    debug_print_hex64(aligned_base);
    debug_print(" aligned_end=");
    debug_print_hex64(aligned_end);
    debug_print("\n");

    uint64 mapped = mmio_map_phys(base, size, PAGE_WRITE);
    if (mapped == 0) {
        debug_print("FB: mmio_map_phys failed\n");
        kernel_panic("Framebuffer mapping failed");
    }
    if (mapped != aligned_base) {
        debug_print("FB: unexpected mapped base ");
        debug_print_hex64(mapped);
        debug_print("\n");
    }

    uint64 pte = get_pte(base);
    debug_print("FB pages mapped: ");
    debug_print_hex64(pages);
    debug_print(" pte=");
    debug_print_hex64(pte);
    debug_print("\n");

    if ((pte & (PAGE_PRESENT | PAGE_PCD | PAGE_PWT)) !=
        (PAGE_PRESENT | PAGE_PCD | PAGE_PWT)) {
        debug_print("FB: mapped PTE missing uncached flags\n");
        kernel_panic("Framebuffer PTE flags invalid");
    }
}

void kmain(uint64_t magic, void* boot_info) {
    uint8 using_fb = 0;
    multiboot_info_t* mbi = (multiboot_info_t*)boot_info;

    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC) {
        using_fb = mb2_setup_graphics(boot_info);
        boot_modules_init(boot_info);
    }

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

    /* Gated PMM verification (compile with -DPMM_SELFTEST). */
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

    /* Allocate GUI memory and the native shadow backbuffer only after paging
     * and heap init; failure logs and falls back to legacy VGA without panic. */
    gfx_alloc_init();
    (void)gfx_display_init();

    if (gfx_selftest() != 0) {
        kernel_panic("GFX selftest failed");
    }

    /* Retained scene root for the boot splash and desktop shell, plus the
     * timer-paced dirty-rectangle frame loop. */
    gfx_scene_init(&g_gui_scene);
    if (gfx_compositor_init(&g_gui_scene) == 0) {
        gfx_frame_init();
    }

    vfs_init();
    if (vfs_selftest() != VFS_OK) {
        kernel_panic("VFS selftest failed");
    }
    if (blk_selftest() != VFS_OK) {
        kernel_panic("BLK selftest failed");
    }
    if (ramdisk_boot_init() == VFS_OK) {
        if (ramdisk_selftest() != VFS_OK) {
            kernel_panic("ramdisk selftest failed");
        }
    }
    ata_probe();
    fat_boot_init();
    (void)vfs_boot_demo(); /* boot VFS demo; failure never panics boot */

    /* Native backend selftest runs before the visible boot splash so the
     * diagnostic pattern is replaced by clean boot status lines. */
    if (gfx_display_available() && gfx_display_selftest() != 0) {
        kernel_panic("GFX display backend selftest failed");
    }

    keyboard_init();
    syscall_init();
    usermode_init();

    uint64_t stack;
    asm volatile("mov %%rsp, %0" : "=r"(stack));
    tss_init(stack);

    shm_init();
    input_init();
    
    // Initialize the new input manager BEFORE mouse driver and verify the
    // raw queue, translation, modifier, and clamped-pointer contracts.
    input_manager_init();
    if (input_selftest() != 0) {
        kernel_panic("INPUT selftest failed");
    }
    
    // Initialize theme system
    gfx_theme_init();

    /* In-kernel app registry (File Manager) and path-logic selftest. */
    if (app_registry_init() != 0) {
        kernel_panic("App registry init failed");
    }
    if (file_manager_selftest() != 0) {
        kernel_panic("File Manager selftest failed");
    }
    if (sysmon_selftest() != 0) {
        kernel_panic("System Monitor selftest failed");
    }

    /* Retained-surface window manager selftest (offscreen; logs PASS). */
    if (wm_selftest() != 0) {
        kernel_panic("WM selftest failed");
    }
    
    // Initialize PS/2 mouse driver (posts events to input_manager)
    mouse_init();
    mouse_smooth_init();
    
    task_init();
    process_init();
    usb_xhci_init();
    if (usb_xhci_selftest() != 0) {
        kernel_panic("xHCI decoder selftest failed");
    }

    /* Draw the boot status screen only after the framebuffer (which may live
     * above 4 GiB on real UEFI firmware) has been identity-mapped uncached and
     * the storage/input stacks are initialized. */
    ux_init();
    ux_show_boot_screen();

    // Initialize desktop
    desktop_init();
    desktop_activate();

    /* Damage/dirty-rect compositor selftest (offscreen; logs PASS before
     * desktop frames begin). */
    if (gfx_compositor_available() && gfx_compositor_selftest() != 0) {
        kernel_panic("GUI damage selftest failed");
    }

    /* Retained widget/event toolkit selftest (offscreen; logs PASS). */
    if (gfx_widget_selftest() != 0) {
        kernel_panic("GUI widget selftest failed");
    }

    /* Pointer state machine + compositor cursor overlay selftest. */
    if (gfx_pointer_selftest() != 0) {
        kernel_panic("GUI pointer selftest failed");
    }

    asm volatile("sti");
    beep();
    ux_finish_boot();

    // Run desktop in main loop; input is handled via input_manager listeners.
    // Frames are paced by gui_pump() and presented only when damage is due.
    for (;;) {
        usb_poll();
        usb_draw_status();
        input_pump();
        desktop_draw();
        asm volatile("hlt");
        gui_pump();
    }
}
