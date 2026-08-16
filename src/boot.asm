; KripOSReborn - 32-bit kernel entry point (Multiboot)
; Loaded by GRUB, sets up GDT and jumps to kmain.
; Provides both a Multiboot1 and a Multiboot2 header:
;  - Multiboot2 (with a framebuffer tag) is preferred by GRUB and is what
;    makes the OS boot on real hardware / via Ventoy: GRUB then hands the
;    kernel a framebuffer, so no VGA text console is required
;    ("no console available for OS" is a GRUB2 error raised when the kernel
;     only accepts EGA text and the machine/Ventoy has no VGA text mode).

BITS 32

section .multiboot2
align 8
mb2_header_start:
    dd 0xE85250D6                     ; multiboot2 magic
    dd 0                              ; architecture: i386 protected mode
    dd mb2_header_end - mb2_header_start
    dd 0x100000000 - (0xE85250D6 + 0 + (mb2_header_end - mb2_header_start))
    ; framebuffer tag (optional flag bit 0): ask GRUB for a linear
    ; framebuffer 1920x1080x32 (native resolution of the dev laptop panel).
    ; The old fixed 1024x768 request was letterboxed and centered on the
    ; 1920x1080 panel instead of filling it; screen.c scales the font to
    ; fill whatever framebuffer GRUB provides. If unavailable GRUB picks
    ; the closest mode.
    align 8
    dw 5                              ; type: framebuffer
    dw 1                              ; flags: optional
    dd 20                             ; size
    dd 1920                           ; width
    dd 1080                           ; height
    dd 32                             ; depth
    ; end tag
    align 8
    dw 0                              ; type: end
    dw 0
    dd 8
mb2_header_end:

section .multiboot
align 4
    dd 0x1BADB002                    ; magic
    dd 0x00000003                    ; flags: page align, memory info
    dd -(0x1BADB002 + 0x00000003)    ; checksum
    dd 0                             ; header_addr
    dd 0                             ; load_addr
    dd 0                             ; load_end_addr
    dd 0                             ; bss_end_addr
    dd 0                             ; entry_addr

section .text

extern kmain
global _start

_start:
    cli
    ; set up a temporary stack
    mov esp, stack_top

    ; GRUB already installed a working flat GDT.
    ; Our own GDT is installed later by gdt_init() in C.

    ; clear direction flag
    cld

    ; push multiboot info pointer and magic
    push ebx
    push eax
    call kmain
    hlt

section .bss
align 16
stack_bottom:
    resb 16384
stack_top:

section .text

global __cpu_flush_gdt
__cpu_flush_gdt:
    mov eax, [esp + 4]     ; eax = pointer to GDT descriptor
    lgdt [eax]
    jmp 0x08:.flush
.flush:
    ret

global __cpu_set_ds
__cpu_set_ds:
    push ebp
    mov ebp, esp
    mov ax, [ebp + 8]
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    pop ebp
    ret