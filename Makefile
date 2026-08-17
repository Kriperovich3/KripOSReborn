# KripOSReborn - 32-bit OS build system
# targets: make iso, make run, make clean
# ISO is named by the OS version, e.g. "KripOSReborn 0.2.iso" (taken from common.h)

CC      = gcc
LD      = ld
ASM     = nasm
CFLAGS  = -m32 -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
          -mno-sse -mno-sse2 -mno-mmx -O2 -Wall -Wextra -std=gnu99 \
          -Isrc -Ibuild -MMD -MP
LDFLAGS = -m elf_i386 -T src/linker.ld
AFLAGS  = -f elf32

SRC_C = kernel.c screen.c string.c memory.c gdt.c idt.c timer.c \
        keyboard.c mouse.c serial.c disk.c fs.c ext2fs.c shell.c editor.c panic.c games.c \
        settings.c basic.c bf.c install.c net.c ftp.c dos.c dosemu.c
SRC_S = boot.asm idt.asm

OBJ = $(SRC_C:%.c=build/%.o) $(SRC_S:%.asm=build/%_asm.o)

-include $(OBJ:.o=.d)

# .d files are included above and contain rules, so the first rule in the
# file would otherwise become the default goal - force plain `make` to all
.DEFAULT_GOAL := all

ISO_DIR = iso
VERSION = $(shell sed -n 's/.*KERNEL_VERSION "KripOSReborn \([0-9.A-Za-z-]*\)".*/\1/p' src/common.h)
ISO = KripOSReborn\ $(VERSION).iso
DISK = disk.img
INSTALL_FS_SIZE = 8M

.PHONY: all iso run clean

all: $(ISO)

$(ISO): kernel.elf $(ISO_DIR)/boot/grub/grub.cfg $(ISO_DIR)/boot/kernel.elf
	grub-mkrescue -o $(ISO) $(ISO_DIR) 2>/dev/null

kernel.elf: $(OBJ) build/install_data_asm.o
	$(LD) $(LDFLAGS) -o $@ $(OBJ) build/install_data_asm.o

# ---- installer payload (embedded into the kernel via install_data.asm) ----
# GRUB stage1 (MBR boot code) + core.img (BIOS bootloader, reads /boot/grub
# from the ext2 partition) + a ready-made ext2 image with kernel.elf, grub.cfg
# and LICENSE.txt - the kernel installer writes all of this to the target disk.
# The payload contains the kernel itself, so the kernel is linked twice:
# pass 1 with an empty stub (kernel1.elf goes into the payload),
# pass 2 with the real payload embedded.

build/mbr.bin: | build
	cp /usr/lib/grub/i386-pc/boot.img $@

build/early.cfg: | build
	printf 'set root=hd0,msdos1\n' > $@

build/core.img: build/early.cfg | build
	grub-mkimage -O i386-pc -p '(hd0,msdos1)/boot/grub' -c build/early.cfg -o $@ biosdisk part_msdos ext2 multiboot2 normal configfile

build/grub.cfg: boot/grub/grub.cfg | build
	sed "s/KripOSReborn [0-9.A-Za-z-]*/KripOSReborn $(VERSION)/g" $< > $@

build/kernel1.elf: $(OBJ) build/install_data_stub.o
	$(LD) $(LDFLAGS) -o $@ $(OBJ) build/install_data_stub.o

build/install.fs: build/kernel1.elf build/grub.cfg LICENSE | build
	truncate -s $(INSTALL_FS_SIZE) $@
	mkfs.ext2 -q -b 4096 -F $@
	printf 'mkdir /boot\nmkdir /boot/grub\nmkdir /etc\nwrite build/kernel1.elf /boot/kernel.elf\nwrite build/grub.cfg /boot/grub/grub.cfg\nwrite LICENSE /LICENSE.txt\n' | debugfs -w -f - $@ >/dev/null 2>&1

build/install_data_asm.o: src/install_data.asm build/mbr.bin build/core.img build/install.fs
	$(ASM) $(AFLAGS) $< -o $@

build/install_data_stub.o: src/install_data_stub.asm | build
	$(ASM) $(AFLAGS) $< -o $@

build/kernel.o: build/logo.h
build/screen.o: build/font8x8.h

build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -c $< -o $@

build/logo.h: logo.txt tools/gen_logo.py | build
	python3 tools/gen_logo.py $< $@

build/font8x8.h: tools/cp866-8x8.psf tools/gen_font.py | build
	python3 tools/gen_font.py $< $@

build/kernel.o: build/logo.h
build/screen.o: build/font8x8.h

build/%_asm.o: src/%.asm | build
	$(ASM) $(AFLAGS) $< -o $@

$(ISO_DIR)/boot/kernel.elf: kernel.elf | $(ISO_DIR)/boot
	cp $< $@

$(ISO_DIR)/boot/grub/grub.cfg: build/grub.cfg | $(ISO_DIR)/boot/grub
	cp $< $@

$(ISO_DIR)/boot/grub:
	mkdir -p $@

$(ISO_DIR)/boot:
	mkdir -p $@

build:
	mkdir -p build

iso: $(ISO)

# real ext2 disk image for persistence (format: raw, like a flash drive)
$(DISK):
	truncate -s 64M $@
	mkfs.ext2 -q -b 4096 -F $@
	# demo structure so the OS boots into /home/kripos (no loop mounts needed)
	printf 'mkdir /home\nmkdir /home/kripos\nmkdir /etc\nwrite logo.txt /home/kripos/readme.txt\nwrite LICENSE /LICENSE.txt\nwrite sysconf.txt /etc/sys.conf\n' | debugfs -w -f - $@ >/dev/null 2>&1 || true

# QEMU user networking: guest = 10.0.2.15, host = 10.0.2.2,
# host port 2121 forwards to the guest's FTP server (port 21)
NETDEV = -netdev user,id=n0,hostfwd=tcp::2121-:21 -device ne2k_pci,netdev=n0

# graphical: QEMU + VNC client (gvncviewer from gtk-vnc) + persistent disk
# writethrough cache: writes hit the image file immediately (no data loss on kill)
run: $(ISO) $(DISK)
	qemu-system-i386 -cdrom $(ISO) -drive file=$(DISK),format=raw,cache=writethrough -m 64M $(NETDEV) -display vnc=:9 &
	sleep 1
	gvncviewer localhost:9

# no GUI: serial console in the terminal
run-nogui: $(ISO) $(DISK)
	qemu-system-i386 -cdrom $(ISO) -drive file=$(DISK),format=raw,cache=writethrough -m 64M $(NETDEV) -display none -serial stdio -boot order=dc

clean:
	rm -rf build kernel.elf $(ISO)
