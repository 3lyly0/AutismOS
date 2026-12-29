[BITS 64]
section .text
    global load_gdt
    global detect_v86
    global enter_v86
    global tss_flush

; void load_gdt(const GDT_PTR *gdt_ptr)  -- SysV ABI: pointer in RDI
load_gdt:
    lgdt [rdi]

    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Reload CS with selector 0x08 via a 64-bit far return.
    push qword 0x08
    lea rax, [rel .reload_cs]
    push rax
    retfq

.reload_cs:
    ret

; Load the TSS64 selector (0x28 = GDT index 5, RPL0). The CPU sets the busy bit.
tss_flush:
    xor eax, eax
    mov ax, 0x28
    ltr ax
    ret

; VM86 is not available in Long Mode; keep the legacy helper as a stub.
detect_v86:
    xor eax, eax
    smsw ax
    and eax, 1
    ret

enter_v86:
    xor eax, eax
    ret
