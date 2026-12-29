#include "isr.h"
#include "idt.h"
#include "io_ports.h"
#include "8259_pic.h"


void pic8259_init() {
    uint8 a1, a2;

    a1 = inportb(PIC1_DATA);
    a2 = inportb(PIC2_DATA);

    outportb(PIC1_COMMAND, ICW1);
    outportb(PIC2_COMMAND, ICW1);
    outportb(PIC1_DATA, 0x20);
    outportb(PIC2_DATA, 0x28);
    outportb(PIC1_DATA, 4);
    outportb(PIC2_DATA, 2);
    outportb(PIC1_DATA, ICW4_8086);
    outportb(PIC2_DATA, ICW4_8086);
    /* Restore the previous masks but ALWAYS unmask IRQ0 (PIT) and IRQ2
     * (cascade). UEFI firmware (OVMF and real boards) masks the legacy
     * PIC completely before handing control to the bootloader, so the
     * timer interrupt would never fire on the UEFI boot path. */
    outportb(PIC1_DATA, a1 & ~0x05);
    outportb(PIC2_DATA, a2);
}


/* Read the In-Service Register (OCW3): bit 7 = IRQ7/IRQ15 in service.
 * Used to detect spurious IRQ7/IRQ15 interrupts. */
uint8_t pic8259_read_isr(uint8_t master) {
    uint16_t port = master ? PIC1_COMMAND : PIC2_COMMAND;
    outportb(port, 0x0B);          /* OCW3: next read = ISR */
    return inportb(port);
}

void pic8259_eoi(uint8 irq) {
    if(irq >= 0x28)
        outportb(PIC2, PIC_EOI);
    outportb(PIC1, PIC_EOI);
}
