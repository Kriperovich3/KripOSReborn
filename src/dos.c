/* KripOSReborn - DOS compatibility layer.
 *
 * Port of the x16-PRos DOS emulation (COM/EXE loaders + DOS API INT 21h)
 * to KripOSReborn. Runs 16-bit .COM/.EXE programs on the built-in 8086
 * interpreter (dosemu.c) and routes DOS/BIOS services to the kernel:
 *   INT 21h - DOS API (console, files via FCB/ASCIIZ, date/time, vectors)
 *   INT 10h - video (teletype output, cursor, mode)
 *   INT 16h - keyboard
 *   INT 1Ah - RTC (read from CMOS)
 *   INT 20h - program exit
 *   INT 17h - printer (none), INT 33h - mouse (none)
 *
 * Usage: dos <file.com|file.exe>
 */

#include <string.h>
#include "common.h"
#include "dosemu.h"
#include "screen.h"
#include "keyboard.h"
#include "timer.h"
#include "fs.h"
#include "disk.h"
#include "string.h"

#define DOS_PSP_SEG  0x1000
#define DOS_MAX_SIZE (512 * 1024)
#define DOS_MAX_STEPS 400000000UL

/* 8-bit register halves */
#define AL()  (u8)(dos_cpu.ax & 0xFF)
#define AH()  (u8)(dos_cpu.ax >> 8)
#define CL()  (u8)(dos_cpu.cx & 0xFF)
#define CH()  (u8)(dos_cpu.cx >> 8)
#define DL()  (u8)(dos_cpu.dx & 0xFF)
#define DH()  (u8)(dos_cpu.dx >> 8)
#define BL()  (u8)(dos_cpu.bx & 0xFF)
#define BH()  (u8)(dos_cpu.bx >> 8)
#define setAL(v) do { dos_cpu.ax = (u16)((dos_cpu.ax & 0xFF00) | (v)); } while (0)
#define setAH(v) do { dos_cpu.ax = (u16)((dos_cpu.ax & 0x00FF) | ((v) << 8)); } while (0)
#define setCL(v) do { dos_cpu.cx = (u16)((dos_cpu.cx & 0xFF00) | (v)); } while (0)
#define setCH(v) do { dos_cpu.cx = (u16)((dos_cpu.cx & 0x00FF) | ((v) << 8)); } while (0)
#define setDL(v) do { dos_cpu.dx = (u16)((dos_cpu.dx & 0xFF00) | (v)); } while (0)
#define setDH(v) do { dos_cpu.dx = (u16)((dos_cpu.dx & 0x00FF) | ((v) << 8)); } while (0)
#define setBL(v) do { dos_cpu.bx = (u16)((dos_cpu.bx & 0xFF00) | (v)); } while (0)
#define setBH(v) do { dos_cpu.bx = (u16)((dos_cpu.bx & 0x00FF) | ((v) << 8)); } while (0)

static int dos_exit_code = 0;
static int dos_last_code = 0;
static int dos_last_type = 0;
static u16 dos_dta_seg = DOS_PSP_SEG;
static u16 dos_dta_off = 0x80;
static u16 dos_pending_key = 0;   /* AX (AH=scancode, AL=char) from INT16h AH=1 */
static int  dos_pending = 0;
static char dos_arg_tail[128];
static int  dos_in_program = 0;

void dos_int20(void);

/* ---- CMOS RTC ---- */
static u8 cmos_read(u8 reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static u8 bcd_to_bin(u8 v)
{
    return (u8)(((v >> 4) & 0xF) * 10 + (v & 0xF));
}

/* ---- keyboard: KripOS events -> DOS char/scancode ---- */
static u8 ascii_scancode(char c)
{
    static const char *rows[] = {
        "1234567890-=", "qwertyuiop[]", "asdfghjkl;'`", "\\zxcvbnm,./",
    };
    static const u8 row_sc[] = { 0x02, 0x10, 0x1E, 0x2B };
    int r, i;
    for (r = 0; r < 4; r++)
        for (i = 0; rows[r][i]; i++)
            if (c == rows[r][i]) return (u8)(row_sc[r] + i);
    if (c >= 'A' && c <= 'Z') return (u8)(0x1E + (c - 'A'));
    if (c >= 'a' && c <= 'z') return (u8)(0x1E + (c - 'a'));
    switch (c) {
    case ' ': return 0x39;
    case '\t': return 0x0F;
    case '\r': return 0x1C;
    case '\b': return 0x0E;
    case '\x1B': return 0x01;
    case '-': return 0x0C;
    case '=': return 0x0D;
    case '[': return 0x1A;
    case ']': return 0x1B;
    case ';': return 0x27;
    case '\'': return 0x28;
    case '`': return 0x29;
    case '\\': return 0x2B;
    case ',': return 0x33;
    case '.': return 0x34;
    case '/': return 0x35;
    default: return 0;
    }
}

static u8 krip_key_scancode(u8 key)
{
    switch (key) {
    case KEY_UP: return 0x48;
    case KEY_DOWN: return 0x50;
    case KEY_LEFT: return 0x4B;
    case KEY_RIGHT: return 0x4D;
    case KEY_HOME: return 0x47;
    case KEY_END: return 0x4F;
    case KEY_PGUP: return 0x49;
    case KEY_PGDN: return 0x51;
    case KEY_INSERT: return 0x52;
    case KEY_DEL: return 0x53;
    case KEY_F1: return 0x3B;
    case KEY_F2: return 0x3C;
    case KEY_F3: return 0x3D;
    case KEY_F4: return 0x3E;
    case KEY_F5: return 0x3F;
    case KEY_F6: return 0x40;
    case KEY_F7: return 0x41;
    case KEY_F8: return 0x42;
    case KEY_F9: return 0x43;
    case KEY_F10: return 0x44;
    case KEY_F11: return 0x85;
    case KEY_F12: return 0x86;
    case KEY_ESC: return 0x01;
    case KEY_ENTER: return 0x1C;
    case KEY_BACKSPACE: return 0x0E;
    case KEY_TAB: return 0x0F;
    default: return 0;
    }
}

/* blocking read, returns DOS AX (AL=char, AH=scancode) */
static u16 dos_kbd_read(void)
{
    if (dos_pending) {
        u16 k = dos_pending_key;
        dos_pending = 0;
        return k;
    }
    for (;;) {
        if (kbd_has_event()) {
            key_event_t e = kbd_get_event();
            if (e.released) continue;
            if (e.ch) return (u16)(ascii_scancode(e.ch) << 8) | (u8)e.ch;
            if (e.key) return (u16)krip_key_scancode(e.key);
        }
        cpu_halt();
    }
}

/* non-blocking check: returns 1 + key in AX if available */
static int dos_kbd_peek(u16 *ax)
{
    if (dos_pending) {
        *ax = dos_pending_key;
        return 1;
    }
    if (!kbd_has_event()) return 0;
    key_event_t e = kbd_get_event();
    if (e.released) return 0;
    if (e.ch) { *ax = (u16)(ascii_scancode(e.ch) << 8) | (u8)e.ch; return 1; }
    if (e.key) { *ax = (u16)krip_key_scancode(e.key); return 1; }
    return 0;
}

static void dos_kbd_flush(void)
{
    while (kbd_has_event()) kbd_get_event();
    dos_pending = 0;
}

/* ESC / Ctrl+C aborts a running program (from the interpreter loop) */
static int dos_check_break(void)
{
    if (!kbd_has_event()) return 0;
    key_event_t e = kbd_get_event();
    if (e.released) return 0;
    if (e.key == KEY_ESC) return 1;
    if ((e.mods & KEYMOD_CTRL) && (e.ch == 'c' || e.ch == 'C')) return 1;
    return 0;
}

/* ---- guest memory helpers ---- */
static u32 ds_dx(void)    { return dos_pt(dos_cpu.ds, dos_cpu.dx); }
static u32 es_bp(void)    { return dos_pt(dos_cpu.es, dos_cpu.bp); }

/* copy a $-terminated string from DS:DX into a local buffer */
static void dos_get_asciiz(u32 addr, char *out, int max)
{
    int i = 0;
    while (i < max - 1) {
        u8 c = dos_rd8(addr + i);
        if (c == 0) break;
        out[i++] = (char)c;
    }
    out[i] = 0;
}

/* FCB at DS:DX -> "name.ext" path (port of x16-PRos fcb_to_path_buffer) */
static void fcb_path(char *out, int max)
{
    u32 fcb = ds_dx();
    int o = 0, i;
    for (i = 1; i < 9; i++) {
        u8 c = dos_rd8(fcb + i);
        if (c == ' ' || c == 0) break;
        if (o < max - 2) out[o++] = (char)c;
    }
    for (i = 9; i < 12; i++) {
        u8 c = dos_rd8(fcb + i);
        if (c == ' ' || c == 0) break;
        if (i == 9) out[o++] = '.';
        if (o < max - 2) out[o++] = (char)c;
    }
    out[o] = 0;
}

/* FCB2 (rename target) is at DS:DX+16: drive byte at +16, name at +17-27 */
static void fcb2_path(char *out, int max)
{
    u32 fcb = ds_dx() + 16;
    int o = 0, i;
    for (i = 1; i < 9; i++) {
        u8 c = dos_rd8(fcb + i);
        if (c == ' ' || c == 0) break;
        if (o < max - 2) out[o++] = (char)c;
    }
    for (i = 9; i < 12; i++) {
        u8 c = dos_rd8(fcb + i);
        if (c == ' ' || c == 0) break;
        if (i == 9) out[o++] = '.';
        if (o < max - 2) out[o++] = (char)c;
    }
    out[o] = 0;
}

/* DOS packed date/time (for FCB fields) */
static u16 dos_packed_date(void)
{
    u8 y = bcd_to_bin(cmos_read(0x09));
    u8 m = bcd_to_bin(cmos_read(0x08));
    u8 d = bcd_to_bin(cmos_read(0x07));
    return (u16)(((y + 2000 - 1980) << 9) | (m << 5) | d);
}

static u16 dos_packed_time(void)
{
    u8 h = bcd_to_bin(cmos_read(0x04));
    u8 m = bcd_to_bin(cmos_read(0x02));
    u8 s = bcd_to_bin(cmos_read(0x00));
    return (u16)((h << 11) | (m << 5) | (s / 2));
}

/* fill FCB fields after successful open/create (x16-PRos port) */
static void fcb_fill_open(u32 fcb, i32 entry)
{
    dos_wr16(fcb + 0x0C, 0);                 /* current block */
    dos_wr16(fcb + 0x0E, 128);               /* record size */
    dos_wr16(fcb + 0x10, (u16)fs_entry_size(entry));
    dos_wr16(fcb + 0x12, (u16)(fs_entry_size(entry) >> 16));
    dos_wr16(fcb + 0x14, dos_packed_date());
    dos_wr16(fcb + 0x16, dos_packed_time());
    dos_wr8(fcb + 0x20, 0);                  /* current record */
}

/* ---- INT 10h (video) ---- */
static void int10(void)
{
    switch (AH() & 0xFF) {
    case 0x00:   /* set video mode: accepted, no-op */
        break;
    case 0x01:   /* set cursor shape */
        break;
    case 0x02:   /* set cursor position: DH=row, DL=col */
        if (DH() < 255 && DL() < 255)
            screen_set_cursor((u8)DL(), (u8)DH());
        break;
    case 0x03: { /* get cursor position */
        u8 x, y;
        screen_get_cursor(&x, &y);
        setDH(y);
        setDL(x);
        dos_cpu.cx = 0;
        break;
    }
    case 0x06:   /* scroll up: no-op */
    case 0x07:
        break;
    case 0x09:   /* write char/attr at cursor, CX times */
    case 0x0A: {
        u32 n = dos_cpu.cx;
        u8 c = (u8)AL();
        screen_set_color((u8)(BL() & 0x0F));
        while (n--) screen_putchar((char)c);
        break;
    }
    case 0x0C:   /* pixel: no-op */
    case 0x0D:
        break;
    case 0x0E: { /* teletype: AL=char, BL=color */
        screen_set_color((u8)(BL() & 0x0F));
        screen_putchar((char)AL());
        break;
    }
    case 0x0F:   /* get mode */
        setAL(3);      /* color text 80x25 */
        setAH(80);
        setBH(0);
        break;
    case 0x13: { /* write string: ES:BP, CX len, BL attr, AL=0/1 */
        u32 n = dos_cpu.cx;
        u32 p = es_bp();
        screen_set_color((u8)(BL() & 0x0F));
        while (n--) {
            char c = (char)dos_rd8(p++);
            if (c == '\r' || c == '\n' || c == '\t' || c == '\b') screen_putchar(c);
            else screen_putchar(c);
        }
        break;
    }
    default:
        break;
    }
}

/* ---- INT 16h (keyboard) ---- */
static void int16(void)
{
    u16 k;
    switch (AH() & 0xFF) {
    case 0x00:   /* read char (wait) */
    case 0x10:
        dos_cpu.ax = dos_kbd_read();
        break;
    case 0x01:   /* check buffer */
    case 0x11:
        if (dos_kbd_peek(&k)) {
            if (!dos_pending) { dos_pending_key = k; dos_pending = 1; }
            dos_cpu.ax = k;
            dos_cpu.flags &= (u16)~0x40;   /* ZF = 0: char available */
        } else {
            dos_cpu.flags |= 0x40;         /* ZF = 1 */
            dos_cpu.ax = 0;
        }
        break;
    case 0x02:   /* get shift state */
        setAL(0);
        break;
    default:
        break;
    }
}

/* ---- INT 1Ah (RTC) ---- */
static void int1a(void)
{
    switch (AH() & 0xFF) {
    case 0x00: { /* get ticks: CX:DX, AL=0 (not midnight) */
        u32 t = (u32)timer_get_ticks();
        dos_cpu.cx = (u16)(t >> 16);
        dos_cpu.dx = (u16)t;
        setAL(0);
        break;
    }
    case 0x02: { /* get time (BCD): CH=hour, CL=min, DH=sec, DL=1/100s */
        setCH(cmos_read(0x04));
        setCL(cmos_read(0x02));
        setDH(cmos_read(0x00));
        setDL(0);
        break;
    }
    case 0x04: { /* get date (BCD): CL=year, CH=century, DH=month, DL=day */
        setCL(cmos_read(0x09));
        setCH(cmos_read(0x32));   /* century */
        setDH(cmos_read(0x08));
        setDL(cmos_read(0x07));
        break;
    }
    default:
        break;
    }
}

/* ---- INT 17h (printer): no printer present ---- */
static void int17(void)
{
    setAH(0x01);   /* timeout */
    setAL((u8)AL());   /* data not written */
}

/* ---- INT 33h (mouse): not present ---- */
static void int33(void)
{
    dos_cpu.ax = 0;
}

/* ---- INT 21h (DOS API) ---- */
static void int21(void)
{
    u8 ah = (u8)AH();
    switch (ah) {

    /* 00h: terminate */
    case 0x00:
        dos_int20();
        break;

    /* 01h: read char with echo */
    case 0x01: {
        u16 k = dos_kbd_read();
        dos_cpu.ax = k;
        screen_putchar((char)(k & 0xFF));
        break;
    }

    /* 02h: write char (DL) */
    case 0x02:
        screen_putchar((char)DL());
        break;

    /* 03h/04h: COM1 - not available */
    case 0x03:
        setAL(0);
        break;
    case 0x04:
        break;

    /* 05h: print char to printer */
    case 0x05:
        break;

    /* 06h: direct console I/O */
    case 0x06:
        if (DL() == 0xFF) {
            u16 k;
            if (dos_kbd_peek(&k)) {
                if (!dos_pending) { dos_pending_key = k; dos_pending = 1; }
                dos_cpu.ax = k;
                dos_cpu.flags &= (u16)~0x40;
            } else {
                setAL(0);
                dos_cpu.flags |= 0x40;
            }
        } else {
            screen_putchar((char)DL());
        }
        break;

    /* 07h/08h: read char without echo */
    case 0x07:
    case 0x08:
        dos_cpu.ax = dos_kbd_read();
        break;

    /* 09h: print $-terminated string (DS:DX) */
    case 0x09: {
        u32 p = ds_dx();
        u32 n = 0;
        for (;;) {
            u8 c = dos_rd8(p++);
            if (c == '$' || n++ >= 0xFFFF) break;
            screen_putchar((char)c);
        }
        break;
    }

    /* 0Ah: buffered keyboard input */
    case 0x0A: {
        u32 buf = ds_dx();
        u8 max = dos_rd8(buf);
        u8 count = 0;
        for (;;) {
            u16 k = dos_kbd_read();
            u8 c = (u8)(k & 0xFF);
            if (c == '\r') break;
            if (c == '\b') {
                if (count) {
                    count--;
                    screen_write("\b \b");
                }
                continue;
            }
            if (count >= max) continue;
            dos_wr8(buf + 2 + count, c);
            count++;
            screen_putchar((char)c);
        }
        dos_wr8(buf + 2 + count, '\r');
        dos_wr8(buf + 1, count);
        screen_write("\n");
        break;
    }

    /* 0Bh: check input available */
    case 0x0B: {
        u16 k;
        setAL(dos_kbd_peek(&k) ? 0xFF : 0);
        break;
    }

    /* 0Ch: flush and read */
    case 0x0C: {
        u8 sub = (u8)AL();
        dos_kbd_flush();
        if (sub == 0x01 || sub == 0x06 || sub == 0x07 || sub == 0x08) {
            setAH(sub);
            setAL(0);
            if (sub == 0x06) { setDL(0xFF); setAH(0x06); }
            int21();
        } else if (sub == 0x0A) {
            setAH(0x0A);
            int21();
        }
        break;
    }

    /* 0Dh: disk reset / flush */
    case 0x0D:
        break;

    /* 0Eh: select default drive (single-drive system) */
    case 0x0E:
        setAL(0);
        break;

    /* 0Fh: open file using FCB */
    case 0x0F: {
        char path[FS_MAX_NAME + 8];
        fcb_path(path, sizeof(path));
        i32 f = fs_lookup(path);
        if (f >= 0 && !fs_entry_is_dir(f)) {
            fcb_fill_open(ds_dx(), f);
            setAL(0);
            dos_cpu.flags &= (u16)~0x01;
        } else {
            setAL(0xFF);
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 10h: close file using FCB */
    case 0x10:
        setAL(0);
        break;

    /* 13h: delete file using FCB */
    case 0x13: {
        char path[FS_MAX_NAME + 8];
        fcb_path(path, sizeof(path));
        i32 f = fs_lookup(path);
        if (f > 0 && fs_delete(f) == 0) {
            setAL(0);
            dos_cpu.flags &= (u16)~0x01;
        } else {
            setAL(0xFF);
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 16h: create file using FCB */
    case 0x16: {
        char path[FS_MAX_NAME + 8];
        fcb_path(path, sizeof(path));
        i32 f = fs_lookup(path);
        if (f > 0) fs_delete(f);
        f = fs_create(fs_cwd, path, 0);
        if (f >= 0) {
            fcb_fill_open(ds_dx(), f);
            setAL(0);
            dos_cpu.flags &= (u16)~0x01;
        } else {
            setAL(0xFF);
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 17h: rename file using FCB */
    case 0x17: {
        char oldp[FS_MAX_NAME + 8], newp[FS_MAX_NAME + 8];
        fcb_path(oldp, sizeof(oldp));
        fcb2_path(newp, sizeof(newp));
        i32 f = fs_lookup(oldp);
        if (f > 0 && fs_rename(f, newp) == 0) {
            setAL(0);
            dos_cpu.flags &= (u16)~0x01;
        } else {
            setAL(0xFF);
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 19h: get default drive */
    case 0x19:
        setAL(0);
        break;

    /* 1Ah: set DTA */
    case 0x1A:
        dos_dta_seg = dos_cpu.ds;
        dos_dta_off = dos_cpu.dx;
        break;

    /* 25h: set interrupt vector (AL = vector, DS:DX = handler) */
    case 0x25:
        dos_wr16((u32)AL() * 4, dos_cpu.dx);
        dos_wr16((u32)AL() * 4 + 2, dos_cpu.ds);
        break;

    /* 2Ah: get date */
    case 0x2A: {
        u8 y = bcd_to_bin(cmos_read(0x09));
        u8 m = bcd_to_bin(cmos_read(0x08));
        u8 d = bcd_to_bin(cmos_read(0x07));
        u8 wd = bcd_to_bin(cmos_read(0x06));
        dos_cpu.cx = (u16)(2000 + y);
        setDH(m);
        setDL(d);
        setAL(wd);
        break;
    }

    /* 2Ch: get time */
    case 0x2C: {
        setCH(bcd_to_bin(cmos_read(0x04)));
        setCL(bcd_to_bin(cmos_read(0x02)));
        setDH(bcd_to_bin(cmos_read(0x00)));
        setDL(0);
        break;
    }

    /* 2Fh: get DTA (ES:BX) */
    case 0x2F:
        dos_cpu.es = dos_dta_seg;
        dos_cpu.bx = dos_dta_off;
        break;

    /* 30h: get DOS version */
    case 0x30:
        setAL(5);      /* major */
        setAH(0);      /* minor */
        dos_cpu.bx = 0;
        dos_cpu.cx = 0;
        break;

    /* 35h: get interrupt vector (ES:BX) */
    case 0x35:
        dos_cpu.es = dos_rd16((u32)AL() * 4 + 2);
        dos_cpu.bx = dos_rd16((u32)AL() * 4);
        break;

    /* 36h: get free disk space */
    case 0x36: {
        u32 secs = disk_size_sectors();
        u32 clusters = secs / 8;      /* 4096-byte clusters in 512B sectors */
        dos_cpu.ax = 8;               /* sectors per cluster */
        dos_cpu.bx = (u16)(clusters / 2);  /* free clusters (approx) */
        dos_cpu.cx = 512;             /* bytes per sector */
        dos_cpu.dx = (u16)clusters;   /* total clusters */
        dos_cpu.flags &= (u16)~0x01;
        break;
    }

    /* 39h: create subdirectory */
    case 0x39: {
        char path[128];
        dos_get_asciiz(ds_dx(), path, sizeof(path));
        i32 p = fs_cwd;
        char *name = path;
        int slash = -1, k = 0;
        while (path[k]) { if (path[k] == '/') slash = k; k++; }
        if (slash >= 0) {
            path[slash] = 0;
            if (path[0]) {
                p = fs_lookup(path);
                if (p < 0) { dos_cpu.ax = 3; dos_cpu.flags |= 0x01; break; }
            }
            name = path + slash + 1;
        }
        if (fs_create(p, name, 1) >= 0) {
            dos_cpu.ax = 0;
            dos_cpu.flags &= (u16)~0x01;
        } else {
            dos_cpu.ax = 3;
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 3Ah: remove subdirectory */
    case 0x3A: {
        char path[128];
        dos_get_asciiz(ds_dx(), path, sizeof(path));
        i32 f = fs_lookup(path);
        if (f > 0 && fs_entry_is_dir(f) && fs_delete(f) == 0) {
            dos_cpu.ax = 0;
            dos_cpu.flags &= (u16)~0x01;
        } else {
            dos_cpu.ax = 3;
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 3Bh: change current directory */
    case 0x3B: {
        char path[128];
        dos_get_asciiz(ds_dx(), path, sizeof(path));
        i32 f = fs_lookup(path);
        if (f >= 0 && fs_entry_is_dir(f)) {
            fs_cwd = f;
            dos_cpu.ax = 0;
            dos_cpu.flags &= (u16)~0x01;
        } else {
            dos_cpu.ax = 3;
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 41h: delete file (ASCIIZ) */
    case 0x41: {
        char path[128];
        dos_get_asciiz(ds_dx(), path, sizeof(path));
        i32 f = fs_lookup(path);
        if (f > 0 && !fs_entry_is_dir(f) && fs_delete(f) == 0) {
            dos_cpu.ax = 0;
            dos_cpu.flags &= (u16)~0x01;
        } else {
            dos_cpu.ax = 2;
            dos_cpu.flags |= 0x01;
        }
        break;
    }

    /* 4Ah: resize memory block: always OK */
    case 0x4A:
        dos_cpu.ax = 0;
        dos_cpu.flags &= (u16)~0x01;
        break;

    /* 4Ch: terminate with return code (AL) */
    case 0x4C:
        dos_last_code = (u8)AL();
        dos_last_type = 0;
        dos_exit_code = dos_last_code;
        dosemu_halt();
        break;

    /* 4Dh: get return code */
    case 0x4D:
        dos_cpu.ax = (u16)((dos_last_type << 8) | dos_last_code);
        dos_last_code = 0;
        dos_last_type = 0;
        break;

    /* 54h: get verify flag */
    case 0x54:
        setAL(0);
        break;

    default:
        break;
    }
}

/* ---- INT dispatch ---- */
static int dos_int_dispatch(u8 n)
{
    switch (n) {
    case 0x10: int10(); return 1;
    case 0x16: int16(); return 1;
    case 0x1A: int1a(); return 1;
    case 0x17: int17(); return 1;
    case 0x20: dos_int20(); return 1;
    case 0x21: int21(); return 1;
    case 0x33: int33(); return 1;
    case 0x00:  /* divide error (from interpreter) */
        screen_write_color("\nDOS: divide error\n", SCREEN_COLOR_LIGHT_RED);
        dosemu_halt();
        return 1;
    default:
        return 0;
    }
}

/* INT 20h: terminate program (also used by INT 21h AH=00h) */
void dos_int20(void)
{
    dos_last_code = 0;
    dos_last_type = 0;
    dos_exit_code = 0;
    dosemu_halt();
}

/* ---- PSP ---- */
static void psp_build(u16 seg, const char *tail)
{
    u32 base = dos_pt(seg, 0);
    memset(dos_mem + base, 0, 0x100);
    dos_wr8(dos_pt(seg, 0x00), 0xCD);   /* INT 20h */
    dos_wr8(dos_pt(seg, 0x01), 0x20);
    dos_wr16(dos_pt(seg, 0x02), 0xFFFF);/* top of memory */
    dos_wr16(dos_pt(seg, 0x04), 0xFFFF);
    dos_wr8(dos_pt(seg, 0x05), 0x9A);   /* far call stub */
    dos_wr16(dos_pt(seg, 0x2C), 0);     /* no environment */
    dos_wr16(dos_pt(seg, 0x2E), 0);
    dos_wr8(dos_pt(seg, 0x50), 0xCD);   /* INT 21h */
    dos_wr8(dos_pt(seg, 0x51), 0x21);
    dos_wr8(dos_pt(seg, 0x52), 0xCB);   /* RETF */
    int n = 0;
    while (tail[n] && n < 126) n++;
    dos_wr8(dos_pt(seg, 0x80), (u8)n);
    for (int i = 0; i < n; i++)
        dos_wr8(dos_pt(seg, 0x81 + i), (u8)tail[i]);
    dos_wr8(dos_pt(seg, 0x80 + n + 1), 0);
}

/* ---- COM loader ---- */
static int com_load(const u8 *buf, u32 size, const char *tail)
{
    if (size > 0xF000) {
        screen_write_color("dos: .COM file too large (max ~60 KB)\n", SCREEN_COLOR_LIGHT_RED);
        return -1;
    }
    psp_build(DOS_PSP_SEG, tail);
    memcpy(dos_mem + dos_pt(DOS_PSP_SEG, 0x100), buf, size);
    dos_cpu.cs = DOS_PSP_SEG;
    dos_cpu.ds = DOS_PSP_SEG;
    dos_cpu.es = DOS_PSP_SEG;
    dos_cpu.ss = DOS_PSP_SEG;
    dos_cpu.sp = 0xFFFE;
    dos_cpu.ip = 0x100;
    dos_dta_seg = DOS_PSP_SEG;
    dos_dta_off = 0x80;
    return 0;
}

/* ---- MZ EXE loader (port of x16-PRos exe.asm) ---- */
static int exe_load(const u8 *buf, u32 fsize, const char *tail)
{
    if (fsize < 0x1C) return -1;
    u16 last_page = (u16)buf[0x02] | (u16)(buf[0x03] << 8);
    u16 pages     = (u16)buf[0x04] | (u16)(buf[0x05] << 8);
    u16 relocs    = (u16)buf[0x06] | (u16)(buf[0x07] << 8);
    u16 hdr_paras = (u16)buf[0x08] | (u16)(buf[0x09] << 8);
    u16 init_ss   = (u16)buf[0x0E] | (u16)(buf[0x0F] << 8);
    u16 init_sp   = (u16)buf[0x10] | (u16)(buf[0x11] << 8);
    u16 init_ip   = (u16)buf[0x14] | (u16)(buf[0x15] << 8);
    u16 init_cs   = (u16)buf[0x16] | (u16)(buf[0x17] << 8);
    u16 reloc_tab = (u16)buf[0x18] | (u16)(buf[0x19] << 8);
    u16 overlay   = (u16)buf[0x1A] | (u16)(buf[0x1B] << 8);

    if (overlay != 0) {
        screen_write_color("dos: EXE overlays are not supported\n", SCREEN_COLOR_LIGHT_RED);
        return -1;
    }

    u16 load_para = DOS_PSP_SEG + 0x10;
    u16 code_seg  = (u16)(load_para + hdr_paras);

    /* image size from the header (in 512-byte pages) */
    u32 img_size = (pages ? ((u32)pages - 1) * 512 + (last_page ? last_page : 512) : 0);
    u32 copy = img_size > (u32)hdr_paras * 16 ? img_size - (u32)hdr_paras * 16 : 0;
    u32 avail = fsize > (u32)hdr_paras * 16 ? fsize - (u32)hdr_paras * 16 : 0;
    if (copy > avail) copy = avail;
    if (copy > DOS_MEM_SIZE - dos_pt(code_seg, 0)) copy = DOS_MEM_SIZE - dos_pt(code_seg, 0);

    psp_build(DOS_PSP_SEG, tail);
    memcpy(dos_mem + dos_pt(code_seg, 0), buf + hdr_paras * 16, copy);

    /* relocations: add load_para to each segment-relative word */
    for (u16 i = 0; i < relocs; i++) {
        u32 off = (u32)reloc_tab + (u32)i * 4;
        if (off + 4 > fsize) break;
        u16 r_off = (u16)buf[off] | (u16)(buf[off + 1] << 8);
        u16 r_seg = (u16)buf[off + 2] | (u16)(buf[off + 3] << 8);
        u32 a = dos_pt((u16)(load_para + r_seg), r_off);
        dos_wr16(a, (u16)(dos_rd16(a) + load_para));
    }

    dos_cpu.cs = (u16)(code_seg + init_cs);
    dos_cpu.ip = init_ip;
    dos_cpu.ss = (u16)(code_seg + init_ss);
    dos_cpu.sp = init_sp;
    dos_cpu.ds = DOS_PSP_SEG;
    dos_cpu.es = DOS_PSP_SEG;
    dos_dta_seg = DOS_PSP_SEG;
    dos_dta_off = 0x80;
    return 0;
}

/* ---- entry point ---- */
void dos_run(const char *arg)
{
    if (!arg || !arg[0]) {
        screen_write_color("dos: usage: dos <file.com|file.exe> [args]\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }

    /* split "file [args]" */
    static char fname[64];
    int i = 0;
    while (arg[i] == ' ') i++;
    int j = 0;
    while (arg[i] && arg[i] != ' ' && j < 63) fname[j++] = arg[i++];
    fname[j] = 0;
    int tail_n = 0;
    dos_arg_tail[tail_n++] = ' ';
    for (int k = 0; fname[k] && tail_n < 126; k++) dos_arg_tail[tail_n++] = fname[k];
    while (arg[i] == ' ') i++;
    while (arg[i] && tail_n < 126) dos_arg_tail[tail_n++] = arg[i++];
    dos_arg_tail[tail_n] = 0;

    i32 f = fs_lookup(fname);
    if (f < 0 && strchr(fname, '.') < 0) {
        static char alt[64];
        int len = strlen(fname);
        if (len < 60) {
            memcpy(alt, fname, len + 1);
            memcpy(alt + len, ".com", 5);
            f = fs_lookup(alt);
            if (f < 0) {
                memcpy(alt + len, ".exe", 5);
                f = fs_lookup(alt);
            }
        }
    }
    if (f < 0) {
        screen_write_color("dos: no such file '", SCREEN_COLOR_LIGHT_RED);
        screen_write_color(fname, SCREEN_COLOR_LIGHT_RED);
        screen_write_color("'\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    if (fs_entry_is_dir(f)) {
        screen_write_color("dos: is a directory\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    u32 size = fs_entry_size(f);
    if (size == 0 || size > DOS_MAX_SIZE) {
        screen_write_color("dos: file too large (max 512 KB)\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    u8 *buf = (u8 *)kmalloc(size + 1);
    if (!buf) {
        screen_write_color("dos: out of memory\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    fs_read(f, (char *)buf, size);

    screen_write("Running ");
    screen_write_color(fname, SCREEN_COLOR_LIGHT_CYAN);
    screen_write(" (");
    char s[16];
    itoa(size, s, 10);
    screen_write(s);
    screen_write(" bytes)...\n");

    dosemu_reset();
    int r;
    if (size >= 2 && buf[0] == 'M' && buf[1] == 'Z') {
        r = exe_load(buf, size, dos_arg_tail);
    } else {
        r = com_load(buf, size, dos_arg_tail);
    }
    kfree(buf);
    if (r != 0) return;

    dos_last_code = 0;
    dos_last_type = 0;
    dos_exit_code = 0;
    dos_pending = 0;
    dos_in_program = 1;
    dosemu_set_int_handler(dos_int_dispatch);
    dosemu_set_break_handler(dos_check_break);

    int res = dosemu_exec(DOS_MAX_STEPS);
    dos_in_program = 0;

    screen_set_color(SCREEN_COLOR_LIGHT_GRAY);
    screen_write("\nProgram exited");
    if (res < 0) {
        screen_write_color(" (BREAK)\n", SCREEN_COLOR_LIGHT_RED);
    } else if (res > 0) {
        screen_write_color(" (too long, aborted)\n", SCREEN_COLOR_LIGHT_RED);
    } else {
        screen_write(" with code ");
        itoa(dos_exit_code, s, 10);
        screen_write(s);
        screen_write("\n");
    }
    screen_set_color(SCREEN_COLOR_WHITE);
}