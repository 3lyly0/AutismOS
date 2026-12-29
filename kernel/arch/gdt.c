#include "gdt.h"
#include "string.h"
#include "video.h"

GDT g_gdt[NO_GDT_DESCRIPTORS];
GDT_PTR g_gdt_ptr;
TSS64 g_tss;

/* Dedicated 16 KiB IST1 stack for critical faults (double fault, NMI, MCE).
 * Lives in .bss inside the kernel image, so it is identity-mapped and writable
 * before any runtime paging switch. */
static uint8 g_ist1_stack[GDT_IST1_SIZE] __attribute__((aligned(16)));

/* Build an 8-byte descriptor word. `gran` is the raw granularity byte
 * (flags nibble in bits 7:4, limit bits 19:16 filled from `limit`). */
static uint64_t gdt_make_entry(uint64_t base, uint32_t limit, uint8 access, uint8 gran) {
    return ((uint64_t)(limit & 0xFFFF)) |
           (((uint64_t)(base & 0xFFFF)) << 16) |
           (((uint64_t)((base >> 16) & 0xFF)) << 32) |
           ((uint64_t)access << 40) |
           (((uint64_t)((limit >> 16) & 0x0F)) << 48) |
           (((uint64_t)(gran & 0xF0)) << 48) |
           (((uint64_t)((base >> 24) & 0xFF)) << 56);
}

void gdt_set_entry(int index, uint64_t base, uint32_t limit, uint8 access, uint8 gran) {
    if (index < 0 || index >= NO_GDT_DESCRIPTORS) {
        return;
    }
    uint64_t* slot = (uint64_t*)&g_gdt[index];
    *slot = gdt_make_entry(base, limit, access, gran);
}

/* 16-byte TSS64 descriptor: occupies two consecutive 8-byte GDT slots. */
static void gdt_set_tss(int index, uint64_t base, uint32_t limit) {
    if (index < 0 || index + 1 >= NO_GDT_DESCRIPTORS) {
        return;
    }
    uint64_t* slots = (uint64_t*)&g_gdt[index];
    slots[0] = gdt_make_entry(base, limit, 0x89, 0x00);  /* present, 64-bit available TSS */
    slots[1] = (base >> 32) & 0xFFFFFFFFULL;
}

void gdt_init(void) {
    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base_address = (uint64_t)(uintptr_t)&g_gdt;

    gdt_set_entry(GDT_KERNEL_CS_INDEX, 0, 0xFFFFF, 0x9A, 0xAF);  /* kernel code, L=1, DPL0 */
    gdt_set_entry(GDT_KERNEL_DS_INDEX, 0, 0xFFFFF, 0x92, 0xCF);  /* kernel data, DPL0 */
    gdt_set_entry(GDT_USER_DS_INDEX,   0, 0xFFFFF, 0xF2, 0xCF);  /* user data, DPL3 */
    gdt_set_entry(GDT_USER_CS_INDEX,   0, 0xFFFFF, 0xFA, 0xAF);  /* user code, L=1, DPL3 */
    /* Slots 5-6 belong to the 16-byte TSS64 descriptor (installed by tss_init). */

    load_gdt(&g_gdt_ptr);
    debug_print("GDT64: loaded CS=0x08\n");
}

void tss_set_rsp0(uint64_t rsp0) {
    g_tss.rsp0 = rsp0;
}

void tss_init(uint64_t rsp0) {
    memset(&g_tss, 0, sizeof(TSS64));

    g_tss.rsp0 = rsp0;
    g_tss.ist1 = (uint64_t)(uintptr_t)(g_ist1_stack + sizeof(g_ist1_stack));
    g_tss.iomap_base = sizeof(TSS64);

    gdt_set_tss(GDT_TSS_INDEX, (uint64_t)(uintptr_t)&g_tss, sizeof(TSS64) - 1);
    debug_print("TSS64: loaded\n");

    tss_flush();
    debug_print("LTR ok\n");
}
