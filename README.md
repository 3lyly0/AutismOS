# AutismOS

AutismOS is a small freestanding operating system for learning how a real x86-64
machine boots and runs: firmware handoff, CPU modes and interrupts, physical and
virtual memory, device drivers, storage/filesystems, and a graphical desktop
environment. It is written in C and NASM, has no standard-library dependencies,
and runs directly on PC hardware or virtual machines without an underlying OS.

## Current baseline

The tree builds on the `v0.64-vfs-baseline` tag and includes the native
in-kernel desktop GUI. GRUB loads the kernel and a ramdisk through Multiboot2
on both BIOS and UEFI systems; the kernel brings up its own 64-bit page tables
and drivers, mounts the read-only USTAR ramdisk at `/` and (when a legacy ATA
disk is present) FAT12/16/32 at `/mnt/fat`, and runs a 1280x800x32 desktop made
of retained 32bpp surfaces:

- a dirty-rectangle compositor with 60 Hz frame pacing and zero presents while
  idle, plus a hardware-independent software cursor overlay;
- a retained widget/theme toolkit (`default-dark`, `default-light`,
  `high-contrast`; `F2` cycles themes), a window manager for up to 16 windows
  with drag, resize, maximize/restore, and close;
- **File Manager** (ramdisk `/` and `/mnt/fat`, text/hex previews capped at
  4096 bytes, listings capped at 256 entries) and **System/Debug Viewer**
  (Frame, Memory, Input, Windows, VFS, Display tabs, refresh, theme cycle);
- a budgeted page-contiguous GUI allocator with graceful refusal: if the 4 MiB
  shadow backbuffer cannot fit (for example `-m 16`), boot logs a clear
  `GUI disabled` line and continues without panic;
- a clean six-line boot status splash and serial-only selftest/storage/xHCI
  diagnostics, with xHCI HID boot-protocol selection and report-descriptor
  fallback parsing for real-hardware mice.

QEMU BIOS (`pc` and `q35`), OVMF UEFI, xHCI USB input, sparse 6 GiB (>4 GiB)
memory, low-memory `-m 256`, budget refusal, FAT12/16/32 File Manager runs, and
a 5-minute GUI soak are verified. UEFI desktop boot was also verified on an ASUS
TUF B450-PLUS II with Secure Boot disabled. See
[Verified results](#verified-results) for measured numbers.

### Known caveats

- **Secure Boot ON is not supported for booting the kernel.** The dual-boot ISO
  builds the shim/MOK-signed GRUB chain, but the kernel is loaded as an unsigned
  ELF through GRUB's `multiboot2` command. Stock GRUB 2.14 `shim_lock` rejects
  it (and OVMF's Secure Boot strict-NX relocator faults on the unpatched GRUB
  image). **Use Secure Boot OFF** for UEFI boots; unsigned OVMF UEFI works.
- A single `WARNING: Unhandled interrupt 0x0000002E` (IRQ14, legacy ATA primary)
  may appear once per boot in BIOS ATA/FAT logs. It is harmless: ATA PIO is
  polled and bounded and IRQ14 has no handler. It is never an interrupt storm.
- QEMU's 16-byte PS/2 queue drops large single relative mouse moves; the QMP
  scripts split long moves into chunks with sleeps before clicks/drags. This is
  a host test-harness constraint, not a desktop input defect.
- Some verification remains manual/deferred: re-testing the tagged ISO on the
  B450, 30-minute QEMU/hardware soaks, physical reboot/hotplug cycles, and
  legacy/CSM hardware boot. Real-hardware AHCI and USB mass-storage FAT access,
  ISO9660/ATAPI, FAT writes, ring-3 process execution, a userspace graphics
  service/protocol, and network initialization are future work.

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
other MMIO uncached with full 64-bit addresses; allocates the GUI shadow
backbuffer from a budgeted PMM-backed GUI allocator; and brings up the heap,
read-only VFS, input pipeline, USB xHCI polling driver, widget/theme toolkit,
window manager, apps, and desktop shell. The VFS mounts a USTAR ramdisk module
at `/` and, when a legacy ATA disk is present, read-only FAT12/16/32 at
`/mnt/fat`. Hardware interrupts only enqueue input events; the polling main
loop dispatches input, updates the retained scene, composites damaged
rectangles, and presents at up to 60 Hz (zero presents when idle).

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
│   ├── video/           # Legacy VGA fallback primitives and boot animation
│   └── timer.c          # PIT timer
├── include/             # Shared kernel and driver headers
├── kernel/
│   ├── apps/            # In-kernel File Manager, System/Debug Viewer, app registry
│   ├── arch/            # GDT, IDT, ISR, PIC, I/O ports, PCI
│   ├── core/            # Kernel entry, PMM/paging, heap, VMM, scheduler/tasks/processes
│   ├── fs/              # VFS, block-device registry, USTAR ramdisk, FAT, VFS demo
│   ├── gui/             # 32bpp surfaces, allocator, compositor, widgets, WM, cursor
│   ├── input/           # Central input manager
│   ├── ipc/             # IPC and shared memory scaffolding
│   ├── syscall/         # Syscall and user-mode scaffolding
│   └── ux/              # Desktop shell and boot UX
├── lib/                 # Freestanding string helpers
├── tools/               # Ramdisk/FAT fixture helpers, QMP harness and scripts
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

The guest renders its desktop at 1280x800 when a 32bpp linear framebuffer is
available; add `-display gtk,zoom-to-fit=on` for a larger window. Click the
taskbar start widget to launch File Manager or System/Debug Viewer; in the Start
menu, Up/Down move the selection and Enter launches the selected app; `F3` /
`Super+F` opens File Manager, `F4` / `Super+S` opens System/Debug Viewer, and
`F2` cycles themes. The ISO can also be written to a USB drive for real hardware (verify the
target device first; B450 UEFI tested with Secure Boot off and DD-mode writing).

### Automated QMP verification

Generate the deterministic FAT12/16/32 fixture disks and run the QMP matrix
(BIOS, xHCI, UEFI, File Manager on FAT12/16/32, low-memory, budget refusal, and
the 5-minute soak):

```bash
bash tools/make_gui_fixtures.sh

python3 tools/qmp_gui.py run --boot bios --name final-smoke-bios --script tools/qemu_scripts/final_smoke.qmp
python3 tools/qmp_gui.py run --boot xhci --name final-smoke-xhci --script tools/qemu_scripts/final_smoke.qmp
python3 tools/qmp_gui.py run --boot uefi --name final-smoke-uefi --script tools/qemu_scripts/final_smoke.qmp

FAT_IMAGE=build/fat12.img python3 tools/qmp_gui.py run --boot fat --name final-fm-fat12 --script tools/qemu_scripts/final_file_manager.qmp
FAT_IMAGE=build/fat16.img python3 tools/qmp_gui.py run --boot fat --name final-fm-fat16 --script tools/qemu_scripts/final_file_manager.qmp
FAT_IMAGE=build/fat32.img python3 tools/qmp_gui.py run --boot fat --name final-fm-fat32 --script tools/qemu_scripts/final_file_manager.qmp

python3 tools/qmp_gui.py run --boot bios --memory 256 --name lowmem --script tools/qemu_scripts/low_memory.qmp
python3 tools/qmp_gui.py run --boot bios --memory 16  --name budget-refusal --script tools/qemu_scripts/budget_refusal.qmp

FAT_IMAGE=build/fat32.img python3 tools/qmp_gui.py run --boot fat  --name soak-bios --script tools/qemu_scripts/soak_5m.qmp --timeout 600
FAT_IMAGE=build/fat32.img python3 tools/qmp_gui.py run --boot uefi --name soak-uefi --script tools/qemu_scripts/soak_5m.qmp --timeout 600
```

Each run writes `serial.log`, screenshots, and `final.ppm` under
`build/gui-tests/<name>/`. See [docs/building.md](docs/building.md#gui-verification-with-qmp)
for the script language, screenshot workflow, and expected serial markers.

## Verified results

Measured in QEMU 10.2.1 during the final GUI regression matrix (1280x800x32,
pitch 5120, shadow backbuffer 4,096,000 bytes / 1,000 pages; 1,024 MiB RAM
unless noted):

- **FPS/rendering:** startup desktop steady state logs `fps=60 avg_ms=16
  max_ms=17`; a solo rapid drag probe logged `fps=41 avg_ms=24 max_ms=220`;
  scripted/soak runs sit lower because the harness sleeps between generated
  input events. Idle desktop with no damage performs zero presents
  (`count-same` passes).
- **Memory/allocation:** 1 GiB budget `67108864` bytes (64 MiB), 256 MiB budget
  `33538048` bytes; boot baseline allocation `current=11530240` bytes
  (`2815` pages, `peak=11530240`, `allocs=20`, `fails=0`) for both 1 GiB and
  256 MiB. Open-window peak during the soak is `20332544` bytes and returns
  exactly to the boot baseline after closing both apps.
- **Budget refusal:** `--memory 16` clamps the budget to `2097152` bytes
  (`0x200000`); the 4,096,000-byte backbuffer is refused with
  `[gfx] backbuffer allocation failed width=1280 height=800 bytes=4096000 budget=2097152; GUI disabled`
  and `[gfx] alloc op=backbuffer-failed current=0 pages=0 peak=0 allocs=0 fails=1`.
- **Soak:** 5-minute mixed GUI soak passes on BIOS/FAT32 in 343.48 s (~5.7 min)
  and OVMF UEFI/FAT32 in 346.77 s (~5.8 min), with zero faults/allocation
  failures, no cursor trails, allocation baseline preserved across 30 resize
  round-trips and 20 titlebar round-trips, and zero presents while idle.

| Run | Result | Key evidence |
|-----|--------|--------------|
| `final-smoke-bios` | PASS | all selftests, app launch/tabs/themes, resize/drag/maximize/restore/close, alloc=baseline, idle zero presents |
| `final-smoke-xhci` | PASS | `[xHCI] ctrls=1 active=1 rdy=2 kbd=1 mse=1`, `[input] source=XHCI` |
| `final-smoke-uefi` | PASS | OVMF UEFI desktop with same lifecycle checks |
| `final-fm-fat12` | PASS | File Manager on FAT12 fixture (root/nested/etc, previews, 256-entry cap, fd reuse) |
| `final-fm-fat16` | PASS | same on FAT16 |
| `final-fm-fat32` | PASS | same on FAT32 |
| `lowmem` (`--memory 256`) | PASS | desktop/apps/resize/drag/close with reduced budget, alloc=baseline |
| `budget-refusal` (`--memory 16`) | PASS | graceful `GUI disabled`, `VFS: PASS`, `WM: selftest PASS`, no panic |
| `soak-bios` | PASS (343.48 s, ~5.7 min) | 34 FM navigation/preview cycles, 16 viewer tab cycles (each tab >=15 visits), 3 theme cycles, 10 refreshes, 30 resize round-trips, 20 titlebar drag round-trips, 8 fast drag pairs, no trails, peak=20332544, close current=11530240 (baseline), idle zero presents |
| `soak-uefi` | PASS (346.77 s, ~5.8 min) | same workload/evidence on OVMF UEFI/FAT32 (`backbuffer=0x900000`, peak=20332544, close current=11530240, idle zero presents) |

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
