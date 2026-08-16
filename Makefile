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
        keyboard.c serial.c disk.c fs.c ext2fs.c shell.c editor.c panic.c games.c \
        basic.c bf.c
SRC_S = boot.asm idt.asm

OBJ = $(SRC_C:%.c=build/%.o) $(SRC_S:%.asm=build/%_asm.o)

-include $(OBJ:.o=.d)

# .d files are included above and contain rules, so the first rule in the
# file would otherwise become the default goal - force plain `make` to all
.DEFAULT_GOAL := all

ISO_DIR = iso
VERSION = $(shell sed -n 's/.*KERNEL_VERSION "KripOSReborn \([0-9.]*\)".*/\1/p' src/common.h)
ISO = KripOSReborn\ $(VERSION).iso
DISK = disk.img

.PHONY: all iso run clean

all: $(ISO)

$(ISO): kernel.elf $(ISO_DIR)/boot/grub/grub.cfg $(ISO_DIR)/boot/kernel.elf
	grub-mkrescue -o $(ISO) $(ISO_DIR) 2>/dev/null

kernel.elf: $(OBJ)
	$(LD) $(LDFLAGS) -o $@ $(OBJ)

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

$(ISO_DIR)/boot/grub/grub.cfg: boot/grub/grub.cfg | $(ISO_DIR)/boot/grub
	sed "s/KripOSReborn [0-9.]*)/KripOSReborn $(VERSION))/" $< > $@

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
	printf 'mkdir /home\nmkdir /home/kripos\nwrite logo.txt /home/kripos/readme.txt\n' | debugfs -w -f - $@ >/dev/null 2>&1 || true

# graphical: QEMU + VNC client (gvncviewer from gtk-vnc) + persistent disk
# writethrough cache: writes hit the image file immediately (no data loss on kill)
run: $(ISO) $(DISK)
	qemu-system-i386 -cdrom $(ISO) -drive file=$(DISK),format=raw,cache=writethrough -m 64M -display vnc=:9 &
	sleep 1
	gvncviewer localhost:9

# no GUI: serial console in the terminal
run-nogui: $(ISO) $(DISK)
	qemu-system-i386 -cdrom $(ISO) -drive file=$(DISK),format=raw,cache=writethrough -m 64M -display none -serial stdio -boot order=dc

clean:
	rm -rf build kernel.elf $(ISO)
