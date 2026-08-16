# KripOSReborn

A hobby 32-bit operating system for i386, booted via multiboot2 (GRUB), with a
framebuffer console and a persistent ext2 filesystem on a raw ATA disk.

Built and tested on **Arch Linux**.

## Features

- **multiboot2 + framebuffer console** — 1920x1080x32, built-in 8x8 cp866 font,
  auto font scaling to fill the whole screen (VGA text mode 80x25 also works)
- **Shell** — `ls`, `cat`, `cd`, `mkdir`, `rm`, `echo`, `vim`/`edit`, `fastfetch`,
  `changelog`, `help`, `uptime`, `time`, tab-completion for filenames, command
  history with arrow keys, Ctrl+C / Ctrl+L
- **vim-style editor** — insert/normal modes, `:wq` to save, `.vimrc` support
  (`set number`, `set expandtab`, `set tabstop=N`, `set autoindent`)
- **Persistent ext2 filesystem** — everything survives reboot/poweroff
  (tested with a real poweroff + reboot cycle)
- **fastfetch** — rocket ASCII icon, OS/KERNEL/MEM/FS/DISK/UPTIME/CPU (CPUID,
  vendor + brand string)/GPU info
- **tech-games** — Pong, Flappy Bird and Snake, fullscreen, cell-buffered
  rendering, ESC back to menu
- **TinyBASIC interpreter** — `basic` (interactive) or `basic <file>`:
  LET/PRINT/INPUT/IF..THEN/GOTO/GOSUB..RETURN/FOR..NEXT, integer expressions
  with comparison operators, SAVE/LOAD programs to the filesystem, ESC breaks
  runaway programs
- **Brainfuck interpreter** — `bf <file>`, 30000-cell tape, `.` prints,
  `,` reads the keyboard, ESC stops execution
- **Boot color strip** — full-width bar with all 16 VGA colors right after
  the logo
- **fastfetch** — OS/KERNEL/RESOLUTION (framebuffer pixels)/SHELL/MEM/FS/DISK/
  UPTIME/CPU (CPUID)/GPU rows

## Dependencies (Arch)

```bash
sudo pacman -S base-devel nasm grub xorriso mtools python
# optional, for running in QEMU:
sudo pacman -S qemu-desktop gtk-vnc
```

## Build

```bash
./build.sh
```

Produces `KripOSReborn 0.9.1.iso` and `kernel.elf`. A fresh persistent disk
image (`disk.img`, 64 MB ext2) can be created with:

```bash
make disk.img
```

## Run

```bash
# graphical: QEMU with VNC (gvncviewer localhost:9)
make run

# headless: serial console in the terminal
make run-nogui
```

## Project layout

- `src/` — kernel (kernel.c, shell.c, editor.c, disk.c ATA-PIO, ext2fs.c, fs.c,
  screen.c VGA+fb, games.c, basic.c TinyBASIC, bf.c Brainfuck, keyboard.c US,
  timer.c, ...)
- `boot/grub/grub.cfg` — GRUB menu source (multiboot2!)
- `tools/` — build helpers: `gen_logo.py`, `gen_font.py` + cp866 8x8 font
- `logo.txt`, `ascii-art.txt` — banner and fastfetch artwork

## Version history

- **0.9.1** — color strip at boot, fastfetch RESOLUTION/KERNEL/SHELL rows
- **0.9** — TinyBASIC and Brainfuck interpreters (codename 'basic')
- **0.8.1** — changelog `<version>` command + codename 'apps'
- **0.8** — tech-games (pong / flappy / snake)
- **0.7.1** — fullscreen 1920x1080 instead of centered 1024x768
- **0.7** — Ventoy (EFI) boot: multiboot2 + framebuffer
- **0.6** — ext2 persistence, vimrc, fastfetch, tab-completion, CPUID/GPU in fastfetch
- **0.5 — 0.2** — early shell, VGA text mode, filesystem groundwork

## Credits

Inspired by the [x16-pros](https://github.com/PRoX2011/x16-PRos) project — thank you for
the motivation to write an OS from scratch. Built with GCC, NASM, GNU ld and GRUB.
