# AutismOS

AutismOS is a small freestanding operating system for learning how a real x86-64
machine boots and runs: firmware handoff, CPU modes and interrupts, physical and
virtual memory, device drivers, storage/filesystems, and a graphical desktop
environment. It is written in C and NASM, has no standard-library dependencies,
and runs directly on PC hardware or virtual machines without an underlying OS.

## Current baseline

The current baseline is tagged `v0.64-vfs-baseline`. It is the first x86-64 Long
Mode baseline with read-only storage and a virtual filesystem: GRUB loads the
kernel and a ramdisk through Multiboot2 on both BIOS and UEFI systems, the
kernel brings up its own 64-bit page tables and drivers, and a boot-time demo
reads files from the root ramdisk and reports the result on screen and on COM1.
QEMU BIOS (`pc` and `q35`), OVMF UEFI, xHCI USB input, and sparse 6 GiB (>4 GiB)
memory configurations are verified. UEFI desktop boot was also verified on an
ASUS TUF B450-PLUS II with Secure Boot disabled.

### Known caveats

- **Secure Boot ON is not supported for booting the kernel.** The dual-boot ISO
  builds the shim/MOK-signed GRUB chain, but the kernel is loaded as an unsigned
  ELF through GRUB's `multiboot2` command. Stock GRUB 2.14 `shim_lock` rejects
  it (and OVMF's Secure Boot strict-NX relocator faults on the unpatched GRUB
  image). **Use Secure Boot OFF** for UEFI boots; unsigned OVMF UEFI works.
- A single `WARNING: Unhandled interrupt 0x0000002E` (IRQ14, legacy ATA primary)
  may appear once per boot in BIOS ATA/FAT logs. It is harmless: ATA PIO is
  polled and bounded and IRQ14 has no handler. It is never an interrupt storm.
- Some verification remains manual/deferred: re-testing the tagged ISO on the
  B450, 30-minute QEMU/hardware soaks, physical reboot/hotplug cycles, and
  legacy/CSM hardware boot. Real-hardware AHCI and USB mass-storage FAT access,
  ISO9660/ATAPI, ring-3 process execution, and network initialization are
  future work.

## Architecture and runtime model

AutismOS is a monolithic, single-address-space kernel that executes in x86-64
Long Mode. The kernel is an ELF64 executable linked at 1 MiB with a Multiboot2
header. GRUB (BIOS or UEFI) loads the kernel and a second Multiboot2 module
containing the initial ramdisk. A 32-bit entry trampoline in
`boot/bootloader.asm` installs a minimal identity map, enables PAE and Long
Mode, switches to a 64-bit stack, and calls `kmain`.

The kernel then installs its own GDT64/TSS64 with an IST fault stack, IDT64,
8259 PIC, and 1 kHz PIT timer; builds a 64-bit physical frame allocator and
4-level page tables from the Multiboot2 memory map; maps the framebuffer and
other MMIO uncached with full 64-bit addresses; and brings up the heap, input
pipeline, USB xHCI polling driver, desktop shell, and read-only VFS. The VFS
mounts a USTAR ramdisk module at `/` and, when a legacy ATA disk is present,
read-only FAT12/16/32 at `/mnt/fat`. Hardware interrupts and the polling main
loop drive input and redraw the desktop.

Kernel memory uses a single identity-mapped address space (RAM identity-mapped
with 2 MiB huge pages and 4 KiB edges/special ranges; MMIO mapped uncached).
Ring-3 selectors, syscall entry, and per-process data structures exist as
compile-time scaffolding, but runtime user-mode process loading is deferred.
Networking modules compile into the kernel but are not initialized at boot.
See [docs/architecture.md](docs/architecture.md) and
[docs/kernel.md](docs/kernel.md) for details.

## Repository layout

```text
AutismOS/
├── .github/workflows/   # CI build (main.yml) and tag release (release.yml)
├── asm/                 # 64-bit entry, exception/IRQ/syscall stubs, GDT/IDT loaders
├── boot/                # Multiboot2 trampoline, GRUB config, ELF64 linker script
├── docs/                # Architecture, kernel, drivers, building, style guide
├── drivers/
│   ├── audio/           # PC speaker
│   ├── input/           # PS/2 keyboard/mouse and input helpers
│   ├── network/         # RTL8139, Ethernet, ARP, IP, ICMP, TCP (not yet initialized)
│   ├── storage/         # ATA PIO read-only block driver
│   ├── usb/             # Polling xHCI USB HID keyboard/mouse driver
│   ├── video/           # Graphics backbuffer, framebuffer/VGA backends, UI/theme
│   └── timer.c          # PIT timer
├── include/             # Shared kernel and driver headers
├── kernel/
│   ├── arch/            # GDT, IDT, ISR, PIC, I/O ports, PCI
│   ├── core/            # Kernel entry, PMM/paging, heap, VMM, scheduler/tasks/processes
│   ├── fs/              # VFS, block-device registry, USTAR ramdisk, FAT, VFS demo
│   ├── graphics/        # Graphics server protocol scaffolding
│   ├── input/           # Central input manager
│   ├── ipc/             # IPC and shared memory scaffolding
│   ├── syscall/         # Syscall and user-mode scaffolding
│   └── ux/              # Desktop shell and boot UX
├── lib/                 # Freestanding string and graphics helpers
├── tools/               # Deterministic ramdisk packaging + fixture files
├── tools_build_dualboot_iso.sh  # BIOS + UEFI ISO builder used by CI
├── Makefile
└── LICENSE              # GPL v3
```

## Building

The build uses the host's native GCC in 64-bit mode (`-m64`), NASM in ELF64
mode, and GNU ld; no cross-compiler is required. Full prerequisites and options
are in [docs/building.md](docs/building.md).

On Ubuntu/Debian/WSL:

```bash
sudo apt update
sudo apt install build-essential nasm xorriso grub-pc-bin grub-common \
  mtools tar qemu-system-x86

# Extra tools needed by the dual-boot ISO script:
sudo apt install grub-efi-amd64-bin openssl sbsigntool shim-signed
```

Build a BIOS-only ISO with the kernel and deterministic initrd:

```bash
make clean && make
```

Build the CI artifact (one ISO with BIOS and UEFI boot paths):

```bash
bash tools_build_dualboot_iso.sh
```

Both produce `autismos.bin` and `autismos.iso` in the repository root. The
ramdisk fixture is generated at `build/initrd.tar`. `make clean` removes
`build/` (including generated MOK keys under `build/uefi/`), `isodir/`, and the
outputs.

## Running in QEMU

BIOS boot, with COM1 serial output on the terminal:

```bash
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d -serial stdio
```

UEFI boot with OVMF (Secure Boot **off**; install the `ovmf` package, path may
vary by distribution):

```bash
qemu-system-x86_64 -m 1024 -bios /usr/share/ovmf/OVMF.fd \
  -cdrom autismos.iso -boot d -serial stdio
```

USB xHCI keyboard and mouse input:

```bash
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d \
  -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 \
  -device usb-mouse,bus=xhci.0 -serial stdio
```

The guest renders its desktop at 1280x800 when a linear framebuffer is
available; add `-display gtk,zoom-to-fit=on` for a larger window. The ISO can
also be written to a USB drive for real hardware (verify the target device
first; B450 UEFI tested with Secure Boot off and DD-mode writing).

## Documentation

- [docs/README.md](docs/README.md) — documentation index
- [docs/architecture.md](docs/architecture.md) — boot flow, memory model, runtime
- [docs/kernel.md](docs/kernel.md) — kernel subsystems and internals
- [docs/drivers.md](docs/drivers.md) — hardware drivers and caveats
- [docs/building.md](docs/building.md) — toolchain, build/run, debugging
- [docs/style-guide.md](docs/style-guide.md) — code conventions

## Contributing

Open issues or pull requests on the repository. Verify changes with a clean
`make clean && make` (or `bash tools_build_dualboot_iso.sh`) before submitting,
and keep documentation in sync with behavior.

## License

GNU General Public License v3. See [LICENSE](LICENSE).
