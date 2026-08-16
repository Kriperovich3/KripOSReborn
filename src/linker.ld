/* KripOSReborn - linker script: kernel ELF at 1 MB, multiboot first */

ENTRY(_start)

SECTIONS
{
    . = 1M;

    .multiboot2 : ALIGN(8) {
        KEEP(*(.multiboot2))
    }

    .multiboot : ALIGN(4) {
        KEEP(*(.multiboot))
    }

    .text : ALIGN(4) {
        *(.text)
        *(.text.*)
    }

    .rodata : ALIGN(4) {
        *(.rodata)
        *(.rodata.*)
    }

    .data : ALIGN(4) {
        *(.data)
        *(.data.*)
    }

    .bss : ALIGN(4) {
        *(COMMON)
        *(.bss)
        *(.bss.*)
    }

    /DISCARD/ : {
        *(.comment)
        *(.eh_frame)
        *(.note*)
    }
}
