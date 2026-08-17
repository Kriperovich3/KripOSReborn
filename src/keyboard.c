/* KripOSReborn - PS/2 keyboard driver, scancode set 1, US layout */

#include "common.h"
#include "keyboard.h"
#include "idt.h"
#include "serial.h"
#include "string.h"

#define KEYBUF_SIZE 128

static key_event_t keybuf[KEYBUF_SIZE];
static volatile int keybuf_head = 0;
static volatile int keybuf_tail = 0;

static int shift_down = 0;
static int ctrl_down = 0;
static int alt_down = 0;
static int caps_lock = 0;
static int ext_prefix = 0;   /* 0xE0 prefix */

static void kbd_push(key_event_t e)
{
    int next = (keybuf_head + 1) % KEYBUF_SIZE;
    if (next == keybuf_tail) return;   /* buffer full, drop */
    keybuf[keybuf_head] = e;
    keybuf_head = next;
}

static char map_char(u8 scancode, int uppercase)
{
    static const char us_norm[] =
        "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static const char us_shift[] =
        "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";

    if (scancode < sizeof(us_norm)) {
        const char *map = uppercase ? us_shift : us_norm;
        return map[scancode];
    }
    return 0;
}

static void keyboard_handler(registers_t *r)
{
    (void)r;
    u8 scancode = inb(0x60);

    if (scancode == 0xE0) {
        ext_prefix = 1;
        return;
    }

    u8 released = scancode & 0x80;
    u8 code = scancode & 0x7F;

    /* modifier keys */
    if (code == 0x2A || code == 0x36) { shift_down = !released; return; }
    if (code == 0x1D) { ctrl_down = !released; return; }
    if (code == 0x38) { alt_down = !released; return; }
    if (code == 0x3A && !released) caps_lock = !caps_lock;

    key_event_t e;
    memset(&e, 0, sizeof(e));
    e.mods = (shift_down ? KEYMOD_SHIFT : 0) |
             (ctrl_down ? KEYMOD_CTRL : 0) |
             (alt_down ? KEYMOD_ALT : 0);
    e.released = released;

    if (ext_prefix) {
        ext_prefix = 0;
        switch (code) {
            case 0x48: e.key = KEY_UP; break;
            case 0x50: e.key = KEY_DOWN; break;
            case 0x4B: e.key = KEY_LEFT; break;
            case 0x4D: e.key = KEY_RIGHT; break;
            case 0x53: e.key = KEY_DEL; break;
            case 0x47: e.key = KEY_HOME; break;
            case 0x4F: e.key = KEY_END; break;
            case 0x49: e.key = KEY_PGUP; break;
            case 0x51: e.key = KEY_PGDN; break;
            case 0x52: e.key = KEY_INSERT; break;
            case 0x1C: e.key = KEY_ENTER; break;
            case 0x5B: e.mods |= KEYMOD_ALT; break;   /* right alt as alt */
            default:
                if (!released) { /* map F-keys via extended? no */ }
                return;
        }
        if (e.key) kbd_push(e);
        return;
    }

    switch (code) {
        case 0x1C: e.key = KEY_ENTER; break;
        case 0x0E: e.key = KEY_BACKSPACE; break;
        case 0x0F: e.key = KEY_TAB; break;
        case 0x01: e.key = KEY_ESC; break;
        case 0x3B: e.key = KEY_F1; break;
        case 0x3C: e.key = KEY_F2; break;
        case 0x3D: e.key = KEY_F3; break;
        case 0x3E: e.key = KEY_F4; break;
        case 0x3F: e.key = KEY_F5; break;
        case 0x40: e.key = KEY_F6; break;
        case 0x41: e.key = KEY_F7; break;
        case 0x42: e.key = KEY_F8; break;
        case 0x43: e.key = KEY_F9; break;
        case 0x44: e.key = KEY_F10; break;
        case 0x57: e.key = KEY_F11; break;
        case 0x58: e.key = KEY_F12; break;
        default: {
            int uppercase = shift_down ^ caps_lock;
            e.ch = map_char(code, uppercase);
            break;
        }
    }
    if (e.key || e.ch)
        kbd_push(e);
}

/* feed serial input into the same event queue */
static void kbd_poll_serial(void)
{
    while (serial_has_input()) {
        char c = serial_getc();
        key_event_t e;
        memset(&e, 0, sizeof(e));
        switch (c) {
            case '\r':
            case '\n': e.key = KEY_ENTER; break;
            case '\b':
            case 0x7F: e.key = KEY_BACKSPACE; break;
            case '\t': e.key = KEY_TAB; break;
            case 0x1B: e.key = KEY_ESC; break;
            default:
                e.ch = c;
                break;
        }
        kbd_push(e);
    }
}

void keyboard_init(void)
{
    irq_register(1, keyboard_handler);
    serial_init();
}

int kbd_has_event(void)
{
    kbd_poll_serial();
    return keybuf_head != keybuf_tail;
}

key_event_t kbd_get_event(void)
{
    key_event_t e;
    memset(&e, 0, sizeof(e));
    kbd_poll_serial();
    if (keybuf_head == keybuf_tail) return e;
    e = keybuf[keybuf_tail];
    keybuf_tail = (keybuf_tail + 1) % KEYBUF_SIZE;
    return e;
}

char kbd_getch(void)
{
    for (;;) {
        if (kbd_has_event()) {
            key_event_t e = kbd_get_event();
            if (e.released) continue;
            if (e.ch) return e.ch;
            if (e.key == KEY_ENTER) return '\n';
            if (e.key == KEY_BACKSPACE) return '\b';
        }
        cpu_halt();
    }
}
