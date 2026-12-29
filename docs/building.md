# AutismOS — Building & Running

AutismOS is a 32-bit x86 (i686) freestanding kernel built with the distro's native GCC using `-m32`. It does **not** require an `i686-elf-gcc` cross-compiler.

## Prerequisites

### Ubuntu/Debian packages

For the BIOS-only `make` build:

```bash
sudo apt update
sudo apt install -y \
  build-essential \
  gcc-multilib \
  libc6-dev \
  libc6-dev-i386 \
  nasm \
  xorriso \
  grub-pc-bin \
  grub-common \
  mtools \
  qemu-system-x86
```

For the dual-boot BIOS + UEFI Secure Boot script (`tools_build_dualboot_iso.sh`), also install:

```bash
sudo apt install -y \
  grub-efi-amd64-bin \
  openssl \
  sbsigntool \
  shim-signed
```

The script needs the GRUB module directories and signed shim files shipped by these packages (defaults: `/usr/lib/grub/i386-pc`, `/usr/lib/grub/x86_64-efi`, `/usr/lib/shim`). It auto-detects the signed shim/MokManager filenames used by older and current Ubuntu releases.

### Toolchain notes

| Tool | Purpose |
|------|---------|
| `gcc` (with `-m32`) | C compiler (`gcc-multilib` provides 32-bit support) |
| `ld` | Linker from binutils |
| `nasm` | Assembler for `.asm` files |
| `make` | Build orchestration |
| `grub-file` / `grub-mkrescue` | GRUB Multiboot check and ISO creation (`grub-common`, `grub-pc-bin`) |
| `grub-mkimage` | BIOS and UEFI GRUB core images (`grub-pc-bin`, `grub-efi-amd64-bin`) |
| `xorriso` | ISO creation backend |
| `mtools` (`mformat`, `mmd`, `mcopy`) | FAT/ESP image creation for UEFI |
| `openssl`, `sbsign`, `sbverify` | MOK key generation, GRUB signing, signature verification |
| `shim-signed` | Microsoft-signed shim and MokManager binaries |
| `qemu-system-x86_64` / `qemu-system-i386` | Testing in QEMU (`qemu-system-x86`) |

### Windows (WSL)

On Windows, use WSL (Ubuntu) and follow the Ubuntu/Debian instructions above inside WSL:

```powershell
wsl --install -d Ubuntu
```

## Building

### BIOS-only build (`make`)

```bash
make
```

This will:

1. Assemble `.asm` sources with `nasm -f elf32` into `build/*.o`.
2. Compile `.c` sources with `gcc -m32 -std=gnu99 -Wall -Wextra -Werror -ffreestanding -fno-pie -fno-pic -fno-stack-protector` into `build/*.o`.
3. Link everything into `autismos.bin` using `boot/linker.ld`.
4. Verify the Multiboot header with `grub-file --is-x86-multiboot`.
5. Package `autismos.bin` and `boot/grub.cfg` into a BIOS-only `autismos.iso` with `grub-mkrescue`.

Compiler warnings are fatal (`-Werror`), and missing GRUB tools fail the build instead of being ignored.

### Dual-boot build (`tools_build_dualboot_iso.sh`)

This is the build used by GitHub Actions:

```bash
bash tools_build_dualboot_iso.sh
```

It runs `make`, then builds a single unified `autismos.iso` at the repo root that supports both BIOS and UEFI boot. The UEFI path uses the Secure Boot chain:

```text
firmware -> shimx64.efi (Microsoft-signed) -> grubx64.efi (signed with MOK) -> kernel (multiboot2)
```

Generated artifacts and staging are placed under `build/uefi/` (git-ignored by default), including:

| Path | Purpose |
|------|---------|
| `build/uefi/MOK.key` | MOK private key — keep private; reused to re-sign GRUB |
| `build/uefi/MOK.pem` / `MOK.der` | MOK certificate; `MOK.der` is also shipped in the ISO |
| `build/uefi/sbat.csv` | SBAT metadata embedded in GRUB |
| `build/uefi/shimx64.efi`, `mmx64.efi` | Signed shim and MokManager copied from the distro |
| `build/uefi/grubx64.efi` | MOK-signed UEFI GRUB image |
| `build/uefi/efi.img` | FAT EFI System Partition image |
| `build/uefi/isodir/` | ISO staging directory |

Configurable environment variables:

| Variable | Default | Purpose |
|----------|---------|---------|
| `OUT_DIR` | `build/uefi` | Directory for keys, staging, and EFI images |
| `MOK_EMAIL` | `ali@3lyly0.dev` | Email field in the generated MOK certificate |
| `SHIM_DIR` | `/usr/lib/shim` | Directory containing signed shim/MokManager |
| `GRUB_PC_DIR` | `/usr/lib/grub/i386-pc` | BIOS GRUB modules |
| `GRUB_EFI_DIR` | `/usr/lib/grub/x86_64-efi` | UEFI GRUB modules |
| `SHIM_EFI_SRC` / `MM_EFI_SRC` | auto-detected | Explicit signed shim/MokManager paths |

On first UEFI Secure Boot boot, MokManager asks you to enroll the MOK. Choose **Enroll key from disk** and select `mok.der` (present at the ISO root and on the EFI partition), then reboot.

### Clean build artifacts

```bash
make clean
```

This removes `build/`, `isodir/`, `autismos.bin`, and `autismos.iso`. Because it removes `build/`, it also deletes `build/uefi/MOK.key`; copy that key elsewhere first if you need to keep signing with the same MOK.

## Makefile variables

| Variable | Value | Purpose |
|----------|-------|---------|
| `CC` | `gcc` | C compiler |
| `LD` | `ld` | Linker |
| `NASM` | `nasm` | Assembler |
| `GRUB` | `grub-mkrescue` | BIOS ISO creation |
| `CC_FLAGS` | `-Iinclude -I/usr/include/x86_64-linux-gnu -m32 -std=gnu99 -Wall -Wextra -Werror -ffreestanding -fno-pie -fno-pic -fno-stack-protector` | C compile flags |
| `LD_FLAGS` | `-m elf_i386 -T boot/linker.ld -nostdlib -z noexecstack` | Link flags |
| `ASM_FLAGS` | `-f elf32` | NASM output format |

The `-I/usr/include/x86_64-linux-gnu` include path is for Ubuntu/Debian multiarch headers; override `INCLUDE`/`CC_FLAGS` on other distros if their 32-bit headers live elsewhere.

## Output files

| File | Description |
|------|-------------|
| `autismos.bin` | Linked Multiboot kernel binary |
| `autismos.iso` | Bootable ISO (BIOS-only from `make`; BIOS + UEFI/Secure Boot from `tools_build_dualboot_iso.sh`) |
| `build/` | Intermediate object files and dual-boot artifacts (`build/uefi/`) |

## Running

### In QEMU

BIOS boot:

```bash
qemu-system-x86_64 -cdrom autismos.iso \
  -device isa-debug-exit,iobase=0x8900,iosize=0x04
```

Larger window:

```bash
qemu-system-x86_64 -cdrom autismos.iso \
  -device isa-debug-exit,iobase=0x8900,iosize=0x04 \
  -display gtk,zoom-to-fit=on
```

`qemu-system-i386` works as well. Serial output from `print()`/`debug_print()` goes to COM1, so add `-serial stdio` to see boot logs in the terminal.

UEFI boot (install the `ovmf` package first; firmware path may vary):

```bash
qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -cdrom autismos.iso
```

Secure Boot firmware will prompt for MOK enrollment on first boot as described above.

### In VirtualBox

1. Create a new VM: Type = Other, Version = Other/Unknown (32-bit).
2. Memory: 64 MB or more; no hard disk needed.
3. Settings -> Storage -> Add optical drive -> select `autismos.iso`.
4. Start the VM. For UEFI, enable EFI in System settings and enroll the MOK when prompted.

### On real hardware (advanced)

1. Write `autismos.iso` to a USB drive:
   ```bash
   sudo dd if=autismos.iso of=/dev/sdX bs=4M status=progress
   ```
2. Boot from the USB drive.

> **Warning:** Running on real hardware is untested and risky. Use a machine you do not care about.

## Debugging tips

### Print debugging

- `print()` and `print_hex()` draw to the graphical screen and write to COM1.
- `debug_print()` and `debug_print_hex()` write to COM1 only; use `-serial stdio` in QEMU to view them.
- The xHCI driver on the desktop also shows a small status line at the top-left.

### QEMU monitor

Press `Ctrl+Alt+2` in QEMU to open the monitor console:

- `info registers` — show CPU registers
- `info mem` — show memory mappings
- `xp /16xw 0x100000` — examine memory at an address

### GDB remote debugging

```bash
# Terminal 1: start QEMU with a GDB stub and paused CPU
qemu-system-x86_64 -cdrom autismos.iso -s -S

# Terminal 2: connect GDB
gdb autismos.bin
(gdb) target remote :1234
(gdb) break kmain
(gdb) continue
```

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `grub-file` or `grub-mkrescue` fails during `make` | Install `grub-common` and `grub-pc-bin`; install `xorriso` and `mtools` as well |
| `tools_build_dualboot_iso.sh` stops at preflight | Install the dual-boot dependencies (`grub-efi-amd64-bin`, `openssl`, `sbsigntool`, `shim-signed`) and check `SHIM_DIR`/`GRUB_*_DIR` if your distro layout differs |
| Script cannot find signed shim/MokManager | Override `SHIM_EFI_SRC` and `MM_EFI_SRC`, or set `SHIM_DIR` to the directory containing them |
| UEFI boot shows MokManager | Enroll `mok.der` from the ISO using "Enroll key from disk" |
| QEMU exits immediately | Ensure `autismos.iso` exists in the current directory and was built successfully |
| Desktop looks tiny | The guest renders at 320x200; use `-display gtk,zoom-to-fit=on` or QEMU frontend scaling |
