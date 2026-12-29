#include "usermode.h"
#include "memory.h"
#include "video.h"
#include "string.h"
#include "kernel.h"
#include "gdt.h"

// User space allocator - simple bump allocator
static void* user_heap_current = NULL;

/* Ring-3 selectors: GDT index shifted left by 3, OR'd with RPL 3. */
#define USER_SS_SEL ((GDT_USER_DATA_SEL) | 3)
#define USER_CS_SEL ((GDT_USER_CODE_SEL) | 3)

/* Compile-time invariants for the ring-3 scaffold. */
typedef char assert_user_space_start_aligned[(USER_SPACE_START & 0xFFFULL) == 0 ? 1 : -1];
typedef char assert_user_space_end_aligned[(USER_SPACE_END & 0xFFFULL) == 0 ? 1 : -1];
typedef char assert_user_space_order[(USER_SPACE_START < USER_SPACE_END) ? 1 : -1];
typedef char assert_user_space_below_2g[(USER_SPACE_END <= 0x80000000ULL) ? 1 : -1];
typedef char assert_user_space_above_heap[(USER_SPACE_START >= 0x00400000ULL) ? 1 : -1];
typedef char assert_user_ss_rpl3[((USER_SS_SEL & 3) == 3) ? 1 : -1];
typedef char assert_user_cs_rpl3[((USER_CS_SEL & 3) == 3) ? 1 : -1];
typedef char assert_user_selectors_gdt[((USER_SS_SEL & 4) == 0 && (USER_CS_SEL & 4) == 0) ? 1 : -1];

// Initialize user mode subsystem
void usermode_init(void) {
    user_heap_current = (void *)(uintptr_t)USER_SPACE_START;
    debug_print("User mode subsystem initialized\n");
    debug_print("User space: 0x");
    debug_print_hex64(USER_SPACE_START);
    debug_print(" - 0x");
    debug_print_hex64(USER_SPACE_END);
    debug_print("\n");
}

// Allocate user space memory
void* allocate_user_memory(size_t size) {
    if (!user_heap_current) {
        kernel_panic("User mode not initialized");
    }
    if (size == 0) {
        return NULL;
    }

    // Align to page boundary (overflow-safe)
    size_t aligned_size = (size + 0xFFF) & ~(size_t)0xFFF;
    if (aligned_size < size) {
        kernel_panic("User space allocation overflow");
    }

    uintptr_t start_addr = (uintptr_t)user_heap_current;
    uintptr_t end_addr = start_addr + aligned_size;
    if (end_addr < start_addr || end_addr > (uintptr_t)USER_SPACE_END) {
        kernel_panic("User space exhausted");
    }

    void* result = (void *)(uintptr_t)start_addr;
    user_heap_current = (void *)(uintptr_t)end_addr;

    // Map pages as user-accessible using kernel page directory
    page_directory_t* kernel_dir = get_kernel_page_directory();

    for (uintptr_t addr = start_addr; addr < end_addr; addr += 0x1000) {
        // Map to physical address (identity mapping for now)
        if (map_page_in_directory(kernel_dir, (uint64_t)addr, (uint64_t)addr,
                                  PAGE_PRESENT | PAGE_WRITE | PAGE_USER) != 0) {
            kernel_panic("User page mapping failed");
        }
        asm volatile("invlpg (%0)" :: "r"(addr) : "memory");
    }

    // Clear the allocated memory (full aligned size to prevent memory leaks)
    memset(result, 0, aligned_size);

    return result;
}

// Switch to user mode
// This function builds a 64-bit IRETQ frame and enters Ring 3.
// Compile-only scaffolding: runtime ring-3 entry remains deferred (unreachable
// from kmain) until per-process address spaces and TSS rsp0 are fully wired.
void switch_to_user_mode(uint64_t entry_point, uint64_t user_stack) {
    if (entry_point < USER_SPACE_START || entry_point >= USER_SPACE_END ||
        user_stack < USER_SPACE_START || user_stack >= USER_SPACE_END ||
        (user_stack & 0xFULL) != 0) {
        kernel_panic("Invalid user mode entry or stack");
    }

    print("Switching to user mode...\n");
    print("Entry point: 0x");
    print_hex64(entry_point);
    print("\nUser stack: 0x");
    print_hex64(user_stack);
    print("\n");

    // Disable interrupts during switch
    asm volatile("cli");

    // 64-bit IRETQ frame (pushed high -> low): SS, RSP, RFLAGS, CS, RIP.
    // Selectors come from the runtime GDT (gdt.h) with RPL=3.
    asm volatile(
        "movw %[uds], %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%fs\n\t"
        "mov %%ax, %%gs\n\t"
        "pushq %[uds]\n\t"
        "pushq %[ustack]\n\t"
        "pushq $0x202\n\t"
        "pushq %[ucs]\n\t"
        "pushq %[entry]\n\t"
        "iretq\n\t"
        :
        : [uds] "i" (USER_SS_SEL),
          [ucs] "i" (USER_CS_SEL),
          [ustack] "m" (user_stack),
          [entry] "m" (entry_point)
        : "rax", "memory");

    // Should never reach here
    kernel_panic("Failed to switch to user mode");
}
