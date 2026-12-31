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

Generate FAT fixtures and run the automated GUI/QMP regression matrix:

```bash
bash tools/make_gui_fixtures.sh
python3 tools/qmp_gui.py run --boot bios --name final-smoke-bios \
  --script tools/qemu_scripts/final_smoke.qmp
```

See [building.md](building.md#gui-verification-with-qmp) for the full BIOS,
xHCI, UEFI, FAT12/16/32, low-memory, budget-refusal, and 5-minute soak matrix.

## Current Status

The tree builds on `v0.64-vfs-baseline`: 64-bit Long Mode, read-only VFS/ramdisk
and FAT12/16/32 support, and a native 1280x800x32 retained-surface desktop GUI
(compositor with 60 Hz pacing and zero idle presents, software cursor, widget/
theme toolkit, 16-window WM, File Manager, System/Debug Viewer). Verified on
QEMU BIOS (`pc`/`q35`), OVMF UEFI, xHCI input, sparse >4 GiB memory, `-m 256`
low memory, `-m 16` budget refusal, FAT12/16/32 File Manager runs, and a
5-minute mixed GUI soak. Real hardware UEFI desktop boot was verified on an ASUS
TUF B450-PLUS II with Secure Boot off.

Known caveats:

- **Use Secure Boot OFF.** The ISO builds the signed shim/GRUB chain, but the
  unsigned ELF kernel cannot be loaded with Secure Boot on stock GRUB 2.14
  (`shim_lock` rejects it; OVMF Secure Boot strict-NX relocator faults).
- A single harmless `WARNING: Unhandled interrupt 0x0000002E` (IRQ14 ATA) can
  appear once per boot in BIOS ATA/FAT logs; ATA PIO is polled and bounded.
- QEMU's 16-byte PS/2 queue requires QMP scripts to split large pointer moves
  into chunks with sleeps before clicks/drags.
- B450 re-tests with the tagged ISO, 30-minute soaks, physical reboot/hotplug
  cycles, Legacy/CSM hardware boot, real-hardware AHCI/USB-MSC storage, FAT
  writes, and ring-3 runtime remain deferred/manual or future work. See
  [architecture.md](architecture.md) and [building.md](building.md) for details.
