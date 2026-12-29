[BITS 64]
section .text
    global load_idt

; void load_idt(const IDT_PTR *idt_ptr)  -- SysV ABI: pointer in RDI
load_idt:
    lidt [rdi]
    ret
