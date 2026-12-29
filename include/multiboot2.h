#ifndef MULTIBOOT2_H
#define MULTIBOOT2_H

/*
 * Minimal Multiboot2 (spec 2.0) definitions.
 * Used when GRUB loads the kernel through the `multiboot2` command
 * (the UEFI boot path). The Multiboot1 path stays untouched for BIOS boot.
 */

#include "types.h"

/* Magic value placed in EAX by the bootloader when using multiboot2 */
#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289

/* Header magic for the multiboot2 header embedded in the kernel image */
#define MULTIBOOT2_HEADER_MAGIC 0xE85250D6

/* Information tag types (subset used by this kernel) */
#define MB2_TAG_END            0
#define MB2_TAG_CMDLINE        1
#define MB2_TAG_BOOTLOADER     2
#define MB2_TAG_BASIC_MEMINFO  4
#define MB2_TAG_MMAP           6
#define MB2_TAG_FRAMEBUFFER    8

/* Memory region types */
#define MB2_MEMORY_AVAILABLE   1
#define MB2_MEMORY_RESERVED    2

/*
 * Information tags: type (u32), size (u32) — size includes this header.
 * Tags are 8-byte aligned and their size is always a multiple of 8.
 */
typedef struct {
    uint32 type;
    uint32 size;
} __attribute__((packed)) mb2_tag_t;

/* Framebuffer information tag (type 8) */
typedef struct {
    mb2_tag_t tag;
    uint64 addr;      /* physical address of the linear framebuffer */
    uint32 pitch;     /* bytes per scanline */
    uint32 width;     /* pixels */
    uint32 height;    /* pixels */
    uint8 bpp;        /* bits per pixel */
    uint8 fb_type;    /* 1 = direct RGB */
    uint16 reserved;
    uint8 color_info[6]; /* red/green/blue masks and positions */
} __attribute__((packed)) mb2_fb_tag_t;

/* Memory map tag (type 6) */
typedef struct {
    mb2_tag_t tag;
    uint32 entry_size;
    uint32 entry_version;
} __attribute__((packed)) mb2_mmap_tag_t;

typedef struct {
    uint64 base;
    uint64 length;
    uint32 type;
    uint32 reserved;
} __attribute__((packed)) mb2_mmap_entry_t;

/* Multiboot2 information block: starts with total_size + reserved */
#define MB2_INFO_TOTAL_SIZE(info_addr) (*((uint32*)(info_addr)))

#endif
