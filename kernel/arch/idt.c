#include "idt.h"
#include "isr.h"
#include "gdt.h"
#include "string.h"
#include "8259_pic.h"

IDT g_idt[NO_IDT_DESCRIPTORS];
IDT_PTR g_idt_ptr;

void idt_set_entry(int index, uint64_t base, uint16 seg_sel, uint8 flags, uint8 ist) {
    if (index < 0 || index >= NO_IDT_DESCRIPTORS) {
        return;
    }

    IDT *this = &g_idt[index];

    this->offset_low = (uint16)(base & 0xFFFF);
    this->segment_selector = seg_sel;
    this->ist = ist & 0x07;
    this->type_attr = flags;
    this->offset_mid = (uint16)((base >> 16) & 0xFFFF);
    this->offset_high = (uint32)((base >> 32) & 0xFFFFFFFF);
    this->zero = 0;
}

void idt_init(void) {
    memset(g_idt, 0, sizeof(g_idt));

    g_idt_ptr.base_address = (uint64_t)(uintptr_t)&g_idt;
    g_idt_ptr.limit = sizeof(g_idt) - 1;
    pic8259_init();

    idt_set_entry(0,  (uintptr_t)exception_0,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(1,  (uintptr_t)exception_1,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(2,  (uintptr_t)exception_2,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(3,  (uintptr_t)exception_3,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(4,  (uintptr_t)exception_4,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(5,  (uintptr_t)exception_5,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(6,  (uintptr_t)exception_6,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(7,  (uintptr_t)exception_7,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(8,  (uintptr_t)exception_8,  GDT_KERNEL_CODE_SEL, 0x8E, 1); /* #DF on IST1 */
    idt_set_entry(9,  (uintptr_t)exception_9,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(10, (uintptr_t)exception_10, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(11, (uintptr_t)exception_11, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(12, (uintptr_t)exception_12, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(13, (uintptr_t)exception_13, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(14, (uintptr_t)exception_14, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(15, (uintptr_t)exception_15, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(16, (uintptr_t)exception_16, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(17, (uintptr_t)exception_17, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(18, (uintptr_t)exception_18, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(19, (uintptr_t)exception_19, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(20, (uintptr_t)exception_20, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(21, (uintptr_t)exception_21, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(22, (uintptr_t)exception_22, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(23, (uintptr_t)exception_23, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(24, (uintptr_t)exception_24, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(25, (uintptr_t)exception_25, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(26, (uintptr_t)exception_26, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(27, (uintptr_t)exception_27, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(28, (uintptr_t)exception_28, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(29, (uintptr_t)exception_29, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(30, (uintptr_t)exception_30, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(31, (uintptr_t)exception_31, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(32, (uintptr_t)irq_0_with_task_switch, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(33, (uintptr_t)irq_1,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(34, (uintptr_t)irq_2,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(35, (uintptr_t)irq_3,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(36, (uintptr_t)irq_4,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(37, (uintptr_t)irq_5,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(38, (uintptr_t)irq_6,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(39, (uintptr_t)irq_7,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(40, (uintptr_t)irq_8,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(41, (uintptr_t)irq_9,  GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(42, (uintptr_t)irq_10, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(43, (uintptr_t)irq_11, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(44, (uintptr_t)irq_12, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(45, (uintptr_t)irq_13, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(46, (uintptr_t)irq_14, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(47, (uintptr_t)irq_15, GDT_KERNEL_CODE_SEL, 0x8E, 0);
    idt_set_entry(128, (uintptr_t)syscall_int_0x80, GDT_KERNEL_CODE_SEL, 0xEE, 0); /* DPL3 */

    load_idt(&g_idt_ptr);
    /* Interrupts are enabled explicitly after all handlers are registered. */
}
