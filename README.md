# AutismOS

AutismOS is a small educational operating system for learning bootloading, interrupts, memory management, device drivers, and GUI architecture on x86.

## Current Status

AutismOS boots into a pixel-based desktop shell. There are no bundled applications yet; the desktop provides the shell, window manager API, input handling, and drawing primitives that applications can build on.

### Desktop and graphics
- 320x200 8-bit software backbuffer with a 256-color palette, bitmap font, and drawing primitives.
- Two display backends:
  - BIOS/VGA Mode 13h (`320x200x256`).
  - Multiboot2/UEFI linear framebuffer (24/32-bpp), scaled from the 320x200 backbuffer; framebuffer mapping is capped at 2560x1440.
- Animated boot sequence.
- Desktop shell with taskbar, start/launcher menu, and software cursor.
- Window manager API: create/close/focus windows, click-to-focus, z-order, drag by title bar, resize from the lower-right grip, maximize/restore, close button, and per-window content/key/mouse callbacks (`desktop_create_window`, `desktop_move_window`, `desktop_resize_window`, `desktop_toggle_maximize`).
- Theme and widget helpers (`drivers/video/theme.c`, `drivers/video/widget.c`), plus graphics server IPC protocol scaffolding (`kernel/graphics/gfx_server.c`, `lib/libgfx.c`).
- No applications are bundled and no windows are created at boot.

### Input
- PS/2 keyboard and mouse drivers.
- Polling xHCI driver for USB HID boot-protocol keyboards and mice; USB reports are injected into the shared PS/2 input pipeline.
- Central input manager with event queue, listeners, and mouse state/sensitivity/smoothing settings.

### System
- Multiboot 1 (BIOS) and Multiboot 2 (UEFI) entry paths.
- GDT, IDT, ISR/exception handling, 8259 PIC, and PIT timer at 1000 Hz.
- Physical memory manager, paging/virtual memory, kernel heap (`kmalloc`/`kfree`), task/process/scheduler scaffolding, IPC/shared memory, ring-3 syscall entry (`int 0x80`), and user-mode scaffolding.
- ATA PIO disk helpers with a simple in-memory file table, PC speaker beep, and PCI helpers.
- Network stack modules in tree (RTL8139 polling driver, Ethernet, ARP, IPv4, ICMP echo, minimal TCP). They compile into the kernel but are not yet initialized by the boot/desktop flow.

## Building

AutismOS builds with the distro's native GCC using `-m32`; an `i686-elf-gcc` cross-compiler is not required. See [docs/building.md](docs/building.md) for full prerequisites, build details, and debugging tips.

### Ubuntu/Debian packages

For the BIOS-only `make` build:

```bash
sudo apt update
sudo apt install build-essential gcc-multilib libc6-dev libc6-dev-i386 \
  nasm xorriso grub-pc-bin grub-common mtools qemu-system-x86
```

Additional packages for the dual-boot Secure Boot script:

```bash
sudo apt install grub-efi-amd64-bin openssl sbsigntool shim-signed
```

### Build the BIOS-only ISO

```bash
make
```

This compiles and links `autismos.bin` and creates a BIOS-only `autismos.iso` with GRUB (`grub-file` + `grub-mkrescue`).

### Build the dual-boot (BIOS + UEFI/Secure Boot) ISO

```bash
bash tools_build_dualboot_iso.sh
```

This is the build used by CI. It produces `autismos.iso` at the repo root with both BIOS and UEFI boot paths. The UEFI path is the Secure Boot chain: Microsoft-signed `shim` -> `grubx64.efi` signed with a locally generated MOK key -> kernel loaded through GRUB multiboot2. Generated keys, EFI images, SBAT metadata, and staging live under `build/uefi/` (ignored by Git). On the first UEFI Secure Boot boot, enroll `mok.der` through MokManager.

Environment overrides: `OUT_DIR` (default `build/uefi`), `MOK_EMAIL` (default `ali@3lyly0.dev`), `SHIM_DIR`, `GRUB_PC_DIR`, `GRUB_EFI_DIR`, `SHIM_EFI_SRC`, and `MM_EFI_SRC`.

### Clean

```bash
make clean
```

`make clean` removes `build/`, `isodir/`, `autismos.bin`, and `autismos.iso`. Note that this also deletes `build/uefi/MOK.key`; back it up if you need to keep signing with the same key.

### Run in QEMU

BIOS boot:

```bash
qemu-system-x86_64 -cdrom autismos.iso \
  -device isa-debug-exit,iobase=0x8900,iosize=0x04
```

Add `-display gtk,zoom-to-fit=on` for a larger window. For UEFI testing, boot the same ISO with OVMF firmware (install `ovmf`, e.g. `-bios /usr/share/ovmf/OVMF.fd`). On Secure Boot firmware, complete MOK enrollment on first boot. Running on physical hardware is untested; use a machine you do not care about.

## Using the desktop

Mouse:

- Click the Start button to toggle the launcher menu.
- Click windows to focus them; drag title bars to move windows.
- Drag the lower-right grip to resize.
- Use the title-bar buttons to maximize/restore or close a window.
- Click taskbar buttons to focus open windows.

Keyboard shortcuts currently implemented:

- `Esc`: close the launcher if it is open, otherwise toggle it.
- `Win` key: toggle the launcher.
- `Tab` or `Alt+Tab`: cycle focus across open windows (`Ctrl+Tab` reaches the same handler).
- `F10`: close the focused window.
- `Alt+Q`: draw the "Desktop paused" screen.
- Other keys (`F1`-`F5`, `F12`, text, etc.) are forwarded to the focused window's `handle_key` callback; there are no default actions because no applications are bundled yet.

The launcher menu currently displays status text only; it does not list or launch applications.

## Repository layout

```text
AutismOS/
├── .github/workflows/   # CI build (main.yml) and tag release (release.yml)
├── .gitattributes       # LF line endings for *.sh
├── asm/                 # Exception/IRQ/syscall stubs, GDT/IDT loaders, user program stub
├── boot/                # bootloader.asm, grub.cfg, linker.ld
├── docs/                # Project documentation
├── drivers/
│   ├── audio/           # PC speaker
│   ├── input/           # keyboard, mouse, mouse_smooth, legacy input
│   ├── network/         # rtl8139, ethernet, arp, ip, icmp, tcp
│   ├── storage/         # ATA PIO disk helpers
│   ├── usb/             # xHCI polling driver (USB HID)
│   ├── video/           # video, graphics, ui, boot_animation, widget, theme
│   └── timer.c          # PIT timer
├── include/             # Shared headers
├── kernel/
│   ├── arch/            # gdt, idt, isr, io_ports, 8259_pic, pci
│   ├── core/            # kernel, memory, pmm, vmm, kheap, scheduler, task, process
│   ├── graphics/        # gfx_server.c
│   ├── input/           # input_manager.c
│   ├── ipc/             # ipc, shm
│   ├── syscall/         # syscall, usermode
│   └── ux/              # ux, desktop
├── lib/                 # string, libgfx
├── Makefile             # Build rules
├── TODO.md              # Roadmap and open work
├── tools_build_dualboot_iso.sh
└── LICENSE              # GPL v3
```

## Documentation

- [docs/README.md](docs/README.md): documentation index
- [docs/building.md](docs/building.md): prerequisites, build flows, running, debugging
- [docs/architecture.md](docs/architecture.md), [docs/kernel.md](docs/kernel.md), [docs/drivers.md](docs/drivers.md), [docs/style-guide.md](docs/style-guide.md)

Some older documents in `docs/` lag behind the current tree; `building.md` and `README.md` are the current build references.

## Contributing

Contributions are welcome. Open issues or submit pull requests, and verify changes with a clean build (`make clean && make` or `bash tools_build_dualboot_iso.sh`) before submitting.

## License

This project is licensed under the GNU General Public License (GPL) Version 3. See the [LICENSE](LICENSE) file for details.
