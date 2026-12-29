; AutismOS 64-bit kernel entry (Multiboot2, both BIOS and UEFI via `multiboot2`)
; 32-bit trampoline sets up GDT64 + identity map of first 4 GiB (2 MiB pages),
; enables PAE/LME/paging, jumps to 64-bit code, switches to a 16-byte-aligned
; 128 KiB boot stack, and calls kmain(uint64_t magic, void* boot_info).

[BITS 32]

; Canonical selector layout shared with the runtime GDT64 (kernel/arch/gdt.c).
KERNEL_CODE_SEL    equ 0x08
KERNEL_DATA_SEL    equ 0x10
USER_DATA_SEL      equ 0x18
USER_CODE_SEL      equ 0x20
TSS_SEL            equ 0x28

section .multiboot2
    align 8
mb2_start:
    dd 0xE85250D6                          ; magic
    dd 0                                   ; architecture: i386 protected mode
    dd (mb2_end - mb2_start)               ; header length
    dd -(0xE85250D6 + 0 + (mb2_end - mb2_start)) ; checksum

    ; framebuffer tag (type 5): request a linear framebuffer from the firmware
    dw 5, 1                                ; type = 5, flags = 1 (linear preferred)
    dd 20                                  ; tag size (8 header + 12 data)
    dd 1280, 800, 32                       ; preferred width, height, depth

    ; end tag
    align 8
    dw 0, 0                                ; type = 0, flags = 0
    dd 8                                   ; size
mb2_end:

section .text
    global _start
    extern kmain
    extern __kernel_bss_section_start
    extern __kernel_bss_section_end

_start:
    cli
    cld

    ; Save Multiboot2 magic (EAX) and boot_info pointer (EBX); zeroing clobbers EAX.
    mov ebp, eax

    ; Zero .bss (ELF loaders do not have to clear the NOBITS tail for us).
    mov edi, __kernel_bss_section_start
    mov ecx, __kernel_bss_section_end
    sub ecx, edi
    add ecx, 3
    shr ecx, 2
    xor eax, eax
    rep stosd

    ; Store saved boot registers (both fit in 32 bits under the i386 MB2 entry).
    mov dword [boot_magic], ebp
    mov dword [boot_magic + 4], 0
    mov dword [boot_info_ptr], ebx
    mov dword [boot_info_ptr + 4], 0

    ; 32-bit stack (inside identity-mapped low memory).
    mov esp, boot_stack_top

    ; PML4[0] -> PDPT (present, writable).
    mov eax, boot_pdpt
    or eax, 0x03
    mov [boot_pml4], eax
    mov dword [boot_pml4 + 4], 0

    ; PDPT[0..3] -> four PD pages (each covers 1 GiB).
    mov edi, boot_pdpt
    mov eax, boot_pd_tables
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
    mov edi, boot_pd_tables
    mov eax, 0x83
    mov ecx, 2048
.fill_pd:
    mov [edi], eax
    mov dword [edi + 4], 0
    add edi, 8
    add eax, 0x200000
    dec ecx
    jnz .fill_pd

    ; Load bootstrap GDT (32-bit lgdt reads the 6-byte prefix of the pseudo-descriptor).
    lgdt [gdt64_desc]

    ; CR3 = PML4 base.
    mov eax, boot_pml4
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
    jmp KERNEL_CODE_SEL:long_mode_start

[BITS 64]
long_mode_start:
    ; Reload GDTR with the full 10-byte pseudo-descriptor in Long Mode.
    lgdt [rel gdt64_desc]

    ; Load 64-bit data segments (selector 0x10).
    mov ax, KERNEL_DATA_SEL
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Switch to the 64-bit boot stack and enforce SysV 16-byte call alignment.
    mov rsp, boot_stack_top
    and rsp, -16
    xor rbp, rbp
    cld

    ; SysV ABI: kmain(uint64_t magic [RDI], void* boot_info [RSI]).
    mov rdi, [rel boot_magic]
    mov rsi, [rel boot_info_ptr]
    call kmain

.halt:
    cli
    hlt
    jmp .halt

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
    alignb 16
boot_magic:
    resq 1
boot_info_ptr:
    resq 1

    alignb 4096
boot_pml4:
    resq 512
boot_pdpt:
    resq 512
boot_pd_tables:
    resq 512 * 4
boot_page_tables_end:

    alignb 16
boot_stack_bottom:
    resb 131072
boot_stack_top:
