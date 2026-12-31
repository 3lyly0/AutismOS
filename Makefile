NASM = nasm

CC = gcc

LD = ld

GRUB = grub-mkrescue

LIB = lib
DRIVERS = drivers
KERNEL = kernel
ASM = asm
BUILD = build
BOOT = boot
INC = include
INCLUDE=-I$(INC) -I/usr/include/x86_64-linux-gnu

MKDIR= mkdir -p
CP = cp -f

RAMDISK_SCRIPT = tools/mkramdisk.sh
RAMDISK_FIXTURES = tools/ramdisk/hello.txt \
                   tools/ramdisk/etc/version \
                   tools/ramdisk/nested/file.txt \
                   tools/ramdisk/big.bin \
                   tools/ramdisk/empty/.gitkeep
INITRD_TAR = $(BUILD)/initrd.tar

ASM_FLAGS = -f elf64
CC_FLAGS = $(INCLUDE) -m64 -mcmodel=small -mno-red-zone -mgeneral-regs-only -std=gnu99 -ffreestanding -fno-pie -fno-pic -fno-stack-protector -fno-builtin -Wall -Wextra -Werror
LD_FLAGS = -m elf_x86_64 -z max-page-size=0x1000 -T $(BOOT)/linker.ld -nostdlib -z noexecstack


TARGET=autismos.bin
TARGET_ISO=autismos.iso
ISO_DIR=isodir


OBJECTS=$(BUILD)/bootloader.o $(BUILD)/load_gdt.o\
		$(BUILD)/load_idt.o $(BUILD)/exception.o $(BUILD)/irq.o $(BUILD)/syscall.o $(BUILD)/user_program_asm.o\
		$(BUILD)/io_ports.o $(BUILD)/string.o $(BUILD)/gdt.o $(BUILD)/idt.o $(BUILD)/isr.o $(BUILD)/8259_pic.o $(BUILD)/pci.o\
		$(BUILD)/keyboard.o $(BUILD)/mouse.o $(BUILD)/mouse_smooth.o $(BUILD)/input_manager.o $(BUILD)/input_queue.o $(BUILD)/memory.o $(BUILD)/kheap.o $(BUILD)/pmm.o $(BUILD)/vmm.o $(BUILD)/scheduler.o $(BUILD)/task.o $(BUILD)/process.o $(BUILD)/ipc.o $(BUILD)/shm.o\
		$(BUILD)/input.o\
		$(BUILD)/rtl8139.o $(BUILD)/ethernet.o $(BUILD)/arp.o $(BUILD)/ip.o $(BUILD)/icmp.o $(BUILD)/tcp.o\
		$(BUILD)/syscall_c.o $(BUILD)/usermode.o $(BUILD)/ux.o $(BUILD)/desktop.o $(BUILD)/kernel.o\
		$(BUILD)/video.o $(BUILD)/graphics.o $(BUILD)/ui.o $(BUILD)/boot_animation.o $(BUILD)/ata.o $(BUILD)/sound.o $(BUILD)/timer.o\
		$(BUILD)/gfx_server.o $(BUILD)/libgfx.o \
		$(BUILD)/usb_xhci.o \
		$(BUILD)/widget.o $(BUILD)/theme.o \
		$(BUILD)/vfs.o $(BUILD)/blockdev.o $(BUILD)/ramdisk.o $(BUILD)/fat.o $(BUILD)/vfs_demo.o \
		$(BUILD)/gfx_surface.o $(BUILD)/gfx_raster.o $(BUILD)/gfx_font.o $(BUILD)/gfx_selftest.o \
		$(BUILD)/gfx_alloc.o $(BUILD)/gfx_display.o $(BUILD)/gfx_scene.o \
		$(BUILD)/gfx_compositor.o $(BUILD)/gfx_frame.o \
		$(BUILD)/gfx_theme.o $(BUILD)/gfx_widget.o $(BUILD)/gfx_event.o \
		$(BUILD)/gfx_pointer.o $(BUILD)/gfx_cursor.o $(BUILD)/wm.o \
		$(BUILD)/app_registry.o $(BUILD)/file_manager.o $(BUILD)/sysmon.o


.PHONY: all clean probe64

all: $(BUILD) $(OBJECTS) $(INITRD_TAR)
	$(LD) $(LD_FLAGS) -o $(TARGET) $(OBJECTS)
	grub-file --is-x86-multiboot2 $(TARGET)
	$(MKDIR) $(ISO_DIR)/boot/grub
	$(CP) $(TARGET) $(ISO_DIR)/boot/
	$(CP) $(INITRD_TAR) $(ISO_DIR)/boot/initrd.tar
	$(CP) $(BOOT)/grub.cfg $(ISO_DIR)/boot/grub/
	$(GRUB) -o $(TARGET_ISO) $(ISO_DIR)
	rm -rf $(ISO_DIR)

clean:
	rm -rf $(BUILD) $(ISO_DIR) $(TARGET) $(TARGET_ISO)

$(BUILD):
	$(MKDIR) $(BUILD)

$(INITRD_TAR): $(RAMDISK_SCRIPT) $(RAMDISK_FIXTURES) | $(BUILD)
	bash $(RAMDISK_SCRIPT)

$(OBJECTS): | $(BUILD)




$(BUILD)/bootloader.o : $(BOOT)/bootloader.asm
	$(NASM) $(ASM_FLAGS) $(BOOT)/bootloader.asm -o $(BUILD)/bootloader.o

$(BUILD)/load_gdt.o : $(ASM)/load_gdt.asm
	$(NASM) $(ASM_FLAGS) $(ASM)/load_gdt.asm -o $(BUILD)/load_gdt.o

$(BUILD)/load_idt.o : $(ASM)/load_idt.asm
	$(NASM) $(ASM_FLAGS) $(ASM)/load_idt.asm -o $(BUILD)/load_idt.o

$(BUILD)/exception.o : $(ASM)/exception.asm
	$(NASM) $(ASM_FLAGS) $(ASM)/exception.asm -o $(BUILD)/exception.o

$(BUILD)/irq.o : $(ASM)/irq.asm
	$(NASM) $(ASM_FLAGS) $(ASM)/irq.asm -o $(BUILD)/irq.o

$(BUILD)/syscall.o : $(ASM)/syscall.asm
	$(NASM) $(ASM_FLAGS) $(ASM)/syscall.asm -o $(BUILD)/syscall.o

$(BUILD)/user_program_asm.o : $(ASM)/user_program.asm
	$(NASM) $(ASM_FLAGS) $(ASM)/user_program.asm -o $(BUILD)/user_program_asm.o





# Kernel core files
$(BUILD)/kernel.o : $(KERNEL)/core/kernel.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/kernel.c -o $(BUILD)/kernel.o

# Phase 5 GUI foundation
$(BUILD)/gfx_surface.o : $(KERNEL)/gui/gfx_surface.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_surface.c -o $(BUILD)/gfx_surface.o

$(BUILD)/gfx_raster.o : $(KERNEL)/gui/gfx_raster.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_raster.c -o $(BUILD)/gfx_raster.o

$(BUILD)/gfx_font.o : $(KERNEL)/gui/gfx_font.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_font.c -o $(BUILD)/gfx_font.o

$(BUILD)/gfx_selftest.o : $(KERNEL)/gui/gfx_selftest.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_selftest.c -o $(BUILD)/gfx_selftest.o

$(BUILD)/gfx_alloc.o : $(KERNEL)/gui/gfx_alloc.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_alloc.c -o $(BUILD)/gfx_alloc.o

$(BUILD)/gfx_display.o : $(KERNEL)/gui/gfx_display.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_display.c -o $(BUILD)/gfx_display.o

$(BUILD)/gfx_scene.o : $(KERNEL)/gui/gfx_scene.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_scene.c -o $(BUILD)/gfx_scene.o

$(BUILD)/gfx_compositor.o : $(KERNEL)/gui/gfx_compositor.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_compositor.c -o $(BUILD)/gfx_compositor.o

$(BUILD)/gfx_frame.o : $(KERNEL)/gui/gfx_frame.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_frame.c -o $(BUILD)/gfx_frame.o

$(BUILD)/gfx_theme.o : $(KERNEL)/gui/gfx_theme.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_theme.c -o $(BUILD)/gfx_theme.o

$(BUILD)/gfx_widget.o : $(KERNEL)/gui/gfx_widget.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_widget.c -o $(BUILD)/gfx_widget.o

$(BUILD)/gfx_event.o : $(KERNEL)/gui/gfx_event.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_event.c -o $(BUILD)/gfx_event.o

$(BUILD)/gfx_pointer.o : $(KERNEL)/gui/gfx_pointer.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_pointer.c -o $(BUILD)/gfx_pointer.o

$(BUILD)/gfx_cursor.o : $(KERNEL)/gui/gfx_cursor.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/gfx_cursor.c -o $(BUILD)/gfx_cursor.o

$(BUILD)/wm.o : $(KERNEL)/gui/wm.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/gui/wm.c -o $(BUILD)/wm.o

$(BUILD)/app_registry.o : $(KERNEL)/apps/app_registry.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/apps/app_registry.c -o $(BUILD)/app_registry.o

$(BUILD)/file_manager.o : $(KERNEL)/apps/file_manager.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/apps/file_manager.c -o $(BUILD)/file_manager.o

$(BUILD)/sysmon.o : $(KERNEL)/apps/sysmon.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/apps/sysmon.c -o $(BUILD)/sysmon.o

$(BUILD)/memory.o : $(KERNEL)/core/memory.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/memory.c -o $(BUILD)/memory.o

$(BUILD)/kheap.o : $(KERNEL)/core/kheap.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/kheap.c -o $(BUILD)/kheap.o

$(BUILD)/pmm.o : $(KERNEL)/core/pmm.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/pmm.c -o $(BUILD)/pmm.o

$(BUILD)/vmm.o : $(KERNEL)/core/vmm.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/vmm.c -o $(BUILD)/vmm.o

$(BUILD)/scheduler.o : $(KERNEL)/core/scheduler.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/scheduler.c -o $(BUILD)/scheduler.o

$(BUILD)/task.o : $(KERNEL)/core/task.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/task.c -o $(BUILD)/task.o

$(BUILD)/process.o : $(KERNEL)/core/process.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/core/process.c -o $(BUILD)/process.o

# Kernel architecture files
$(BUILD)/io_ports.o : $(KERNEL)/arch/io_ports.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/arch/io_ports.c -o $(BUILD)/io_ports.o

$(BUILD)/gdt.o : $(KERNEL)/arch/gdt.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/arch/gdt.c -o $(BUILD)/gdt.o

$(BUILD)/idt.o : $(KERNEL)/arch/idt.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/arch/idt.c -o $(BUILD)/idt.o

$(BUILD)/isr.o : $(KERNEL)/arch/isr.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/arch/isr.c -o $(BUILD)/isr.o

$(BUILD)/8259_pic.o : $(KERNEL)/arch/8259_pic.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/arch/8259_pic.c -o $(BUILD)/8259_pic.o

$(BUILD)/pci.o : $(KERNEL)/arch/pci.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/arch/pci.c -o $(BUILD)/pci.o

# Kernel IPC files
$(BUILD)/ipc.o : $(KERNEL)/ipc/ipc.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/ipc/ipc.c -o $(BUILD)/ipc.o

$(BUILD)/shm.o : $(KERNEL)/ipc/shm.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/ipc/shm.c -o $(BUILD)/shm.o

# Kernel syscall files
$(BUILD)/syscall_c.o : $(KERNEL)/syscall/syscall.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/syscall/syscall.c -o $(BUILD)/syscall_c.o

$(BUILD)/usermode.o : $(KERNEL)/syscall/usermode.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/syscall/usermode.c -o $(BUILD)/usermode.o

# Kernel UX files
$(BUILD)/ux.o : $(KERNEL)/ux/ux.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/ux/ux.c -o $(BUILD)/ux.o

$(BUILD)/desktop.o : $(KERNEL)/ux/desktop.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/ux/desktop.c -o $(BUILD)/desktop.o




# Input drivers
$(BUILD)/keyboard.o : $(DRIVERS)/input/keyboard.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/input/keyboard.c -o $(BUILD)/keyboard.o

$(BUILD)/mouse.o : $(DRIVERS)/input/mouse.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/input/mouse.c -o $(BUILD)/mouse.o

$(BUILD)/mouse_smooth.o : $(DRIVERS)/input/mouse_smooth.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/input/mouse_smooth.c -o $(BUILD)/mouse_smooth.o

$(BUILD)/input.o : $(DRIVERS)/input/input.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/input/input.c -o $(BUILD)/input.o

# Kernel input manager and IRQ-safe raw queue
$(BUILD)/input_manager.o : $(KERNEL)/input/input_manager.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/input/input_manager.c -o $(BUILD)/input_manager.o

$(BUILD)/input_queue.o : $(KERNEL)/input/input_queue.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/input/input_queue.c -o $(BUILD)/input_queue.o

# Video drivers
$(BUILD)/video.o : $(DRIVERS)/video/video.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/video/video.c -o $(BUILD)/video.o

$(BUILD)/graphics.o : $(DRIVERS)/video/graphics.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/video/graphics.c -o $(BUILD)/graphics.o

$(BUILD)/ui.o : $(DRIVERS)/video/ui.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/video/ui.c -o $(BUILD)/ui.o

$(BUILD)/boot_animation.o : $(DRIVERS)/video/boot_animation.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/video/boot_animation.c -o $(BUILD)/boot_animation.o

$(BUILD)/widget.o : $(DRIVERS)/video/widget.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/video/widget.c -o $(BUILD)/widget.o

$(BUILD)/theme.o : $(DRIVERS)/video/theme.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/video/theme.c -o $(BUILD)/theme.o

# Storage drivers
$(BUILD)/ata.o : $(DRIVERS)/storage/ata.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/storage/ata.c -o $(BUILD)/ata.o

# VFS core files
$(BUILD)/vfs.o : $(KERNEL)/fs/vfs.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/fs/vfs.c -o $(BUILD)/vfs.o

$(BUILD)/blockdev.o : $(KERNEL)/fs/blockdev.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/fs/blockdev.c -o $(BUILD)/blockdev.o

$(BUILD)/ramdisk.o : $(KERNEL)/fs/ramdisk.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/fs/ramdisk.c -o $(BUILD)/ramdisk.o

$(BUILD)/fat.o : $(KERNEL)/fs/fat.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/fs/fat.c -o $(BUILD)/fat.o

$(BUILD)/vfs_demo.o : $(KERNEL)/fs/vfs_demo.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/fs/vfs_demo.c -o $(BUILD)/vfs_demo.o

# Audio drivers
$(BUILD)/sound.o : $(DRIVERS)/audio/sound.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/audio/sound.c -o $(BUILD)/sound.o

# Timer driver
$(BUILD)/timer.o : $(DRIVERS)/timer.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/timer.c -o $(BUILD)/timer.o

# Network drivers
$(BUILD)/rtl8139.o : $(DRIVERS)/network/rtl8139.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/network/rtl8139.c -o $(BUILD)/rtl8139.o

$(BUILD)/ethernet.o : $(DRIVERS)/network/ethernet.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/network/ethernet.c -o $(BUILD)/ethernet.o

$(BUILD)/arp.o : $(DRIVERS)/network/arp.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/network/arp.c -o $(BUILD)/arp.o

$(BUILD)/ip.o : $(DRIVERS)/network/ip.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/network/ip.c -o $(BUILD)/ip.o

$(BUILD)/icmp.o : $(DRIVERS)/network/icmp.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/network/icmp.c -o $(BUILD)/icmp.o

$(BUILD)/tcp.o : $(DRIVERS)/network/tcp.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/network/tcp.c -o $(BUILD)/tcp.o


$(BUILD)/usb_xhci.o : $(DRIVERS)/usb/xhci.c
	$(CC) $(CC_FLAGS) -c $(DRIVERS)/usb/xhci.c -o $(BUILD)/usb_xhci.o

$(BUILD)/string.o : $(LIB)/string.c
	$(CC) $(CC_FLAGS) -c $(LIB)/string.c -o $(BUILD)/string.o

$(BUILD)/libgfx.o : $(LIB)/libgfx.c
	$(CC) $(CC_FLAGS) -c $(LIB)/libgfx.c -o $(BUILD)/libgfx.o

# Graphics server
$(BUILD)/gfx_server.o : $(KERNEL)/graphics/gfx_server.c
	$(CC) $(CC_FLAGS) -c $(KERNEL)/graphics/gfx_server.c -o $(BUILD)/gfx_server.o

# Standalone 64-bit long-mode boot probe (Step 1.2)
PROBE64_BIN = $(BUILD)/probe64.bin
PROBE64_ISO = $(BUILD)/probe64.iso
PROBE64_ISODIR = $(BUILD)/probe64_isodir

probe64: $(PROBE64_ISO)

$(BUILD)/probe64.o : $(BOOT)/probe64.asm | $(BUILD)
	$(NASM) $(ASM_FLAGS) $(BOOT)/probe64.asm -o $(BUILD)/probe64.o

$(PROBE64_BIN) : $(BUILD)/probe64.o $(BOOT)/linker64.ld
	$(LD) -m elf_x86_64 -z max-page-size=0x1000 -T $(BOOT)/linker64.ld -nostdlib -z noexecstack -o $(PROBE64_BIN) $(BUILD)/probe64.o
	grub-file --is-x86-multiboot2 $(PROBE64_BIN)

$(PROBE64_ISO) : $(PROBE64_BIN)
	rm -rf $(PROBE64_ISODIR)
	$(MKDIR) $(PROBE64_ISODIR)/boot/grub
	$(CP) $(PROBE64_BIN) $(PROBE64_ISODIR)/boot/probe64.bin
	printf 'set timeout=0\nset default=0\nmenuentry "AutismOS 64-bit probe" {\n\tmultiboot2 /boot/probe64.bin\n}\n' > $(PROBE64_ISODIR)/boot/grub/grub.cfg
	$(GRUB) -o $(PROBE64_ISO) $(PROBE64_ISODIR)
	rm -rf $(PROBE64_ISODIR)

