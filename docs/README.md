# AutismOS Documentation

This directory contains guides for understanding, building, and contributing to
AutismOS.

## Documents

| Document | Description |
|----------|-------------|
| [Architecture](architecture.md) | System overview, 64-bit boot flow, memory model, VFS/storage, runtime |
| [Kernel](kernel.md) | Kernel internals: GDT/TSS, IDT/ISR, PIC/timer, PMM/paging/heap, VFS, tasks/IPC scaffolding |
| [Drivers](drivers.md) | Hardware drivers: PS/2, xHCI USB, graphics/framebuffer, ATA PIO, PCI, timer, sound, network |
| [Building](building.md) | Toolchain setup, build flows, QEMU/hardware running, debugging, caveats |
| [Style Guide](style-guide.md) | Code conventions and commit message rules |

## Quick Start

```bash
# Build kernel + deterministic initrd + BIOS-only ISO
make clean && make

# Build the CI dual-boot BIOS + UEFI ISO
bash tools_build_dualboot_iso.sh

# Run BIOS build in QEMU with serial output on COM1
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d -serial stdio
```

For UEFI, boot the same ISO with OVMF and **Secure Boot OFF**:

```bash
qemu-system-x86_64 -m 1024 -bios /usr/share/ovmf/OVMF.fd \
  -cdrom autismos.iso -boot d -serial stdio
```

## Current Status

The current baseline is `v0.64-vfs-baseline`: 64-bit Long Mode with read-only
VFS/ramdisk and FAT12/16/32 support, verified on QEMU BIOS (`pc`/`q35`), OVMF
UEFI, xHCI input, and sparse >4 GiB memory. Real hardware UEFI desktop boot was
verified on an ASUS TUF B450-PLUS II with Secure Boot off.

Known caveats:

- **Use Secure Boot OFF.** The ISO builds the signed shim/GRUB chain, but the
  unsigned ELF kernel cannot be loaded with Secure Boot on stock GRUB 2.14
  (`shim_lock` rejects it; OVMF Secure Boot strict-NX relocator faults).
- A single harmless `WARNING: Unhandled interrupt 0x0000002E` (IRQ14 ATA) can
  appear once per boot in BIOS ATA/FAT logs; ATA PIO is polled and bounded.
- B450 re-tests with the tagged ISO, 30-minute soaks, physical reboot/hotplug
  cycles, Legacy/CSM hardware boot, real-hardware AHCI/USB-MSC storage, FAT
  writes, and ring-3 runtime remain deferred/manual or future work. See
  [architecture.md](architecture.md) and [building.md](building.md) for details.
