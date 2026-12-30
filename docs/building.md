# AutismOS — Building & Running

AutismOS targets **x86-64 Long Mode** and builds a freestanding ELF64 kernel
with the host's native GCC (`-m64`), NASM in ELF64 mode, and GNU ld. No
cross-compiler is required. Boot uses Multiboot2 only (BIOS and UEFI through
GRUB). The current baseline is `v0.64-vfs-baseline`.

## Prerequisites

### Ubuntu/Debian (or WSL)

For the standard `make` build:

```bash
sudo apt update
sudo apt install -y \
  build-essential \
  nasm \
  xorriso \
  grub-pc-bin \
  grub-common \
  mtools \
  tar \
  qemu-system-x86
```

For the dual-boot ISO script (`tools_build_dualboot_iso.sh`), also install:

```bash
sudo apt install -y \
  grub-efi-amd64-bin \
  openssl \
  sbsigntool \
  shim-signed
```

The dual-boot script needs GRUB's `i386-pc` and `x86_64-efi` module directories
and signed shim/MokManager files (defaults: `/usr/lib/grub/i386-pc`,
`/usr/lib/grub/x86_64-efi`, `/usr/lib/shim`). It auto-detects the shim and
MokManager filenames used by different Ubuntu releases.

### Toolchain notes

| Tool | Purpose |
|------|---------|
| `gcc` / `ld` | Compile `-m64` freestanding C and link ELF64 (`build-essential`) |
| `nasm` | Assemble 64-bit `.asm` sources (`-f elf64`) |
| `make` | Build orchestration |
| `grub-file` | Validate the Multiboot2 header (`--is-x86-multiboot2`) |
| `grub-mkrescue` | Build bootable BIOS/UEFI ISO images |
| `grub-mkimage` | Build BIOS/UEFI GRUB core images in the dual-boot script |
| `xorriso` | ISO backend for GRUB |
| `mtools` (`mformat`, `mmd`, `mcopy`) | FAT ESP image creation for UEFI |
| `openssl`, `sbsign`, `sbverify` | MOK key generation, GRUB signing, verification |
| `shim-signed` | Microsoft-signed shim and MokManager binaries |
| `qemu-system-x86_64` | Testing in QEMU (`qemu-system-x86`) |
| `ovmf` (optional) | UEFI testing firmware |

### Windows (WSL)

Use WSL (Ubuntu) and follow the Ubuntu/Debian steps inside WSL.

## Building

### Kernel + BIOS-only ISO (`make`)

```bash
make clean && make
```

This will:

1. Assemble `.asm` sources with `nasm -f elf64` into `build/*.o`.
2. Compile C sources with `gcc -m64 -mcmodel=small -mno-red-zone
   -mgeneral-regs-only -std=gnu99 -ffreestanding -fno-pie -fno-pic
   -fno-stack-protector -fno-builtin -Wall -Wextra -Werror` into `build/*.o`.
3. Package the tracked fixture files under `tools/ramdisk/` into a
   deterministic USTAR archive at `build/initrd.tar` with `tools/mkramdisk.sh`.
4. Link `autismos.bin` with `ld -m elf_x86_64 -z max-page-size=0x1000 -T
   boot/linker.ld -nostdlib -z noexecstack`.
5. Validate the Multiboot2 header with
   `grub-file --is-x86-multiboot2 autismos.bin`.
6. Build a BIOS-only `autismos.iso` with GRUB containing the kernel, ramdisk
   (`module2 /boot/initrd.tar initrd`), and `boot/grub.cfg`.

Compiler warnings are fatal (`-Werror`); missing GRUB tools fail the build.

### Dual-boot BIOS + UEFI ISO (`tools_build_dualboot_iso.sh`)

This is the build used by GitHub Actions (`main.yml`) and the release workflow:

```bash
bash tools_build_dualboot_iso.sh
```

It runs `make`, stages the kernel and `build/initrd.tar`, and produces a single
`autismos.iso` at the repository root with:

- BIOS El Torito boot (`grub-mkimage -O i386-pc-eltorito`),
- UEFI boot through a FAT ESP containing shim, MOK-signed GRUB, and the ISO
  payload (`multiboot2 /boot/autismos.bin`, `module2 /boot/initrd.tar initrd`).

The script also creates the Secure Boot chain artifacts under `build/uefi/`
(git-ignored):

| Path | Purpose |
|------|---------|
| `build/uefi/MOK.key` | MOK private key — keep private; reused to re-sign GRUB |
| `build/uefi/MOK.pem` / `MOK.der` | MOK certificate; `MOK.der` is shipped in the ISO root |
| `build/uefi/sbat.csv` | SBAT metadata embedded in GRUB |
| `build/uefi/shimx64.efi`, `mmx64.efi` | Signed shim and MokManager copied from the distro |
| `build/uefi/grubx64.efi` | MOK-signed UEFI GRUB image |
| `build/uefi/efi.img` | FAT EFI System Partition image |
| `build/uefi/isodir/` | ISO staging directory |

Configurable environment variables: `OUT_DIR` (default `build/uefi`),
`MOK_EMAIL` (default `ali@3lyly0.dev`), `SHIM_DIR`, `GRUB_PC_DIR`,
`GRUB_EFI_DIR`, `SHIM_EFI_SRC`, and `MM_EFI_SRC`.

> **Known Secure Boot limitation:** the signing chain builds and verifies
> (`sbverify` reports OK), but **Secure Boot ON cannot boot the kernel with
> stock GRUB 2.14**. The kernel is an unsigned ELF loaded via `multiboot2`, so
> GRUB's `shim_lock` rejects it; OVMF's Secure Boot strict-NX relocator also
> faults on the unpatched GRUB image. **Boot with Secure Boot OFF** (unsigned
> OVMF UEFI works). MOK enrollment is only useful for testing the shim/GRUB
> handoff until the kernel can be signed or the loader changed.

### Clean and optional probe

```bash
make clean
```

Removes `build/`, `isodir/`, `autismos.bin`, and `autismos.iso`. This also
deletes `build/uefi/MOK.key`; back it up if you need to keep the same signing
key.

`make probe64` builds a standalone Multiboot2 long-mode boot probe under
`build/` (not part of the main image).

### Makefile variables

| Variable | Value | Purpose |
|----------|-------|---------|
| `CC` | `gcc` | C compiler |
| `LD` | `ld` | Linker |
| `NASM` | `nasm` | Assembler |
| `GRUB` | `grub-mkrescue` | ISO creation |
| `CC_FLAGS` | `-Iinclude -I/usr/include/x86_64-linux-gnu -m64 -mcmodel=small -mno-red-zone -mgeneral-regs-only -std=gnu99 -ffreestanding -fno-pie -fno-pic -fno-stack-protector -fno-builtin -Wall -Wextra -Werror` | C compile flags |
| `LD_FLAGS` | `-m elf_x86_64 -z max-page-size=0x1000 -T boot/linker.ld -nostdlib -z noexecstack` | Link flags |
| `ASM_FLAGS` | `-f elf64` | NASM output format |

The `/usr/include/x86_64-linux-gnu` include path provides Debian/Ubuntu
freestanding header locations; override `INCLUDE` on other distros if needed.

## Output Files

| File | Description |
|------|-------------|
| `autismos.bin` | Linked ELF64 Multiboot2 kernel (`_start` entry, load address `0x100000`) |
| `build/initrd.tar` | Deterministic USTAR ramdisk fixture module |
| `autismos.iso` | Bootable ISO (BIOS-only from `make`; BIOS + UEFI from the dual-boot script) |
| `build/` | Intermediate objects, ramdisk, and dual-boot artifacts (`build/uefi/`) |

## Running

### QEMU: BIOS

```bash
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d -serial stdio
```

Add `-display gtk,zoom-to-fit=on` for a larger window. `qemu-system-i386` also
works for BIOS boot. Kernel diagnostics go to COM1 (`-serial stdio` or
`-serial file:build/qemu-bios.log`).

### QEMU: UEFI with OVMF (Secure Boot OFF)

Install `ovmf`; firmware paths vary by distribution. Simple `-bios` form:

```bash
qemu-system-x86_64 -m 1024 -bios /usr/share/ovmf/OVMF.fd \
  -cdrom autismos.iso -boot d -serial stdio
```

Or with 4 MiB pflash images (copy VARS first so it is writable):

```bash
cp /usr/share/OVMF/OVMF_VARS_4M.fd build/OVMF_VARS.fd
qemu-system-x86_64 -m 1024 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=build/OVMF_VARS.fd \
  -cdrom autismos.iso -boot d -serial stdio
```

Use non-Secure-Boot OVMF firmware; **do not enable Secure Boot** for the
current unsigned kernel.

### QEMU: xHCI USB keyboard and mouse

```bash
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d \
  -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 \
  -device usb-mouse,bus=xhci.0 -serial stdio
```

The serial log should show `USB: keyboard READY`, `USB: mouse READY`, and
`[xHCI] ctrls=1 active=1 rdy=2 kbd=1 mse=1`. QEMU monitor `device_del`/
`device_add` can test hot-unplug/replug.

### QEMU: FAT fixture disk (legacy IDE PIO)

```bash
# Example 64 MiB FAT32 image with the fixture files
dd if=/dev/zero of=build/fat32.img bs=1M count=64
mformat -i build/fat32.img -F ::
mmd -i build/fat32.img ::/etc
mmd -i build/fat32.img ::/nested
mmd -i build/fat32.img ::/empty
mcopy -i build/fat32.img tools/ramdisk/hello.txt ::/etc/hello.txt
mcopy -i build/fat32.img tools/ramdisk/big.bin ::/big.bin

qemu-system-x86_64 -m 1024 -hda build/fat32.img -cdrom autismos.iso \
  -boot d -serial stdio
```

The kernel mounts the disk read-only at `/mnt/fat` and logs `ATA: ata0m ...`,
`FAT32 mount ok`, the root listing, read checks, and error-path checks.

### Sparse 6 GiB test (>4 GiB memory)

The host may have less than 6 GiB RAM, so use a sparse memory backend. Create
an empty backing file and pass `prealloc=off`; QEMU only allocates touched
pages. For example:

```bash
truncate -s 6G build/sparse6g.bin
qemu-system-x86_64 -m 6G \
  -object memory-backend-file,id=mem,size=6G,mem-path=build/sparse6g.bin,prealloc=off \
  -machine pc,memory-backend=mem -cdrom autismos.iso -boot d \
  -serial file:build/qemu-6g.log -display none
```

Use `-machine q35` for the q35 variant and delete the temporary backing file
afterward. Logs should show `PMM: highest_addr` above 4 GiB, `total=free+used`,
`PAGING: ... enabled`, and `VFS: PASS` without page faults.

### Real hardware (advanced)

1. Verify the target device, then write `autismos.iso` directly (DD mode) to a
   USB drive:
   ```bash
   lsblk
   sudo dd if=autismos.iso of=/dev/sdX bs=4M status=progress conv=fsync && sync
   ```
2. Boot in UEFI mode with **Secure Boot OFF**.
3. The current baseline was verified booting UEFI to the desktop on an ASUS TUF
   B450-PLUS II (Secure Boot OFF, CSM off, DD-mode USB). Serial output was not
   captured because the board's COM1 header was not fitted.

> **Warning:** Writing to a USB device is destructive. Boot only on hardware
> you can recover. Manual B450 re-tests with the tagged ISO and physical
> hotplug/soak checks are deferred (see caveats below).

## Debugging

### Serial output and selftests

- `debug_print()` / `debug_print_hex64()` write COM1 only.
- `print()` writes both the graphical text output and COM1.
- Boot selftests print `VFS: selftest PASS`, `BLK: selftest PASS`, and
  `ramdisk: parser selftest PASS` / `ramdisk: VFS stat/open/read/readdir PASS`
  (when a ramdisk module is present). A VFS demo failure does not panic.
- FAT errors such as `FAT: mount failed` or `read=-EIO (chain error)` are
  expected negative-path diagnostics, not kernel faults.

### QEMU monitor

Use `Ctrl+Alt+2` (or `-monitor stdio`) for monitor commands:

- `info registers` — CPU registers.
- `info mem` — active page mappings (shows identity RAM and uncached MMIO).
- `xp /16gx 0x100000` — examine memory.
- `screendump build/screen.ppm` — capture the framebuffer.

### GDB remote debugging

```bash
# Terminal 1: start QEMU with GDB stub and paused CPU
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d -s -S

# Terminal 2
gdb autismos.bin
(gdb) target remote :1234
(gdb) break kmain
(gdb) continue
```

## Known Caveats and Deferred Validation

- **Secure Boot ON is unsupported:** use Secure Boot OFF for UEFI. The signing
  chain builds/verifies, but stock GRUB 2.14 `shim_lock` rejects the unsigned
  ELF kernel and OVMF's Secure Boot strict-NX relocator faults.
- **Harmless IRQ14 warning:** BIOS ATA/FAT boots can log one
  `WARNING: Unhandled interrupt 0x0000002E` (IRQ14, legacy ATA primary). ATA PIO
  is polled and bounded and IRQ14 has no handler, so this is harmless and never
  a storm; non-ATA/UEFI/soak logs are clean. Optional cleanup: mask IRQ14 or
  register a no-op handler.
- **Deferred/manual:** re-testing the `v0.64-vfs-baseline` ISO on the B450
  (UEFI and Legacy/CSM), 30-minute QEMU and real-hardware soaks, physical 5x
  warm/cold reboot and hotplug cycles. Real-hardware AHCI/USB-MSC FAT access,
  ISO9660/ATAPI, FAT writes, ring-3 process runtime, and networking
  initialization are future work.

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `grub-file`/`grub-mkrescue` fails in `make` | Install `grub-common`, `grub-pc-bin`, `xorriso`, `mtools` |
| Dual-boot script fails preflight | Install `grub-efi-amd64-bin`, `openssl`, `sbsigntool`, `shim-signed`; check `SHIM_DIR`/`GRUB_*_DIR` |
| Script cannot find shim/MokManager | Override `SHIM_EFI_SRC` and `MM_EFI_SRC`, or set `SHIM_DIR` |
| UEFI boot fails under Secure Boot | Disable Secure Boot in firmware/QEMU; the unsigned kernel cannot load under stock GRUB `shim_lock` |
| UEFI boot drops to GRUB/MOK prompt | Use non-Secure-Boot OVMF; MOK enrollment alone does not bypass the unsigned-kernel limitation |
| QEMU exits immediately | Ensure `autismos.iso` exists and the `-cdrom` path is correct |
| 6 GiB QEMU test fails to allocate memory | Use the sparse `memory-backend-file,prealloc=off` setup above |
| A single `Unhandled interrupt 0x0000002E` appears on BIOS ATA boot | Expected harmless IRQ14 warning; verify it appears only once and boot/read checks pass |
