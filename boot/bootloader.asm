; Multiboot 1 specification
MULTIBOOT_PAGE_ALIGN    equ 1 << 0   ; Align all boot modules on i386 page (4KB) boundaries
MULTIBOOT_MEMORY_INFO   equ 1 << 1   ; Must provide memory information
FLAGS                   equ MULTIBOOT_PAGE_ALIGN | MULTIBOOT_MEMORY_INFO
MAGIC_HEADER            equ 0x1BADB002
CHECKSUM                equ -(MAGIC_HEADER + FLAGS)

BOOTLOADER_MAGIC        equ 0x2BADB002

section .multiboot
    align 4
    dd MAGIC_HEADER
    dd FLAGS
    dd CHECKSUM

; ---------------------------------------------------------------
; Multiboot 2 header (used by the UEFI boot path via `multiboot2`)
; Both headers coexist: BIOS GRUB uses `multiboot`, UEFI GRUB uses
; `multiboot2` — the grub.cfg selects the right command per platform.
; ---------------------------------------------------------------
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

section .data
    align 4096


section .initial_stack, nobits
    align 4

stack_bottom:
    resb 104856
stack_top:

section .text
    global _start
    global MAGIC_HEADER
    global BOOTLOADER_MAGIC


_start:
    mov esp, stack_top
    extern kmain
    push ebx
    push eax
    call kmain
loop:
    jmp loop
