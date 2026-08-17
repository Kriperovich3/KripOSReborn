; install_data_stub.asm - empty payload for the first-pass kernel
; (the payload contains the kernel itself, so pass 1 links with a stub)

global install_mbr
global install_core_img
global install_fs
global install_core_img_len
global install_fs_len

section .rodata
install_mbr: db 0
install_core_img: db 0
install_fs: db 0
install_core_img_len: dd 0
install_fs_len: dd 0