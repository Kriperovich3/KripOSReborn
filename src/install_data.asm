; install_data.asm - installer payload embedded into the kernel image
; Contains: GRUB MBR boot code, GRUB core.img (BIOS stage2), and a
; ready-made ext2 filesystem image with the kernel and GRUB config.

section .rodata

global install_mbr
install_mbr: incbin "build/mbr.bin"

global install_core_img
install_core_img: incbin "build/core.img"

global install_fs
install_fs: incbin "build/install.fs"

global install_core_img_len
install_core_img_len: dd $ - install_core_img
global install_fs_len
install_fs_len: dd $ - install_fs