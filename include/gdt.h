#ifndef GDT_H
#define GDT_H

#include "types.h"

#define NO_GDT_DESCRIPTORS     8

/* Runtime GDT selectors (RPL0 for kernel/TSS, RPL3 for user segments). */
#define GDT_NULL_SELECTOR      0x00
#define GDT_KERNEL_CODE_SEL    0x08
#define GDT_KERNEL_DATA_SEL    0x10
#define GDT_USER_DATA_SEL      0x18
#define GDT_USER_CODE_SEL      0x20
#define GDT_TSS_SEL            0x28

#define GDT_KERNEL_CS_INDEX    1
#define GDT_KERNEL_DS_INDEX    2
#define GDT_USER_DS_INDEX      3
#define GDT_USER_CS_INDEX      4
#define GDT_TSS_INDEX          5

#define GDT_IST1_SIZE          16384

/* 8-byte GDT descriptor (normal code/data entry). */
typedef struct {
    uint16 segment_limit;
    uint16 base_low;
    uint8 base_middle;
    uint8 access;
    uint8 granularity;
    uint8 base_high;
} __attribute__((packed)) GDT;

/* 10-byte GDTR pseudo-descriptor used by Long Mode lgdt. */
typedef struct {
    uint16 limit;
    uint64 base_address;
} __attribute__((packed)) GDT_PTR;

/* 64-bit Task State Segment (104 bytes). */
typedef struct {
    uint32 reserved0;
    uint64 rsp0;
    uint64 rsp1;
    uint64 rsp2;
    uint64 reserved1;
    uint64 ist1;
    uint64 ist2;
    uint64 ist3;
    uint64 ist4;
    uint64 ist5;
    uint64 ist6;
    uint64 ist7;
    uint64 reserved2;
    uint16 reserved3;
    uint16 iomap_base;
} __attribute__((packed)) TSS64;

extern GDT g_gdt[NO_GDT_DESCRIPTORS];
extern GDT_PTR g_gdt_ptr;
extern TSS64 g_tss;

extern void load_gdt(const GDT_PTR *gdt_ptr);
extern void tss_flush(void);
extern int detect_v86(void);
extern void enter_v86(void);

void gdt_set_entry(int index, uint64_t base, uint32_t limit, uint8 access, uint8 gran);
void gdt_init(void);
void tss_init(uint64_t rsp0);
void tss_set_rsp0(uint64_t rsp0);

#endif
