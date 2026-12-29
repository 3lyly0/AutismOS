#ifndef IDT_H
#define IDT_H

#include "types.h"

#define NO_IDT_DESCRIPTORS     256

/* 16-byte x86-64 IDT gate descriptor. */
typedef struct {
    uint16 offset_low;
    uint16 segment_selector;
    uint8 ist;            /* bits 2:0 = IST index, rest zero */
    uint8 type_attr;      /* present, DPL, gate type */
    uint16 offset_mid;
    uint32 offset_high;
    uint32 zero;
} __attribute__((packed)) IDT;

/* 10-byte IDTR pseudo-descriptor used by Long Mode lidt. */
typedef struct {
    uint16 limit;
    uint64 base_address;
} __attribute__((packed)) IDT_PTR;

extern void load_idt(const IDT_PTR *idt_ptr);
void idt_set_entry(int index, uint64_t base, uint16 seg_sel, uint8 flags, uint8 ist);
void idt_init(void);

#endif
