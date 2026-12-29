ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

SECTIONS
{
    . = 0x00100000;

    __kernel_section_start = .;

    .text ALIGN(4096) : {
        __kernel_text_section_start = .;
        KEEP(*(.multiboot2))
        *(.text*)
        __kernel_text_section_end = .;
    }

    .rodata ALIGN(4096) : {
        *(.rodata*)
    }

    .data ALIGN(4096) : {
        *(.data*)
    }

    .bss ALIGN(4096) : {
        *(COMMON)
        *(.bss*)
    }

    . = ALIGN(4096);
    __kernel_section_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
