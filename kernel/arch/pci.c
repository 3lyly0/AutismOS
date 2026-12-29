#include "pci.h"
#include "io_ports.h"

void pci_init(void) {
}

static uint32 pci_config_address(uint8 bus, uint8 slot, uint8 func, uint8 offset) {
    return (uint32)((bus << 16) | (slot << 11) | (func << 8) | (offset & 0xFC) | 0x80000000);
}

uint16 pci_read_word(uint8 bus, uint8 slot, uint8 func, uint8 offset) {
    uint32 address = pci_config_address(bus, slot, func, offset);
    outportl(PCI_CONFIG_ADDRESS, address);
    return (uint16)((inportl(PCI_CONFIG_DATA) >> ((offset & 2) * 8)) & 0xFFFF);
}

uint32 pci_read_long(uint8 bus, uint8 slot, uint8 func, uint8 offset) {
    uint32 address = pci_config_address(bus, slot, func, offset);
    outportl(PCI_CONFIG_ADDRESS, address);
    return inportl(PCI_CONFIG_DATA);
}

void pci_write_word(uint8 bus, uint8 slot, uint8 func, uint8 offset, uint16 value) {
    uint32 address = pci_config_address(bus, slot, func, offset);
    outportl(PCI_CONFIG_ADDRESS, address);
    uint32 data = inportl(PCI_CONFIG_DATA);
    data &= ~(0xFFFF << ((offset & 2) * 8));
    data |= (value << ((offset & 2) * 8));
    outportl(PCI_CONFIG_DATA, data);
}

/* Read a memory BAR at bar_index (0..5) as a full 64-bit address.
 * Handles 32-bit and 64-bit memory BAR types (the latter consumes the
 * adjacent upper dword). Returns 0 on success, -1 for I/O or invalid BARs. */
int pci_read_bar64(uint8 bus, uint8 slot, uint8 func, uint8 bar_index, uint64* base) {
    if (!base || bar_index > 5) {
        return -1;
    }
    uint8 offset = (uint8)(PCI_BAR0 + (uint8)(bar_index * 4u));
    uint32 lo = pci_read_long(bus, slot, func, offset);
    if (lo & 0x1u) {
        return -1;                                  /* I/O space BAR */
    }
    uint32 type = (lo >> 1) & 0x3u;
    uint64 bar = (uint64)(lo & 0xFFFFFFF0u);
    if (type == 0x2u) {
        if (bar_index >= 5) {
            return -1;                              /* no room for upper dword */
        }
        uint32 hi = pci_read_long(bus, slot, func, (uint8)(offset + 4u));
        bar |= ((uint64)hi << 32);
    } else if (type != 0x0u) {
        return -1;                                  /* reserved BAR type */
    }
    if (bar == 0) {
        return -1;
    }
    *base = bar;
    return 0;
}

int pci_find_device(uint16 vendor_id, uint16 device_id, pci_device_t* dev) {
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint16 vendor = pci_read_word(bus, slot, 0, PCI_VENDOR_ID);
            if (vendor == 0xFFFF) continue;
            
            uint16 device = pci_read_word(bus, slot, 0, PCI_DEVICE_ID);
            if (vendor == vendor_id && device == device_id) {
                dev->bus = bus;
                dev->slot = slot;
                dev->func = 0;
                dev->vendor_id = vendor;
                dev->device_id = device;
                dev->bar0 = pci_read_long(bus, slot, 0, PCI_BAR0);
                return 0;
            }
        }
    }
    return -1;
}
