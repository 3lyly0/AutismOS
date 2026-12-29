# AutismOS — TODO & Roadmap

> **Last updated:** December 2026
>
> This document tracks completed work and open tasks for AutismOS.
> Items marked `[x]` are done; `[ ]` are pending.
>
> **Build note:** AutismOS uses the distro `gcc` with `-m32` (no `i686-elf-gcc` cross-compiler). `make` produces `autismos.bin` and a BIOS-only `autismos.iso`; `bash tools_build_dualboot_iso.sh` produces the dual-boot (BIOS + UEFI Secure Boot) `autismos.iso` used by CI.

---

## Completed

### Build, CI, and documentation

- [x] Makefile builds with `gcc -m32`, `-Wall -Wextra -Werror`, `-fno-pie -fno-pic -fno-stack-protector`, `.PHONY`, and a parallel-safe `build/` prerequisite.
- [x] `make clean` removes build outputs (`build/`, `isodir/`, `autismos.bin`, `autismos.iso`).
- [x] `grub-file` and `grub-mkrescue` failures are no longer hidden.
- [x] `tools_build_dualboot_iso.sh`: dual-boot BIOS + UEFI Secure Boot ISO builder with preflight checks, keys/artifacts under `build/uefi/`, configurable `MOK_EMAIL`, and shim filename detection across Ubuntu releases.
- [x] `.gitignore` protects generated keys and build artifacts; `.gitattributes` enforces LF for `*.sh`.
- [x] GitHub Actions CI (`main.yml`) builds the dual-boot ISO and uploads `autismos-dualboot.iso`.
- [x] Tag-triggered release workflow (`release.yml`) builds on `v*` tags and attaches `autismos.iso` to a GitHub Release.
- [x] `README.md`, `TODO.md`, and `docs/building.md` updated for the current tree and build flow.

### Boot and kernel foundations

- [x] Multiboot 1 (BIOS) and Multiboot 2 (UEFI) entry paths.
- [x] GDT, IDT, ISR/exception dispatch, 8259 PIC, and PIT timer at 1000 Hz.
- [x] Physical memory manager, paging/virtual memory, and kernel heap (`kmalloc`/`kfree`).
- [x] Task/process/scheduler scaffolding, IPC and shared memory, ring-3 syscall entry (`int 0x80`), and user-mode switch scaffolding.
- [x] PCI helpers, ATA PIO sector helpers with a simple in-memory file table, and PC speaker beep.

### Input

- [x] PS/2 keyboard and mouse drivers.
- [x] Polling xHCI driver for USB HID boot-protocol keyboards and mice, sharing the PS/2 input pipeline.
- [x] Central input manager with event queue (overwrites oldest when full), listeners, and unified mouse state/clamping.

### Graphics and desktop

- [x] 320x200 8-bit software backbuffer, palette, bitmap font, and drawing primitives.
- [x] BIOS VGA Mode 13h backend and Multiboot2/UEFI linear framebuffer backend (24/32-bpp, scaled, mapping capped at 2560x1440).
- [x] Animated boot sequence.
- [x] Desktop shell with taskbar, start/launcher menu, and software cursor.
- [x] Window manager API with focus, z-order, drag, resize, maximize/restore, close, and per-window callbacks.
- [x] Theme and widget helpers; graphics server IPC protocol scaffolding.
- [x] Current global shortcuts: `Esc` (close/toggle launcher), `Win` (toggle launcher), `Tab` / `Alt+Tab` (cycle focus), `F10` (close focused window), `Alt+Q` (draw "Desktop paused" screen). Other keys are forwarded to the focused window callback.

### Networking and other drivers

- [x] RTL8139 polling driver, Ethernet, ARP, IPv4, ICMP echo, and minimal TCP modules compile into the kernel.
- [x] Note: these networking modules are not yet initialized by the boot/desktop flow.

---

## Open Work

### 1. Desktop applications and launcher

- [ ] Add real applications using `desktop_create_window()` and the content/key/mouse callbacks. No applications are bundled and no windows are created at boot.
- [ ] Populate the launcher menu with application entries and launch actions (currently status text only).
- [ ] Expand global shortcuts only as real actions are added; document the actual shortcut list in `README.md`.

### 2. Network integration

- [ ] Initialize the RTL8139/Ethernet/ARP/IP/ICMP/TCP modules from boot or an application.
- [ ] Expose ping/TCP/HTTP functionality in the UI or a shell; add DHCP/DNS later.

### 3. Storage and filesystem

- [ ] Persist the file table and implement a real filesystem (e.g. FAT12/16) with directory support.
- [ ] Add timeout/error handling to ATA waits and expose file operations through the UI or a shell.

### 4. Processes and user mode

- [ ] Complete scheduler/context switching and build out process creation.
- [ ] Implement ring-3 user programs, an ELF loader, syscall coverage, and address-space isolation.

### 5. Graphics, input, and testing

- [ ] Wire the graphics server IPC protocol into the desktop; finish the widget library.
- [ ] Add remaining input features (e.g. mouse wheel) and improve launcher/window keyboard navigation.
- [ ] Add automated QEMU smoke tests to CI and exercise both BIOS and UEFI boot paths.
- [ ] Bring `docs/architecture.md`, `docs/kernel.md`, and `docs/drivers.md` up to date with the current tree.

---

## Quick Reference — File Map

```text
AutismOS/
├── .github/workflows/   # main.yml (CI build), release.yml (tag releases)
├── .gitattributes       # LF line endings for *.sh
├── asm/                 # exception, irq, load_gdt, load_idt, syscall, user_program
├── boot/                # bootloader.asm, grub.cfg, linker.ld
├── docs/                # architecture, building, drivers, kernel, style-guide
├── drivers/
│   ├── audio/sound.c
│   ├── input/           # keyboard, mouse, mouse_smooth, input
│   ├── network/         # rtl8139, ethernet, arp, ip, icmp, tcp
│   ├── storage/disk.c
│   ├── usb/xhci.c
│   ├── video/           # video, graphics, ui, boot_animation, widget, theme
│   └── timer.c
├── include/             # headers for kernel, drivers, and libraries
├── kernel/
│   ├── arch/            # gdt, idt, isr, io_ports, 8259_pic, pci
│   ├── core/            # kernel, memory, pmm, vmm, kheap, scheduler, task, process
│   ├── graphics/gfx_server.c
│   ├── input/input_manager.c
│   ├── ipc/             # ipc, shm
│   ├── syscall/         # syscall, usermode
│   └── ux/              # ux, desktop
├── lib/                 # string, libgfx
├── Makefile
├── README.md
├── TODO.md
├── LICENSE
└── tools_build_dualboot_iso.sh
```

---

## Contributing

1. Pick an item from the earliest open section above.
2. Create a branch such as `feature/<short-name>` or `fix/<short-name>`.
3. Build and verify locally:
   ```bash
   make clean && make
   bash tools_build_dualboot_iso.sh
   ```
4. Test the ISO in QEMU:
   ```bash
   qemu-system-x86_64 -cdrom autismos.iso
   ```
5. Mark the item `[x]` when complete and commit with a clear message.
