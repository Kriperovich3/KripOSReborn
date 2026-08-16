#ifndef KEYBOARD_H
#define KEYBOARD_H

#include "common.h"

#define KEYMOD_SHIFT 1
#define KEYMOD_CTRL  2
#define KEYMOD_ALT   4

#define KEY_NONE      0
#define KEY_ENTER     1
#define KEY_BACKSPACE 2
#define KEY_TAB       3
#define KEY_ESC       4
#define KEY_UP        5
#define KEY_DOWN      6
#define KEY_LEFT      7
#define KEY_RIGHT     8
#define KEY_DEL       9
#define KEY_HOME      10
#define KEY_END       11
#define KEY_PGUP      12
#define KEY_PGDN      13
#define KEY_INSERT    14
#define KEY_F1        15
#define KEY_F2        16
#define KEY_F3        17
#define KEY_F4        18
#define KEY_F5        19
#define KEY_F6        20
#define KEY_F7        21
#define KEY_F8        22
#define KEY_F9        23
#define KEY_F10       24
#define KEY_F11       25
#define KEY_F12       26

typedef struct {
    char ch;        /* translated character (0 if none) */
    u8   key;       /* KEY_* code */
    u8   mods;      /* KEYMOD_* flags */
    u8   released;  /* 1 = key-up event */
} key_event_t;

void keyboard_init(void);
int  kbd_has_event(void);
key_event_t kbd_get_event(void);

/* blocking wait for a character */
char kbd_getch(void);

#endif
