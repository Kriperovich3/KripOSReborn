/* KripOSReborn - TinyBASIC interpreter (integer BASIC).
 * Statements: LET, PRINT, INPUT, IF..THEN, GOTO, GOSUB/RETURN,
 *             FOR..NEXT, END, STOP, REM
 * Shell: 'basic' (interactive) or 'basic <file>' (load program from disk).
 * Inside the interpreter: RUN, LIST, NEW, SAVE <file>, LOAD <file>,
 * BYE (exit), HELP. ESC / Ctrl+C stops RUN.
 */

#include "common.h"
#include "string.h"
#include "fs.h"
#include "keyboard.h"
#include "screen.h"
#include "memory.h"

#define BASIC_MAX_LINES 128
#define BASIC_MAX_LEN   128
#define BASIC_FOR_DEPTH 32
#define BASIC_GOSUB_DEPTH 32

typedef struct {
    int num;
    char text[BASIC_MAX_LEN];
} basic_line_t;

static basic_line_t prog[BASIC_MAX_LINES];
static int nlines = 0;

static int vars[26];
static int gosub_stk[BASIC_GOSUB_DEPTH];
static int gosub_sp = 0;

typedef struct {
    int var;
    int limit;
    int step;
    int line;      /* program index of the FOR statement */
} basic_for_t;
static basic_for_t for_stk[BASIC_FOR_DEPTH];
static int for_sp = 0;

static int cur_line = 0;   /* program index being executed */
static int break_run = 0;

/* ---------- small helpers ---------- */

static void skip_sp(char **p)
{
    while (**p == ' ') (*p)++;
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static char lower(char c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    return c;
}

/* match a keyword (case-insensitive, must be followed by a non-letter) */
static int kw(char **p, const char *s)
{
    char *q = *p;
    skip_sp(&q);
    int i = 0;
    while (s[i]) {
        if (lower(q[i]) != s[i]) return 0;
        i++;
    }
    if (is_letter(q[i])) return 0;
    *p = q + i;
    return 1;
}

/* ---------- expression parser (integer) ---------- */

static int parse_expr(char **p);

static int parse_primary(char **p)
{
    skip_sp(p);
    if (**p == '(') {
        (*p)++;
        int v = parse_expr(p);
        skip_sp(p);
        if (**p == ')') (*p)++;
        return v;
    }
    if (**p == '-') {
        (*p)++;
        return -parse_primary(p);
    }
    if (is_letter(**p)) {
        char c = **p;
        (*p)++;
        return vars[lower(c) - 'a'];
    }
    if (is_digit(**p)) {
        int v = 0;
        while (is_digit(**p)) { v = v * 10 + (**p - '0'); (*p)++; }
        return v;
    }
    return 0;
}

static int parse_mul(char **p)
{
    int a = parse_primary(p);
    for (;;) {
        skip_sp(p);
        if (**p == '*') { (*p)++; a = a * parse_primary(p); }
        else if (**p == '/') { (*p)++; int d = parse_primary(p); a = d ? a / d : a; }
        else return a;
    }
}

static int parse_add(char **p)
{
    int a = parse_mul(p);
    for (;;) {
        skip_sp(p);
        if (**p == '+') { (*p)++; a = a + parse_mul(p); }
        else if (**p == '-') { (*p)++; a = a - parse_mul(p); }
        else return a;
    }
}

static int parse_cmp(char **p)
{
    int a = parse_add(p);
    for (;;) {
        skip_sp(p);
        char c0 = **p;
        char c1 = (*p)[1];
        int rel = 0;
        if (c0 == '=' && c1 != '=') { rel = 1; }
        else if (c0 == '<' && c1 == '>') { rel = 2; }
        else if (c0 == '<' && c1 == '=') { rel = 3; }
        else if (c0 == '<') { rel = 4; }
        else if (c0 == '>' && c1 == '=') { rel = 5; }
        else if (c0 == '>') { rel = 6; }
        else return a;
        if (rel == 1 || rel == 4 || rel == 6) (*p)++;   /* single-char ops */
        else (*p) += 2;                                 /* '<>' '<=' '>=' */
        int b = parse_add(p);
        switch (rel) {
        case 1: a = (a == b); break;
        case 2: a = (a != b); break;
        case 3: a = (a <= b); break;
        case 4: a = (a < b);  break;
        case 5: a = (a >= b); break;
        default:a = (a > b);  break;
        }
    }
}

static int parse_expr(char **p)
{
    return parse_cmp(p);
}

/* ---------- program storage ---------- */

static int find_line(int num)
{
    for (int i = 0; i < nlines; i++)
        if (prog[i].num == num) return i;
    return -1;
}

static int find_line_ge(int num)
{
    for (int i = 0; i < nlines; i++)
        if (prog[i].num >= num) return i;
    return -1;
}

static void prog_new(void)
{
    nlines = 0;
}

static int prog_insert(int num, const char *text)
{
    if (num < 0 || num > 99999) return -1;
    int i = find_line(num);
    if (i >= 0) {
        if (text[0] == 0) {           /* "10" alone deletes the line */
            for (int j = i; j < nlines - 1; j++) prog[j] = prog[j + 1];
            nlines--;
            return 0;
        }
        strncpy(prog[i].text, text, BASIC_MAX_LEN - 1);
        prog[i].text[BASIC_MAX_LEN - 1] = 0;
        return 0;
    }
    if (nlines >= BASIC_MAX_LINES) return -1;
    i = find_line_ge(num);
    if (i < 0) i = nlines;
    for (int j = nlines; j > i; j--) prog[j] = prog[j - 1];
    prog[i].num = num;
    strncpy(prog[i].text, text, BASIC_MAX_LEN - 1);
    prog[i].text[BASIC_MAX_LEN - 1] = 0;
    nlines++;
    return 0;
}

static void prog_list(void)
{
    char buf[16];
    for (int i = 0; i < nlines; i++) {
        itoa((u32)prog[i].num, buf, 10);
        screen_write(buf);
        screen_write(" ");
        screen_write(prog[i].text);
        screen_write("\n");
    }
}

/* ---------- statements ---------- */

#define R_OK    0
#define R_END   1
#define R_JUMP  2
#define R_ERROR 3

static int stmt(char **p);

/* goto a line number: returns 1 if found, else prints error */
static int do_goto(int num)
{
    int i = find_line(num);
    if (i < 0) {
        char buf[16];
        itoa((u32)num, buf, 10);
        screen_write_color("GOTO to undefined line ", SCREEN_COLOR_LIGHT_RED);
        screen_write_color(buf, SCREEN_COLOR_LIGHT_RED);
        screen_write("\n");
        return 0;
    }
    cur_line = i;
    return 1;
}

static int stmt_print(char **p)
{
    int newline = 1;
    for (;;) {
        skip_sp(p);
        if (**p == 0) break;
        if (**p == ';') { (*p)++; newline = 0; continue; }
        if (**p == ',') { (*p)++; screen_putchar(' '); continue; }
        if (**p == '"') {
            (*p)++;
            while (**p && **p != '"') { screen_putchar(**p); (*p)++; }
            if (**p == '"') (*p)++;
            continue;
        }
        /* expression until ';' ',' or end */
        int v = parse_expr(p);
        char buf[16];
        itoa((u32)(v < 0 ? (u32)-v : (u32)v), buf, 10);
        if (v < 0) screen_write("-");
        screen_write(buf);
    }
    if (newline) screen_write("\n");
    return R_OK;
}

static int stmt_input(char **p)
{
    skip_sp(p);
    if (**p == '"') {           /* INPUT "prompt"; var */
        (*p)++;
        while (**p && **p != '"') { screen_putchar(**p); (*p)++; }
        if (**p == '"') (*p)++;
        skip_sp(p);
        if (**p == ';') { (*p)++; skip_sp(p); }
    }
    if (!is_letter(**p)) return R_ERROR;
    char var = lower(**p);
    (*p)++;
    char buf[64];
    int n = 0;
    while (**p == ' ') (*p)++;
    if (**p == ',') (*p)++;     /* INPUT "x", var */
    skip_sp(p);
    /* read a line of input */
    for (;;) {
        key_event_t e = kbd_get_event();
        if (!e.ch && !e.key) { cpu_halt(); continue; }
        if (e.released) continue;
        if (e.key == KEY_ENTER) { screen_write("\n"); break; }
        if (e.mods & KEYMOD_CTRL && e.ch == 'c') { break_run = 1; break; }
        if (e.key == KEY_BACKSPACE) {
            if (n > 0) {
                n--;
                u8 x, y;
                screen_get_cursor(&x, &y);
                if (x > 0) x--;
                else { x = (u8)(SCREEN_WIDTH - 1); y--; }
                screen_set_cursor(x, y);
                screen_putchar(' ');
                screen_set_cursor(x, y);
            }
            continue;
        }
        if (e.ch >= 32 && n < 63) { buf[n++] = e.ch; screen_putchar(e.ch); }
    }
    buf[n] = 0;
    vars[var - 'a'] = atoi(buf);
    return R_OK;
}

static int stmt(char **p)
{
    if (kw(p, "rem")) return R_OK;              /* REM - rest is comment */

    if (kw(p, "print") || **p == '?') {         /* PRINT / ? */
        if (**p == '?') (*p)++;
        return stmt_print(p);
    }
    if (kw(p, "input")) return stmt_input(p);

    if (kw(p, "let")) {                         /* LET var = expr */
        skip_sp(p);
        if (!is_letter(**p)) return R_ERROR;
        char var = lower(**p);
        (*p)++;
        skip_sp(p);
        if (**p != '=') return R_ERROR;
        (*p)++;
        vars[var - 'a'] = parse_expr(p);
        return R_OK;
    }

    if (kw(p, "if")) {                          /* IF expr THEN stmt */
        int v = parse_expr(p);
        if (!kw(p, "then")) {
            if (**p == ' ') skip_sp(p);
            /* allow "IF expr GOTO n" */
            if (!kw(p, "goto")) return R_ERROR;
        }
        if (v == 0) {
            *p += strlen(*p);                   /* skip the rest of the line */
            return R_OK;
        }
        return stmt(p);
    }

    if (kw(p, "goto") || kw(p, "go")) {         /* GOTO n / GO TO n */
        if (**p == ' ') skip_sp(p);
        if (kw(p, "to")) { }
        int n = parse_expr(p);
        if (!do_goto(n)) return R_ERROR;
        return R_JUMP;
    }

    if (kw(p, "gosub")) {                       /* GOSUB n */
        int n = parse_expr(p);
        int i = find_line(n);
        if (i < 0) {
            screen_write_color("GOSUB to undefined line\n", SCREEN_COLOR_LIGHT_RED);
            return R_ERROR;
        }
        if (gosub_sp >= BASIC_GOSUB_DEPTH) {
            screen_write_color("GOSUB stack overflow\n", SCREEN_COLOR_LIGHT_RED);
            return R_ERROR;
        }
        gosub_stk[gosub_sp++] = cur_line + 1;
        cur_line = i;
        return R_JUMP;
    }

    if (kw(p, "return")) {                      /* RETURN */
        if (gosub_sp <= 0) {
            screen_write_color("RETURN without GOSUB\n", SCREEN_COLOR_LIGHT_RED);
            return R_ERROR;
        }
        cur_line = gosub_stk[--gosub_sp];
        return R_JUMP;
    }

    if (kw(p, "for")) {                         /* FOR v = e TO e [STEP e] */
        skip_sp(p);
        if (!is_letter(**p)) return R_ERROR;
        int var = lower(**p) - 'a';
        (*p)++;
        skip_sp(p);
        if (**p != '=') return R_ERROR;
        (*p)++;
        int init = parse_expr(p);
        if (!kw(p, "to")) return R_ERROR;
        skip_sp(p);
        int limit = parse_expr(p);
        int step = 1;
        if (kw(p, "step")) { skip_sp(p); step = parse_expr(p); }
        /* NEXT jumped back to this FOR line: entry already exists and the
           variable was incremented by NEXT - do not re-initialize */
        if (for_sp > 0 && for_stk[for_sp - 1].line == cur_line &&
            for_stk[for_sp - 1].var == var) {
            return R_OK;
        }
        if (for_sp >= BASIC_FOR_DEPTH) {
            screen_write_color("FOR stack overflow\n", SCREEN_COLOR_LIGHT_RED);
            return R_ERROR;
        }
        vars[var] = init;
        for_stk[for_sp].var = var;
        for_stk[for_sp].limit = limit;
        for_stk[for_sp].step = step;
        for_stk[for_sp].line = cur_line;
        for_sp++;
        return R_OK;
    }

    if (kw(p, "next")) {                        /* NEXT [var] */
        if (for_sp <= 0) {
            screen_write_color("NEXT without FOR\n", SCREEN_COLOR_LIGHT_RED);
            return R_ERROR;
        }
        basic_for_t *f = &for_stk[for_sp - 1];
        vars[f->var] += f->step;
        if ((f->step >= 0 && vars[f->var] <= f->limit) ||
            (f->step < 0 && vars[f->var] >= f->limit)) {
            /* keep the entry: FOR re-execution will see it and skip re-init */
            cur_line = f->line;
            return R_JUMP;
        }
        for_sp--;
        return R_OK;
    }

    if (kw(p, "end") || kw(p, "stop") || kw(p, "bye")) {
        return R_END;
    }
    if (kw(p, "clear")) {                       /* CLEAR - reset variables */
        memset(vars, 0, sizeof(vars));
        return R_OK;
    }

    if (is_letter(**p)) {                       /* var = expr (LET optional) */
        char var = lower(**p);
        (*p)++;
        skip_sp(p);
        if (**p != '=') return R_ERROR;
        (*p)++;
        vars[var - 'a'] = parse_expr(p);
        return R_OK;
    }

    skip_sp(p);
    if (**p == 0) return R_OK;                  /* empty line */
    return R_ERROR;
}

/* ---------- program execution ---------- */

static int run_prog(void)
{
    cur_line = 0;
    gosub_sp = 0;
    for_sp = 0;
    break_run = 0;
    while (cur_line < nlines) {
        /* check for ESC / Ctrl+C to stop runaway programs */
        if (kbd_has_event()) {
            key_event_t e = kbd_get_event();
            if (!e.released && (e.key == KEY_ESC ||
                (e.mods & KEYMOD_CTRL && e.ch == 'c'))) {
                break_run = 1;
            }
        }
        if (break_run) break;
        char *p = prog[cur_line].text;
        int r = stmt(&p);
        if (r == R_END) break;
        if (r == R_ERROR) {
            char buf[16];
            itoa((u32)prog[cur_line].num, buf, 10);
            screen_write_color("ERROR at line ", SCREEN_COLOR_LIGHT_RED);
            screen_write_color(buf, SCREEN_COLOR_LIGHT_RED);
            screen_write_color(": syntax error\n", SCREEN_COLOR_LIGHT_RED);
            break;
        }
        if (r == R_JUMP) continue;
        cur_line++;
    }
    if (break_run) {
        screen_write_color("BREAK\n", SCREEN_COLOR_LIGHT_RED);
        return 1;
    }
    screen_write("\n");
    return 0;
}

/* ---------- file load / save (fs layer) ---------- */

static int basic_load_file(const char *name)
{
    i32 f = fs_lookup(name);
    if (f < 0 || fs_entry_is_dir(f)) return -1;
    u32 size = fs_entry_size(f);
    if (size == 0 || size > 65536) return -1;
    char *buf = (char *)kmalloc(size + 1);
    if (!buf) return -1;
    fs_read(f, buf, size);
    buf[size] = 0;
    prog_new();
    int bad = 0;
    char *p = buf;
    while (*p) {
        char *end = p;
        while (*end && *end != '\n') end++;
        int len = (int)(end - p);
        if (len > 0 && p[len - 1] == '\r') len--;
        if (len >= BASIC_MAX_LEN) len = BASIC_MAX_LEN - 1;
        char linetext[BASIC_MAX_LEN];
        memcpy(linetext, p, (usize)len);
        linetext[len] = 0;
        char *q = linetext;
        while (*q == ' ' || *q == '\t') q++;
        if (*q && is_digit(*q)) {
            int num = atoi(q);
            while (is_digit(*q)) q++;
            while (*q == ' ') q++;
            if (prog_insert(num, q) != 0) { bad = 1; break; }
        }
        if (!*end) break;
        p = end + 1;
    }
    kfree(buf);
    return bad ? -1 : 0;
}

static int basic_save_file(const char *name)
{
    usize need = 0;
    char num[16];
    for (int i = 0; i < nlines; i++) {
        itoa((u32)prog[i].num, num, 10);
        need += strlen(num) + 1 + strlen(prog[i].text) + 1;
    }
    if (need == 0) return -1;
    char *buf = (char *)kmalloc(need);
    if (!buf) return -1;
    usize off = 0;
    for (int i = 0; i < nlines; i++) {
        itoa((u32)prog[i].num, num, 10);
        usize l = strlen(num);
        memcpy(buf + off, num, l); off += l;
        buf[off++] = ' ';
        l = strlen(prog[i].text);
        memcpy(buf + off, prog[i].text, l); off += l;
        buf[off++] = '\n';
    }
    i32 f = fs_lookup(name);
    if (f < 0) f = fs_create(fs_cwd, name, 0);
    int r = (f >= 0 && !fs_entry_is_dir(f)) ? fs_write(f, buf, off) : -1;
    kfree(buf);
    return r == 0 ? 0 : -1;
}

/* ---------- input line (shell-style) ---------- */

static int basic_input(char *buf, int max)
{
    int n = 0;
    for (;;) {
        key_event_t e = kbd_get_event();
        if (!e.ch && !e.key) { cpu_halt(); continue; }
        if (e.released) continue;
        if (e.mods & KEYMOD_CTRL && e.ch == 'c') {
            screen_write("^C\n");
            return 1;
        }
        if (e.key == KEY_ESC) {
            screen_write("^C\n");
            return 1;
        }
        if (e.key == KEY_ENTER) {
            screen_write("\n");
            buf[n] = 0;
            return 0;
        }
        if (e.key == KEY_BACKSPACE) {
            if (n > 0) {
                n--;
                u8 x, y;
                screen_get_cursor(&x, &y);
                if (x > 0) x--;
                else { x = (u8)(SCREEN_WIDTH - 1); y--; }
                screen_set_cursor(x, y);
                screen_putchar(' ');
                screen_set_cursor(x, y);
            }
            continue;
        }
        if (e.ch >= 32 && n < max - 1) {
            buf[n++] = e.ch;
            screen_putchar(e.ch);
        }
    }
}

/* ---------- interactive interpreter ---------- */

static void basic_help(void)
{
    screen_write("KripOS TinyBASIC commands:\n");
    screen_write("  RUN         run the program\n");
    screen_write("  LIST        list the program\n");
    screen_write("  NEW         erase the program\n");
    screen_write("  SAVE <file> write program to disk\n");
    screen_write("  LOAD <file> read program from disk\n");
    screen_write("  BYE         exit to shell\n");
    screen_write("Statements: LET PRINT INPUT IF..THEN GOTO GOSUB RETURN\n");
    screen_write("  FOR..NEXT END STOP REM CLEAR\n");
}

void basic_run(const char *filename)
{
    screen_write_color("== KripOS TinyBASIC ==\n", SCREEN_COLOR_LIGHT_CYAN);
    screen_write_color("Type BYE to return to the shell, HELP for commands\n",
                       SCREEN_COLOR_DARK_GRAY);
    prog_new();
    if (filename && filename[0]) {
        if (basic_load_file(filename) == 0) {
            screen_write_color("Program loaded: ", SCREEN_COLOR_LIGHT_GREEN);
            screen_write(filename);
            screen_write("\n");
        } else {
            screen_write_color("basic: cannot load '", SCREEN_COLOR_LIGHT_RED);
            screen_write_color(filename, SCREEN_COLOR_LIGHT_RED);
            screen_write_color("'\n", SCREEN_COLOR_LIGHT_RED);
        }
    }
    screen_write("READY\n");
    for (;;) {
        screen_write("> ");
        char buf[BASIC_MAX_LEN + 16];
        if (basic_input(buf, sizeof(buf))) continue;
        if (buf[0] == 0) continue;

        char *save = NULL;
        if (is_digit(buf[0])) {
            int num = atoi(buf);
            char *text = buf;
            while (is_digit(*text)) text++;
            while (*text == ' ') text++;
            if (prog_insert(num, text) != 0)
                screen_write_color("too many lines or bad number\n", SCREEN_COLOR_LIGHT_RED);
            continue;
        }
        char *cmd = strtok(buf, &save);
        if (strcmp(cmd, "run") == 0 || strcmp(cmd, "RUN") == 0) {
            run_prog();
        } else if (strcmp(cmd, "list") == 0 || strcmp(cmd, "LIST") == 0) {
            prog_list();
        } else if (strcmp(cmd, "new") == 0 || strcmp(cmd, "NEW") == 0) {
            prog_new();
            screen_write("READY\n");
        } else if (strcmp(cmd, "save") == 0 || strcmp(cmd, "SAVE") == 0) {
            char *fname = strtok(NULL, &save);
            if (!fname || basic_save_file(fname) != 0)
                screen_write_color("save failed\n", SCREEN_COLOR_LIGHT_RED);
        } else if (strcmp(cmd, "load") == 0 || strcmp(cmd, "LOAD") == 0) {
            char *fname = strtok(NULL, &save);
            if (!fname || basic_load_file(fname) != 0)
                screen_write_color("load failed\n", SCREEN_COLOR_LIGHT_RED);
        } else if (strcmp(cmd, "bye") == 0 || strcmp(cmd, "exit") == 0 ||
                   strcmp(cmd, "BYE") == 0) {
            return;
        } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
            basic_help();
        } else {
            screen_write_color("what?\n", SCREEN_COLOR_LIGHT_RED);
        }
    }
}
