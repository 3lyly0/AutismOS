; AutismOS 64-bit long-mode boot probe (Step 1.2)
; Multiboot2 (i386 protected-mode entry) -> GDT64 + identity 4 GiB (2 MiB pages)
; -> CR4.PAE / EFER.LME / CR0.PG|WP -> far jump to 64-bit -> COM1 "LONG_MODE_OK"

[BITS 32]

section .multiboot2
align 8
mb2_header_start:
    dd 0xE85250D6                                   ; Multiboot2 magic
    dd 0                                           ; architecture: i386 protected mode
    dd 24                                          ; header length
    dd -(0xE85250D6 + 0 + 24) & 0xFFFFFFFF         ; checksum
    ; End tag
    dw 0                                           ; type = end
    dw 0                                           ; flags
    dd 8                                           ; size
mb2_header_end:

section .text
global _start

_start:
    cli
    cld

    ; Establish a 32-bit stack (below 4 GiB, identity mapped later).
    mov esp, boot_stack_top

    ; Zero PML4, PDPT and the four PD pages (6 pages total).
    mov edi, pml4_table
    xor eax, eax
    mov ecx, (page_tables_end - pml4_table) / 4
    rep stosd

    ; PML4[0] -> PDPT (present, writable).
    mov eax, pdpt_table
    or eax, 0x03
    mov [pml4_table], eax
    mov dword [pml4_table + 4], 0

    ; PDPT[0..3] -> four PD pages (each covers 1 GiB).
    mov edi, pdpt_table
    mov eax, pd_tables
    or eax, 0x03
    mov ecx, 4
.fill_pdpt:
    mov [edi], eax
    mov dword [edi + 4], 0
    add edi, 8
    add eax, 4096
    dec ecx
    jnz .fill_pdpt

    ; Four PDs x 512 entries = 2048 x 2 MiB pages = identity map first 4 GiB.
    ; Entry flags: present | writable | page size (0x83).
    mov edi, pd_tables
    mov eax, 0x83
    mov ecx, 2048
.fill_pd:
    mov [edi], eax
    mov dword [edi + 4], 0
    add edi, 8
    add eax, 0x200000
    dec ecx
    jnz .fill_pd

    ; Load bootstrap GDT (32-bit lgdt reads 6-byte pseudo-descriptor).
    lgdt [gdt64_desc]

    ; CR3 = PML4 base.
    mov eax, pml4_table
    mov cr3, eax

    ; Enable PAE (CR4.PAE).
    mov eax, cr4
    or eax, (1 << 5)
    mov cr4, eax

    ; Enable Long Mode (EFER.LME).
    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 << 8)
    wrmsr

    ; Enable paging (CR0.PG), write protect (CR0.WP), and protect PE.
    mov eax, cr0
    or eax, (1 << 31) | (1 << 16) | (1 << 0)
    mov cr0, eax

    ; Far jump to 64-bit code segment (selector 0x08, L=1).
    jmp 0x08:long_mode_start

[BITS 64]
long_mode_start:
    ; Reload GDTR with the 10-byte pseudo-descriptor in Long Mode.
    lgdt [rel gdt64_desc]

    ; Load 64-bit data segments (selector 0x10).
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; 64-bit stack.
    mov rsp, boot_stack_top
    xor rbp, rbp
    cld

    call serial_init

    lea rsi, [rel long_mode_msg]
    call serial_puts

.halt_loop:
    cli
    hlt
    jmp .halt_loop

; Initialize COM1: 115200 baud, 8N1, FIFO enabled.
serial_init:
    mov dx, 0x3F9
    xor al, al
    out dx, al                  ; disable UART interrupts
    mov dx, 0x3FB
    mov al, 0x80
    out dx, al                  ; DLAB = 1
    mov dx, 0x3F8
    mov al, 0x01
    out dx, al                  ; divisor low = 1 (115200)
    mov dx, 0x3F9
    xor al, al
    out dx, al                  ; divisor high = 0
    mov dx, 0x3FB
    mov al, 0x03
    out dx, al                  ; 8N1, DLAB = 0
    mov dx, 0x3FA
    mov al, 0xC7
    out dx, al                  ; enable + clear FIFOs
    mov dx, 0x3FC
    mov al, 0x0B
    out dx, al                  ; DTR + RTS + OUT2
    ret

; Write NUL-terminated string at RSI to COM1.
serial_puts:
    mov dx, 0x3FD
.wait_ready:
    in al, dx
    test al, 0x20
    jz .wait_ready
    mov al, [rsi]
    test al, al
    jz .done
    mov dx, 0x3F8
    out dx, al
    inc rsi
    jmp serial_puts
.done:
    ret

section .rodata
long_mode_msg:
    db "LONG_MODE_OK", 13, 10, 0

section .data
align 16
gdt64_start:
    dq 0x0000000000000000       ; null descriptor
gdt64_code:
    dq 0x00AF9A000000FFFF       ; kernel code, L=1, present, DPL0
gdt64_data:
    dq 0x00CF92000000FFFF       ; kernel data, present, DPL0
gdt64_end:

align 16
gdt64_desc:
    dw gdt64_end - gdt64_start - 1
    dq gdt64_start

section .bss
align 4096
pml4_table:
    resq 512
pdpt_table:
    resq 512
pd_tables:
    resq 512 * 4
page_tables_end:

align 16
boot_stack_bottom:
    resb 16384
boot_stack_top:
