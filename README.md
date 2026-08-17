# KripOSReborn

A hobby 32-bit operating system for i386, booted via multiboot2 (GRUB), with a
framebuffer console and a persistent ext2 filesystem on a raw ATA disk.

Built and tested on **Arch Linux**.

## Features

- **multiboot2 + framebuffer console** — 1920x1080x32, built-in 8x8 cp866 font,
  auto font scaling to fill the whole screen (VGA text mode 80x25 also works)
- **Shell** — `ls`, `cat`, `cd`, `mkdir`, `rm`, `echo`, `vim`/`edit`, `kripfetch`
  (ex-fastfetch, reads USER/HOST from /etc/sys.conf), `changelog`, `help`,
  `uptime`, `time`, tab-completion for filenames, command history with arrow
  keys, Ctrl+C / Ctrl+L
- **vim-style editor** — insert/normal modes, `:wq` to save, `.vimrc` support
  (`set number`, `set expandtab`, `set tabstop=N`, `set autoindent`)
- **Persistent ext2 filesystem** — everything survives reboot/poweroff
  (tested with a real poweroff + reboot cycle)
- **kripfetch** — rocket ASCII icon, OS/USER/HOST/KERNEL/RESOLUTION/SHELL/MEM/FS/
  DISK/UPTIME/CPU (CPUID, vendor + brand string)/GPU rows
- **tech-games** — Pong, Flappy Bird, Snake and **Paint** (PS/2 mouse + keyboard
  fallback WASD/arrows, 16-color palette, undo Ctrl+Z, save as BMP to the
  filesystem), fullscreen, cell-buffered rendering, ESC back to menu
- **PS/2 mouse driver** — IRQ12, polled API (`mouse_init/mouse_poll/mouse_get`)
- **TinyBASIC interpreter** — `basic` (interactive) or `basic <file>`:
  LET/PRINT/INPUT/IF..THEN/GOTO/GOSUB..RETURN/FOR..NEXT, integer expressions
  with comparison operators, SAVE/LOAD programs to the filesystem, ESC breaks
  runaway programs
- **Brainfuck interpreter** — `bf <file>`, 30000-cell tape, `.` prints,
  `,` reads the keyboard, ESC stops execution
- **Networking (NE2000 PCI)** — ARP/IP/ICMP/TCP stack: `ping`, `ftp` client
  (login, PASV, dir, get — files land on the ext2 filesystem), `ftpserv`
  (port 21, PASV data 21000+)
- **DOS subsystem** — 8086 interpreter (`dosemu.c`) + DOS API (`dos.c`,
  int 21h, MZ loader): run `.com`/`.exe` files with the `dos /path/file` command
- **Windows-like installer** — `install` command: MBR partition + GRUB +
  ready-made ext2 filesystem + /etc/sys.conf (user/password), boot the disk
  without the ISO afterwards
- **Boot color strip** — full-width bar with all 16 VGA colors right after
  the logo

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

Produces `KripOSReborn 1.0-DEV-7.iso` and `kernel.elf`. A fresh persistent disk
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
  mouse.c PS/2, timer.c, net.c ARP/IP/ICMP/TCP + NE2000, ftp.c client+server,
  install.c installer, settings.c /etc/sys.conf, dosemu.c 8086 interpreter,
  dos.c DOS API, ...)
- `boot/grub/grub.cfg` — GRUB menu source (multiboot2!)
- `tools/` — build helpers: `gen_logo.py`, `gen_font.py` + cp866 8x8 font
- `logo.txt`, `ascii-art.txt` — banner and fastfetch artwork

## Version history

- **1.0-DEV-7** — Paint: PS/2 mouse + keyboard fallback (WASD/arrows draw with
  Space/Enter, erase with Backspace), 16-color palette, undo Ctrl+Z, save as
  BMP, codename 'paint'
- **1.0-DEV-6** — installer progress bar (`[####..] NN%`), codename 'progress'
- **1.0-DEV-5** — DOS subsystem: 8086 interpreter + DOS API, run .com/.exe
  files, codename 'dos'
- **1.0-DEV-4** — networking: NE2000 (PCI), ARP/IP/ICMP/TCP, ping, ftp client,
  ftpserv, PS/2 mouse + Paint work started, codename 'network'
- **1.0-DEV-1** — Windows-like installer, kripfetch, /etc/sys.conf, LICENSE.txt,
  codename 'installer'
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