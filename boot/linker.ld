ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

PHDRS
{
    text   PT_LOAD FLAGS(5); /* PF_R | PF_X */
    rodata PT_LOAD FLAGS(4); /* PF_R */
    data   PT_LOAD FLAGS(6); /* PF_R | PF_W */
}

SECTIONS
{
    . = 0x00100000;

    __kernel_section_start = .;

    .text ALIGN(4096) : {
        __kernel_text_section_start = .;
        KEEP(*(.multiboot2))
        *(.text*)
        __kernel_text_section_end = .;
    } :text

    .rodata ALIGN(4096) : {
        __kernel_rodata_section_start = .;
        *(.rodata*)
        __kernel_rodata_section_end = .;
    } :rodata

    .data ALIGN(4096) : {
        __kernel_data_section_start = .;
        *(.data*)
        __kernel_data_section_end = .;
    } :data

    .bss ALIGN(4096) (NOLOAD) : {
        __kernel_bss_section_start = .;
        *(COMMON)
        *(.bss*)
        . = ALIGN(4096);
        __kernel_bss_section_end = .;
    } :data

    /* Discard host/toolchain metadata and unwind/comment notes so no orphan
     * sections are emitted past __kernel_section_end. */
    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.gnu*)
        *(.hash)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.rela*)
        *(.got*)
        *(.plt*)
        *(.init_array*)
        *(.fini_array*)
        *(.ctors*)
        *(.dtors*)
    }

    . = ALIGN(4096);
    end = .; _end = .; __end = .;
    __kernel_section_end = .;
}
