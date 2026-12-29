#include <stddef.h>
#include "isr.h"
#include "idt.h"
#include "8259_pic.h"
#include "video.h"
#include "kernel.h"


ISR g_interrupt_handlers[NO_INTERRUPT_HANDLERS];


char *exception_messages[32] = {
    "Division By Zero",
    "Debug",
    "Non Maskable Interrupt",
    "Breakpoint",
    "Overflow",
    "BOUND Range Exceeded",
    "Invalid Opcode",
    "Device Not Available (No Math Coprocessor)",
    "Double Fault",
    "Coprocessor Segment Overrun",
    "Invalid TSS",
    "Segment Not Present",
    "Stack-Segment Fault",
    "General Protection",
    "Page Fault",
    "Unknown Interrupt (intel reserved)",
    "x87 FPU Floating-Point Error (Math Fault)",
    "Alignment Check",
    "Machine Check",
    "SIMD Floating-Point Exception",
    "Virtualization Exception",
    "Control Protection Exception",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved"
};


void isr_register_interrupt_handler(int num, ISR handler) {
    if (num >= 0 && num < NO_INTERRUPT_HANDLERS)
        g_interrupt_handlers[num] = handler;
}

void isr_end_interrupt(int num) {
    pic8259_eoi((uint32_t)num);
}


void isr_irq_handler(REGISTERS *reg) {
    /* Spurious IRQ7/IRQ15 detection (IRQ base = 0x20):
     * read the In-Service Register; if our IRQ is not actually in service
     * the interrupt was spurious — return with no print and no slave EOI.
     * For a spurious IRQ15 the master cascade still needs an EOI. */
    if (reg->int_no == 0x27) {
        if (!(pic8259_read_isr(1) & 0x80)) return;
    } else if (reg->int_no == 0x2F) {
        if (!(pic8259_read_isr(0) & 0x80)) {
            pic8259_eoi(0x20);             /* acknowledge the cascade */
            return;
        }
    }
    if (reg->int_no < NO_INTERRUPT_HANDLERS && g_interrupt_handlers[reg->int_no] != NULL) {
        ISR handler = g_interrupt_handlers[reg->int_no];
        handler(reg);
    } else {
        // Log unhandled interrupt for debugging (with basic rate limiting)
        // Only log first occurrence of each unhandled interrupt type
        static uint8 logged_interrupts[NO_INTERRUPT_HANDLERS] = {0};
        if (reg->int_no < NO_INTERRUPT_HANDLERS && !logged_interrupts[reg->int_no]) {
            print("WARNING: Unhandled interrupt ");
            print_hex((uint32_t)reg->int_no);
            print("\n");
            logged_interrupts[reg->int_no] = 1;
        }
    }
    pic8259_eoi((uint32_t)reg->int_no);
}


// Page fault handler - reads CR2 to get the faulting address
void page_fault_handler(REGISTERS *reg) {
    uint64_t faulting_address;
    uint64_t cr2;
    uint64_t cr3;

    // Read CR2 to get the 64-bit address that caused the fault
    asm volatile("movq %%cr2, %0" : "=r" (faulting_address));

    print("\n\nPAGE FAULT\n");
    print("Address: ");
    print_hex64(faulting_address);
    print("\n");
    print("Error code: ");
    print_hex((uint32_t)reg->err_code);
    print("\n");

    // Decode error code
    print("Details: ");
    if (reg->err_code & 0x1) {
        print("Protection violation ");
    } else {
        print("Not-present ");
    }

    if (reg->err_code & 0x2) {
        print("Write ");
    } else {
        print("Read ");
    }

    if (reg->err_code & 0x4) {
        print("User-mode\n");
    } else {
        print("Kernel-mode\n");
    }

    print("RIP: ");
    print_hex64(reg->rip);
    print("\n");
    print("RSP: ");
    print_hex64(reg->rsp);
    print("\n");

    // DEBUG: dump CR3 (active page table base) and CR2
    asm volatile("movq %%cr3, %0" : "=r"(cr3));
    asm volatile("movq %%cr2, %0" : "=r"(cr2));
    print("CR2: ");
    print_hex64(cr2);
    print("  CR3: ");
    print_hex64(cr3);
    print("\n");

    kernel_panic("Page Fault Exception");
}

void isr_exception_handler(REGISTERS *reg) {
    if (!reg) {
        return;
    }

    // Special handling for page faults (exception 14)
    if (reg->int_no == 14) {
        page_fault_handler(reg);
        return;
    }

    if (reg->int_no < 32) {
        if (g_interrupt_handlers[reg->int_no] != NULL) {
            ISR handler = g_interrupt_handlers[reg->int_no];
            handler(reg);
            return;
        }

        print("\n\nEXCEPTION: ");
        print(exception_messages[reg->int_no]);
        print("\nInterrupt number: ");
        print_hex((uint32_t)reg->int_no);
        print("\nError code: ");
        print_hex((uint32_t)reg->err_code);
        print("\nRIP: ");
        print_hex64(reg->rip);
        print("\nRSP: ");
        print_hex64(reg->rsp);
        print("\n");

        kernel_panic("Unhandled CPU Exception");
        return;
    }

    if (reg->int_no < NO_INTERRUPT_HANDLERS && g_interrupt_handlers[reg->int_no] != NULL) {
        ISR handler = g_interrupt_handlers[reg->int_no];
        handler(reg);
    }
}
