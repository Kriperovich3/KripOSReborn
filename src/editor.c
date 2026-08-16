/* KripOSReborn - vim-like text editor
 * Modes: Normal, Insert, Command (:)
 * h/j/k/l 0 $ gg G w b  x dd yy p u  i a o A r  :w :q :wq
 */

#include "common.h"
#include "screen.h"
#include "string.h"
#include "keyboard.h"
#include "fs.h"
#include "memory.h"

#define MAX_LINES     512
#define MAX_LINE_LEN  255
#define UNDO_DEPTH    32
#define TEXT_TOP      0
#define TEXT_HEIGHT   23
#define MSG_LINE      23
#define STATUS_LINE   24

typedef struct {
    char *text;
    u16   len;
} line_t;

static line_t lines[MAX_LINES];
static int line_count = 0;

static int cur_line = 0;
static int cur_col = 0;
static int view_top = 0;     /* first visible line */
static int modded = 0;

typedef enum { MODE_NORMAL, MODE_INSERT, MODE_COMMAND } mode_t;
static mode_t mode = MODE_NORMAL;

static char cmd_buf[64];
static int  cmd_len = 0;
static char msg_buf[80];
static int  has_msg = 0;

static char filename[FS_MAX_NAME];
static char pasted_line[MAX_LINE_LEN + 1];
static int  paste_count = 0;

/* ---- vimrc-style settings (loaded from /home/kripos/.vimrc) ---- */
typedef struct {
    int number;        /* show line numbers */
    int expandtab;     /* tab inserts spaces instead of '\t' */
    int autoindent;    /* keep leading whitespace on Enter */
    int tabstop;       /* tab width (1..16) */
} vimcfg_t;

static vimcfg_t vimcfg = { 0, 1, 0, 4 };
static int vimrc_margin = 0;   /* columns reserved for line numbers */

static void load_vimrc(void)
{
    static const vimcfg_t defs = { 0, 1, 0, 4 };
    vimcfg = defs;

    i32 f = fs_lookup("/home/kripos/.vimrc");
    if (f < 0) return;
    u32 size = fs_entry_size(f);
    if (!size || size > 4096) return;

    char *buf = (char *)kmalloc(size + 1);
    if (!buf) return;
    fs_read(f, buf, size);
    buf[size] = 0;

    char *p = buf;
    while (p && *p) {
        char *nl = p;
        while (*nl && *nl != '\n') nl++;
        char saved = *nl;
        *nl = 0;

        char *line = p;
        while (*line == ' ' || *line == '\t') line++;
        if (line[0] && line[0] != '"' && line[0] != '#') {
            char *s2 = NULL;
            char *cmd = strtok(line, &s2);
            if (cmd && strcmp(cmd, "set") == 0) {
                for (char *opt = strtok(NULL, &s2); opt; opt = strtok(NULL, &s2)) {
                    if (strcmp(opt, "number") == 0 || strcmp(opt, "nu") == 0) {
                        vimcfg.number = 1;
                    } else if (strcmp(opt, "nonumber") == 0 || strcmp(opt, "nonu") == 0) {
                        vimcfg.number = 0;
                    } else if (strcmp(opt, "expandtab") == 0) {
                        vimcfg.expandtab = 1;
                    } else if (strcmp(opt, "noexpandtab") == 0) {
                        vimcfg.expandtab = 0;
                    } else if (strcmp(opt, "autoindent") == 0) {
                        vimcfg.autoindent = 1;
                    } else if (strcmp(opt, "noautoindent") == 0) {
                        vimcfg.autoindent = 0;
                    } else if (strncmp(opt, "tabstop=", 8) == 0 || strncmp(opt, "ts=", 3) == 0) {
                        int eq = strchr(opt, '=');
                        const char *v = opt + eq + 1;
                        int n = 0;
                        while (*v >= '0' && *v <= '9') { n = n * 10 + (*v - '0'); v++; }
                        if (n >= 1 && n <= 16) vimcfg.tabstop = n;
                    }
                }
            }
        }

        if (!saved) break;
        p = nl + 1;
    }
    kfree(buf);
    vimrc_margin = vimcfg.number ? 5 : 0;
}

static char *undo_stack[UNDO_DEPTH];
static int undo_top = 0;
static int undo_count = 0;

static void editor_msg(const char *s)
{
    strncpy(msg_buf, s, sizeof(msg_buf) - 1);
    has_msg = 1;
}

static void line_free(int i)
{
    if (lines[i].text) {
        kfree(lines[i].text);
        lines[i].text = NULL;
    }
    lines[i].len = 0;
}

static int line_set(int i, const char *s)
{
    u16 n = (u16)strlen(s);
    if (n > MAX_LINE_LEN) n = MAX_LINE_LEN;
    line_free(i);
    lines[i].text = (char *)kmalloc(n + 1);
    if (!lines[i].text) return -1;
    strncpy(lines[i].text, s, n);
    lines[i].text[n] = 0;
    lines[i].len = n;
    return 0;
}

static void shift_lines_down(int from)
{
    for (int i = line_count; i > from; i--)
        lines[i] = lines[i - 1];
    line_count++;
}

static void shift_lines_up(int from)
{
    for (int i = from; i < line_count - 1; i++)
        lines[i] = lines[i + 1];
    line_count--;
    lines[line_count].text = NULL;
    lines[line_count].len = 0;
}

static int insert_char(int l, int c, char ch)
{
    if (l < 0 || l >= line_count) return -1;
    line_t *ln = &lines[l];
    if (ln->len >= MAX_LINE_LEN) return -1;
    char *nb = (char *)kmalloc(ln->len + 2);
    if (!nb) return -1;
    memcpy(nb, ln->text, c);
    nb[c] = ch;
    memcpy(nb + c + 1, ln->text + c, ln->len - c + 1);
    kfree(ln->text);
    ln->text = nb;
    ln->len++;
    return 0;
}

static int delete_char(int l, int c)
{
    if (l < 0 || l >= line_count) return -1;
    line_t *ln = &lines[l];
    if (c >= ln->len) return -1;
    char *nb = (char *)kmalloc(ln->len);
    if (!nb) return -1;
    memcpy(nb, ln->text, c);
    memcpy(nb + c, ln->text + c + 1, ln->len - c);
    kfree(ln->text);
    ln->text = nb;
    ln->len--;
    return 0;
}

static int join_with_next(int l)
{
    if (l < 0 || l >= line_count - 1) return -1;
    line_t *a = &lines[l], *b = &lines[l + 1];
    if (a->len + b->len > MAX_LINE_LEN) return -1;
    char *nb = (char *)kmalloc(a->len + b->len + 1);
    if (!nb) return -1;
    memcpy(nb, a->text, a->len);
    memcpy(nb + a->len, b->text, b->len);
    nb[a->len + b->len] = 0;
    line_free(l);
    line_free(l + 1);
    a->text = nb;
    a->len = (u16)(a->len + b->len);
    shift_lines_up(l + 1);
    return 0;
}

/* ---- undo ---- */

static void undo_push(void)
{
    u32 total = 0;
    for (int i = 0; i < line_count; i++)
        total += lines[i].len + 1;
    char *snap = (char *)kmalloc(total + 4);
    if (!snap) return;
    *(u32 *)snap = (u32)line_count;
    char *p = snap + 4;
    for (int i = 0; i < line_count; i++) {
        memcpy(p, lines[i].text, lines[i].len + 1);
        p += lines[i].len + 1;
    }
    if (undo_stack[undo_top])
        kfree(undo_stack[undo_top]);
    undo_stack[undo_top] = snap;
    undo_top = (undo_top + 1) % UNDO_DEPTH;
    if (undo_count < UNDO_DEPTH) undo_count++;
}

static void undo_pop(void)
{
    if (undo_count == 0) {
        editor_msg("no previous change");
        return;
    }
    undo_top = (undo_top - 1 + UNDO_DEPTH) % UNDO_DEPTH;
    char *snap = undo_stack[undo_top];
    undo_stack[undo_top] = NULL;
    undo_count--;

    /* rebuild file from snapshot */
    for (int i = 0; i < line_count; i++)
        line_free(i);
    line_count = 0;
    u32 n = *(u32 *)snap;
    char *p = snap + 4;
    if (n > MAX_LINES) n = MAX_LINES;
    for (u32 i = 0; i < n; i++) {
        line_set(i, p);
        p += lines[i].len + 1;
    }
    line_count = (int)n;
    kfree(snap);

    if (cur_line > line_count - 1) cur_line = line_count - 1;
    if (cur_line < 0) cur_line = 0;
    if (cur_col > lines[cur_line].len) cur_col = lines[cur_line].len;
    modded = 1;
}

/* ---- save / load ---- */

static int save_file(void)
{
    u32 total = 0;
    for (int i = 0; i < line_count; i++)
        total += lines[i].len + 1;
    char *buf = (char *)kmalloc(total + 1);
    if (!buf) return -1;
    char *p = buf;
    for (int i = 0; i < line_count; i++) {
        memcpy(p, lines[i].text, lines[i].len);
        p += lines[i].len;
        if (i < line_count - 1) *p++ = '\n';
    }
    *p = 0;
    i32 f = fs_lookup(filename);
    if (f < 0) f = fs_create(fs_cwd, filename, 0);
    if (f < 0) { kfree(buf); return -1; }
    int r = fs_write(f, buf, (u32)(p - buf));
    kfree(buf);
    modded = 0;
    return r;
}

static void load_file(const char *name)
{
    i32 f = fs_lookup(name);
    line_count = 0;
    if (f < 0) {
        line_set(0, "");
        line_count = 1;
        modded = 0;
        return;
    }
    u32 size = fs_entry_size(f);
    char *buf = (char *)kmalloc(size + 1);
    if (buf) {
        fs_read(f, buf, size);
        buf[size] = 0;
        int i = 0;
        char *start = buf;
        for (char *p = buf; ; p++) {
            if (*p == '\n' || *p == 0) {
                char saved = *p;
                *p = 0;
                if (i < MAX_LINES) {
                    if (line_set(i, start) == 0)
                        i++;
                }
                if (saved == 0) break;
                start = p + 1;
            }
        }
        line_count = i > 0 ? i : 0;
        kfree(buf);
    }
    if (line_count == 0) {
        line_set(0, "");
        line_count = 1;
    }
    modded = 0;
}

/* ---- rendering ---- */

static void redraw(void)
{
    /* clamp viewport */
    if (view_top > line_count - 1) view_top = line_count - 1;
    if (view_top < 0) view_top = 0;
    if (cur_line < view_top) view_top = cur_line;
    if (cur_line > view_top + TEXT_HEIGHT - 1)
        view_top = cur_line - TEXT_HEIGHT + 1;

    for (int row = 0; row < TEXT_HEIGHT; row++) {
        int l = view_top + row;
        if (l >= line_count) {
            for (int c = 0; c < SCREEN_WIDTH; c++)
                screen_putchar_at(' ', c, (u8)(TEXT_TOP + row), SCREEN_COLOR_WHITE);
        } else {
            const char *t = lines[l].text ? lines[l].text : "";
            int tl = lines[l].len;
            int start = 0;
            if (vimrc_margin) {
                char nb[5];
                itoa(l + 1, nb, 10);
                int d = 0;
                for (; nb[d]; d++);
                int x = 0;
                for (; x < vimrc_margin - 1 - d; x++)
                    screen_putchar_at(' ', x, (u8)(TEXT_TOP + row), SCREEN_COLOR_WHITE);
                for (int k = 0; k < d; k++, x++)
                    screen_putchar_at(nb[k], (u8)x, (u8)(TEXT_TOP + row), SCREEN_COLOR_LIGHT_CYAN);
                screen_putchar_at(' ', (u8)x, (u8)(TEXT_TOP + row), SCREEN_COLOR_WHITE);
                start = vimrc_margin;
            }
            for (int c = start; c < SCREEN_WIDTH; c++) {
                char ch = (c - start < tl) ? t[c - start] : ' ';
                screen_putchar_at(ch, c, (u8)(TEXT_TOP + row),
                                  (l == cur_line) ? SCREEN_COLOR_WHITE : SCREEN_COLOR_LIGHT_GRAY);
            }
        }
    }

    /* status bar */
    for (int c = 0; c < SCREEN_WIDTH; c++)
        screen_putchar_at(' ', c, STATUS_LINE, SCREEN_COLOR_WHITE);
    char sb[80];
    const char *m = (mode == MODE_INSERT) ? "INSERT"
                   : (mode == MODE_COMMAND) ? "COMMAND" : "NORMAL";
    strcpy(sb, "-- ");
    strcat(sb, m);
    strcat(sb, " -- ");
    strcat(sb, filename);
    if (modded) strcat(sb, " [+]");
    char num[16];
    itoa(line_count, num, 10);
    strcat(sb, "   ");
    strcat(sb, num);
    strcat(sb, " lines");
    for (int c = 0; c < SCREEN_WIDTH && sb[c]; c++)
        screen_putchar_at(sb[c], c, STATUS_LINE, SCREEN_COLOR_WHITE);

    /* line:col on right of status bar */
    strcpy(sb, "Ln ");
    itoa(cur_line + 1, num, 10);
    strcat(sb, num);
    strcat(sb, ",Col ");
    itoa(cur_col + 1, num, 10);
    strcat(sb, num);
    int sc = SCREEN_WIDTH - 1;
    for (int c = (int)strlen(sb) - 1; c >= 0; c--, sc--)
        screen_putchar_at(sb[c], (u8)sc, STATUS_LINE, SCREEN_COLOR_YELLOW);

    /* message line */
    for (int c = 0; c < SCREEN_WIDTH; c++)
        screen_putchar_at(' ', c, MSG_LINE, SCREEN_COLOR_WHITE);
    if (has_msg)
        for (int c = 0; c < SCREEN_WIDTH && msg_buf[c]; c++)
            screen_putchar_at(msg_buf[c], c, MSG_LINE, SCREEN_COLOR_LIGHT_CYAN);
    if (mode == MODE_COMMAND) {
        screen_putchar_at(':', 0, MSG_LINE, SCREEN_COLOR_LIGHT_CYAN);
        for (int c = 0; c < cmd_len && c < SCREEN_WIDTH - 1; c++)
            screen_putchar_at(cmd_buf[c], (u8)(c + 1), MSG_LINE, SCREEN_COLOR_LIGHT_CYAN);
        screen_putchar_at('_', (u8)(1 + cmd_len), MSG_LINE, SCREEN_COLOR_LIGHT_CYAN);
    }

    /* hardware cursor */
    u8 cx = (u8)(cur_col + vimrc_margin);
    u8 cy = (u8)(TEXT_TOP + (cur_line - view_top));
    if (cx >= SCREEN_WIDTH) cx = SCREEN_WIDTH - 1;
    screen_set_cursor(cx, cy);
}

static void goto_normal(void)
{
    mode = MODE_NORMAL;
    has_msg = 0;
    cmd_len = 0;
    redraw();
}

/* ---- normal mode actions ---- */

static void do_delete_line(int l)
{
    if (line_count <= 1) {
        line_set(0, "");
        cur_col = 0;
        modded = 1;
        return;
    }
    line_free(l);
    shift_lines_up(l);
    if (cur_line >= line_count) cur_line = line_count - 1;
    if (cur_col > lines[cur_line].len) cur_col = lines[cur_line].len;
    modded = 1;
}

static void do_yank_line(int l)
{
    if (l < 0 || l >= line_count) return;
    strncpy(pasted_line, lines[l].text, MAX_LINE_LEN);
    pasted_line[MAX_LINE_LEN] = 0;
    paste_count = 1;
}

static void do_paste_above(int l)
{
    if (paste_count == 0) return;
    if (line_count >= MAX_LINES) { editor_msg("too many lines"); return; }
    shift_lines_down(l);
    if (line_set(l, pasted_line) != 0) {
        shift_lines_up(l);
        return;
    }
    modded = 1;
}

static void do_paste_below(int l)
{
    if (paste_count == 0) return;
    if (line_count >= MAX_LINES) { editor_msg("too many lines"); return; }
    shift_lines_down(l + 1);
    if (line_set(l + 1, pasted_line) != 0) {
        shift_lines_up(l + 1);
        return;
    }
    modded = 1;
}

static void do_split_line(int l, int c)
{
    if (line_count >= MAX_LINES) { editor_msg("too many lines"); return; }
    const char *t = lines[l].text ? lines[l].text : "";
    int tl = lines[l].len;
    char right[MAX_LINE_LEN + 1];
    if (c < tl)
        strncpy(right, t + c, tl - c);
    else
        right[0] = 0;
    right[(c < tl) ? (tl - c) : 0] = 0;
    shift_lines_down(l + 1);
    if (line_set(l + 1, right) != 0) {
        shift_lines_up(l + 1);
        return;
    }
    char *nb = (char *)kmalloc(c + 1);
    if (!nb) return;
    memcpy(nb, t, c);
    nb[c] = 0;
    kfree(lines[l].text);
    lines[l].text = nb;
    lines[l].len = (u16)c;
    modded = 1;
}

static void do_move_up(void)
{
    if (cur_line > 0) {
        cur_line--;
        if (cur_col > lines[cur_line].len)
            cur_col = lines[cur_line].len;
    }
}

static void do_move_down(void)
{
    if (cur_line < line_count - 1) {
        cur_line++;
        if (cur_col > lines[cur_line].len)
            cur_col = lines[cur_line].len;
    }
}

static void do_move_left(void)
{
    if (cur_col > 0) cur_col--;
    else if (cur_line > 0) {
        cur_line--;
        cur_col = lines[cur_line].len;
    }
}

static void do_move_right(void)
{
    if (cur_col < lines[cur_line].len) cur_col++;
    else if (cur_line < line_count - 1) {
        cur_line++;
        cur_col = 0;
    }
}

static void normal_key(key_event_t e)
{
    if (e.ch == ':') {
        mode = MODE_COMMAND;
        cmd_len = 0;
        cmd_buf[0] = 0;
        redraw();
        return;
    }
    switch (e.key) {
        case KEY_UP: do_move_up(); redraw(); return;
        case KEY_DOWN: do_move_down(); redraw(); return;
        case KEY_LEFT: do_move_left(); redraw(); return;
        case KEY_RIGHT: do_move_right(); redraw(); return;
        case KEY_HOME:
            cur_col = 0; redraw(); return;
        case KEY_END:
            cur_col = lines[cur_line].len; redraw(); return;
        case KEY_PGUP:
            for (int i = 0; i < TEXT_HEIGHT; i++) do_move_up();
            redraw(); return;
        case KEY_PGDN:
            for (int i = 0; i < TEXT_HEIGHT; i++) do_move_down();
            redraw(); return;
        case KEY_DEL:
            undo_push();
            if (cur_col < lines[cur_line].len)
                delete_char(cur_line, cur_col);
            else if (cur_line < line_count - 1)
                join_with_next(cur_line);
            modded = 1;
            redraw();
            return;
        case KEY_BACKSPACE:
            undo_push();
            if (cur_col > 0) {
                cur_col--;
                delete_char(cur_line, cur_col);
            } else if (cur_line > 0) {
                int prev = lines[cur_line - 1].len;
                join_with_next(cur_line - 1);
                cur_line--;
                cur_col = prev;
            }
            modded = 1;
            redraw();
            return;
        default: break;
    }

    if (!e.ch) return;

    switch (e.ch) {
        case 'h': do_move_left(); break;
        case 'j': do_move_down(); break;
        case 'k': do_move_up(); break;
        case 'l': do_move_right(); break;
        case '0': cur_col = 0; break;
        case '$': cur_col = lines[cur_line].len; break;
        case 'w': {
            const char *t = lines[cur_line].text;
            while (cur_col < lines[cur_line].len && t[cur_col] == ' ') cur_col++;
            while (cur_col < lines[cur_line].len && t[cur_col] != ' ') cur_col++;
            break;
        }
        case 'b': {
            const char *t = lines[cur_line].text;
            if (cur_col > 0) cur_col--;
            while (cur_col > 0 && t[cur_col] == ' ') cur_col--;
            while (cur_col > 0 && t[cur_col - 1] != ' ') cur_col--;
            break;
        }
        case 'x':
            undo_push();
            if (cur_col < lines[cur_line].len) {
                delete_char(cur_line, cur_col);
                modded = 1;
            }
            break;
        case 'X':
            undo_push();
            if (cur_col > 0) {
                cur_col--;
                delete_char(cur_line, cur_col);
                modded = 1;
            }
            break;
        case 'r': {
            /* wait for one char to replace */
            key_event_t ne;
            for (;;) {
                ne = kbd_get_event();
                if (ne.released) continue;
                if (ne.ch) break;
            }
            undo_push();
            if (cur_col < lines[cur_line].len) {
                lines[cur_line].text[cur_col] = ne.ch;
                modded = 1;
            }
            break;
        }
        case 'i':
            mode = MODE_INSERT;
            redraw();
            return;
        case 'a':
            if (cur_col < lines[cur_line].len) cur_col++;
            mode = MODE_INSERT;
            redraw();
            return;
        case 'A':
            cur_col = lines[cur_line].len;
            mode = MODE_INSERT;
            redraw();
            return;
        case 'o':
            undo_push();
            do_split_line(cur_line, lines[cur_line].len);
            cur_line++;
            cur_col = 0;
            mode = MODE_INSERT;
            redraw();
            return;
        case 'O':
            undo_push();
            do_split_line(cur_line, 0);
            cur_col = 0;
            mode = MODE_INSERT;
            redraw();
            return;
        case 'd': {
            /* need second key: d or d? */
            key_event_t ne;
            for (;;) {
                ne = kbd_get_event();
                if (ne.released) continue;
                if (ne.ch || ne.key) break;
            }
            if (ne.key == KEY_DEL || (ne.ch && ne.ch == 'd')) {
                undo_push();
                do_delete_line(cur_line);
            }
            break;
        }
        case 'y': {
            key_event_t ne;
            for (;;) {
                ne = kbd_get_event();
                if (ne.released) continue;
                if (ne.ch || ne.key) break;
            }
            if (ne.key == KEY_UP || (ne.ch && ne.ch == 'y'))
                do_yank_line(cur_line);
            break;
        }
        case 'p':
            undo_push();
            do_paste_below(cur_line);
            break;
        case 'P':
            undo_push();
            do_paste_above(cur_line);
            break;
        case 'u':
            undo_pop();
            break;
        case 'g': {
            key_event_t ne;
            for (;;) {
                ne = kbd_get_event();
                if (ne.released) continue;
                if (ne.ch || ne.key) break;
            }
            if (ne.ch == 'g' || ne.key == KEY_HOME) {
                cur_line = 0;
                cur_col = 0;
            }
            break;
        }
        case 'G':
            cur_line = line_count - 1;
            cur_col = 0;
            break;
        case 'J':
            undo_push();
            if (join_with_next(cur_line) == 0)
                modded = 1;
            break;
        case 'D':
            undo_push();
            lines[cur_line].text[cur_col] = 0;
            lines[cur_line].len = (u16)cur_col;
            modded = 1;
            break;
        default:
            return;
    }
    redraw();
}

static void insert_key(key_event_t e)
{
    switch (e.key) {
        case KEY_ESC:
            if (cur_col > 0) cur_col--;
            goto_normal();
            return;
        case KEY_ENTER: {
            undo_push();
            do_split_line(cur_line, cur_col);
            cur_line++;
            cur_col = 0;
            if (vimcfg.autoindent && cur_line > 0 && lines[cur_line - 1].text) {
                const char *ps = lines[cur_line - 1].text;
                int i = 0;
                while (ps[i] == ' ' || ps[i] == '\t') {
                    if (insert_char(cur_line, cur_col, ps[i]) == 0)
                        cur_col++;
                    i++;
                }
            }
            modded = 1;
            redraw();
            return;
        }
        case KEY_BACKSPACE:
            undo_push();
            if (cur_col > 0) {
                cur_col--;
                delete_char(cur_line, cur_col);
                modded = 1;
            } else if (cur_line > 0) {
                int prev = lines[cur_line - 1].len;
                join_with_next(cur_line - 1);
                cur_line--;
                cur_col = prev;
                modded = 1;
            }
            redraw();
            return;
        case KEY_DEL:
            undo_push();
            if (cur_col < lines[cur_line].len)
                delete_char(cur_line, cur_col);
            else if (cur_line < line_count - 1)
                join_with_next(cur_line);
            modded = 1;
            redraw();
            return;
        case KEY_UP: do_move_up(); redraw(); return;
        case KEY_DOWN: do_move_down(); redraw(); return;
        case KEY_LEFT: do_move_left(); redraw(); return;
        case KEY_RIGHT: do_move_right(); redraw(); return;
        case KEY_TAB:
            undo_push();
            if (vimcfg.expandtab) {
                for (int i = 0; i < vimcfg.tabstop; i++)
                    if (insert_char(cur_line, cur_col, ' ') == 0)
                        cur_col++;
            } else {
                if (insert_char(cur_line, cur_col, '\t') == 0)
                    cur_col++;
            }
            modded = 1;
            redraw();
            return;
        default: break;
    }
    if (e.ch) {
        undo_push();
        if (insert_char(cur_line, cur_col, e.ch) == 0) {
            cur_col++;
            modded = 1;
        }
        redraw();
    }
}

/* flag to exit editor */
static volatile int editor_done = 0;

static void command_key(key_event_t e)
{
    if (e.key == KEY_ESC) {
        goto_normal();
        return;
    }
    if (e.key == KEY_BACKSPACE) {
        if (cmd_len > 0) {
            cmd_len--;
            cmd_buf[cmd_len] = 0;
            redraw();
        }
        return;
    }
    if (e.key == KEY_ENTER) {
        if (cmd_len == 0) {
            goto_normal();
            return;
        }
        cmd_buf[cmd_len] = 0;

        /* tolerate a leading ':' (already in command mode) */
        char *cptr = cmd_buf;
        while (*cptr == ':') cptr++;

        if (*cptr == 0) {
            goto_normal();
            return;
        }

        /* composite commands: :w, :q, :q!, :wq, :wqa!, :x, :X, ... */
        int want_write = 0, want_quit = 0, force = 0, valid = 1;
        for (int i = 0; cptr[i]; i++) {
            char c = cptr[i];
            if (c == 'w')
                want_write = 1;
            else if (c == 'q')
                want_quit = 1;
            else if (c == 'x' || c == 'X') {
                want_write = 1;
                want_quit = 1;
            } else if (c == 'a' || c == '!') {
                if (c == '!') force = 1;   /* 'a' = all (single buffer) */
            } else {
                valid = 0;
                break;
            }
        }

        if (valid && (want_write || want_quit)) {
            if (want_write && save_file() != 0) {
                editor_msg("write failed");
            } else if (want_quit) {
                if (modded && !force && !want_write)
                    editor_msg("no write since last change (use :wq or :q!)");
                else {
                    editor_done = 1;
                    screen_clear();
                    return;
                }
            } else {
                editor_msg("written");
            }
        } else if (strcmp(cptr, "help") == 0) {
            editor_msg("h/j/k/l move | i insert | x del | dd line | yy copy | p paste | u undo | :w :q :wq | Esc normal");
        } else {
            editor_msg("unknown command");
        }
        cmd_len = 0;
        cmd_buf[0] = 0;
        redraw();
        return;
    }
    if (e.ch && cmd_len < 62) {
        cmd_buf[cmd_len++] = e.ch;
        cmd_buf[cmd_len] = 0;
        redraw();
    }
}

/* flag to exit editor */
void editor_run(const char *name)
{
    strncpy(filename, name, FS_MAX_NAME - 1);
    filename[FS_MAX_NAME - 1] = 0;

    load_vimrc();

    load_file(name);
    cur_line = 0;
    cur_col = 0;
    view_top = 0;
    mode = MODE_NORMAL;
    has_msg = 0;
    cmd_len = 0;
    paste_count = 0;
    undo_count = 0;
    undo_top = 0;
    for (int i = 0; i < UNDO_DEPTH; i++)
        undo_stack[i] = NULL;

    editor_done = 0;

    redraw();   /* draw immediately, before the first keypress */

    while (!editor_done) {
        /* idle: halt the CPU until the next interrupt wakes us */
        key_event_t e = kbd_get_event();
        if (!e.ch && !e.key && !e.released) {
            cpu_halt();
            continue;
        }
        if (e.released) continue;

        redraw();
        switch (mode) {
            case MODE_NORMAL:  normal_key(e); break;
            case MODE_INSERT:  insert_key(e); break;
            case MODE_COMMAND: command_key(e); break;
        }
        if (editor_done) break;
    }
}
