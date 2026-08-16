/* KripOSReborn - Brainfuck interpreter.
 * 8 commands over a 30000-cell tape: > < + - . , [ ]
 * '.': print char to screen, ',': read one char from keyboard.
 * ESC / Ctrl+C stops execution. Usage: bf <file>
 */

#include "common.h"
#include "string.h"
#include "fs.h"
#include "keyboard.h"
#include "screen.h"
#include "memory.h"

#define BF_TAPE_SIZE 30000

static u8 tape[BF_TAPE_SIZE];

static int kbd_break(void)
{
    if (!kbd_has_event()) return 0;
    key_event_t e = kbd_get_event();
    if (e.released) return 0;
    return (e.key == KEY_ESC || (e.mods & KEYMOD_CTRL && e.ch == 'c')) ? 1 : 0;
}

void bf_run(const char *filename)
{
    if (!filename || !filename[0]) {
        screen_write_color("bf: usage: bf <file>\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    i32 f = fs_lookup(filename);
    if (f < 0 || fs_entry_is_dir(f)) {
        screen_write_color("bf: no such file\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    u32 size = fs_entry_size(f);
    if (size == 0 || size > 65536) {
        screen_write_color("bf: file too large (max 64 KB)\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    char *code = (char *)kmalloc(size + 1);
    if (!code) {
        screen_write_color("bf: out of memory\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    fs_read(f, code, size);
    code[size] = 0;

    memset(tape, 0, sizeof(tape));
    u32 ptr = 0;
    int depth;

    for (u32 ip = 0; ip < size; ip++) {
        switch (code[ip]) {
        case '>':
            if (ptr < BF_TAPE_SIZE - 1) ptr++;
            break;
        case '<':
            if (ptr > 0) ptr--;
            break;
        case '+':
            tape[ptr]++;
            break;
        case '-':
            tape[ptr]--;
            break;
        case '.':
            screen_putchar((char)tape[ptr]);
            break;
        case ',':
            tape[ptr] = (u8)kbd_getch();
            break;
        case '[':
            if (tape[ptr] == 0) {
                depth = 1;
                while (depth && ++ip < size) {
                    if (code[ip] == '[') depth++;
                    else if (code[ip] == ']') depth--;
                }
                if (ip >= size) {
                    screen_write_color("\nbf: unbalanced '['\n", SCREEN_COLOR_LIGHT_RED);
                    kfree(code);
                    return;
                }
            }
            break;
        case ']':
            if (tape[ptr] != 0) {
                depth = 1;
                while (depth) {
                    if (ip == 0) {
                        screen_write_color("\nbf: unbalanced ']'\n", SCREEN_COLOR_LIGHT_RED);
                        kfree(code);
                        return;
                    }
                    ip--;
                    if (code[ip] == ']') depth++;
                    else if (code[ip] == '[') depth--;
                }
            }
            break;
        default:
            break;   /* anything else is a comment */
        }

        if (kbd_break()) {
            screen_write_color("\nBREAK\n", SCREEN_COLOR_LIGHT_RED);
            kfree(code);
            return;
        }
    }

    kfree(code);
    screen_write("\n");
}
