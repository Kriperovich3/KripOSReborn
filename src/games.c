/* KripOSReborn - tech-games: game launcher with mini games
   (Pong, Flappy Bird, Snake). Cell-based rendering on the logical
   text grid; only changed cells are flushed to the screen. */

#include "common.h"
#include "screen.h"
#include "keyboard.h"
#include "timer.h"
#include "serial.h"
#include "string.h"
#include "games.h"
#include "mouse.h"
#include "fs.h"

#define GBUF_MAX_W 240
#define GBUF_MAX_H 135
#define SNAKE_MAX  512
#define PIPE_MAX   12
#define PADDLE_H   5
#define PONG_WIN   5

static int gw, gh;
static u16 gcur[GBUF_MAX_W * GBUF_MAX_H];
static u16 gprev[GBUF_MAX_W * GBUF_MAX_H];
static u32 rng_state;

static u32 rand_next(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void gsetup(void)
{
    u8 w, h;
    screen_get_size(&w, &h);
    gw = w;
    gh = h;
    memset(gprev, 0xFF, sizeof(gprev));
    memset(gcur, 0, sizeof(gcur));
}

static void gclear(u8 color)
{
    for (int i = 0; i < gw * gh; i++)
        gcur[i] = (u16)((color << 8) | ' ');
}

static void gput(int x, int y, char c, u8 color)
{
    if (x < 0 || x >= gw || y < 0 || y >= gh) return;
    gcur[y * gw + x] = (u16)((color << 8) | (u8)c);
}

static void gflush(void)
{
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++) {
            int i = y * gw + x;
            if (gcur[i] != gprev[i]) {
                gprev[i] = gcur[i];
                screen_putchar_at((char)(gcur[i] & 0xFF), (u8)x, (u8)y,
                                  (u8)(gcur[i] >> 8));
            }
        }
}

static void gwrite(int x, int y, const char *s, u8 color)
{
    while (*s) {
        gput(x, y, *s, color);
        x++;
        s++;
    }
}

static void gclear_row(int y, u8 color)
{
    for (int x = 0; x < gw; x++)
        gput(x, y, ' ', color);
}

/* ---- menu ----------------------------------------------------------- */

static void draw_menu(void)
{
    int mid = gw / 2;
    gclear(SCREEN_COLOR_BLACK);
    gwrite(mid - 7, 1, "== tech-games ==", SCREEN_COLOR_LIGHT_CYAN);
    gwrite(mid - 11, 2, "tech demos and mini games", SCREEN_COLOR_DARK_GRAY);
    gwrite(mid - 3, 5, "1. Pong", SCREEN_COLOR_LIGHT_GREEN);
    gwrite(mid - 7, 6, "2. Flappy Bird", SCREEN_COLOR_LIGHT_GREEN);
    gwrite(mid - 4, 7, "3. Snake", SCREEN_COLOR_LIGHT_GREEN);
    gwrite(mid - 8, 8, "4. Paint", SCREEN_COLOR_LIGHT_GREEN);
    gwrite(mid - 12, 10, "Enter game number + Enter,", SCREEN_COLOR_LIGHT_GRAY);
    gwrite(mid - 11, 11, "or type 'exit' to quit", SCREEN_COLOR_LIGHT_GRAY);
    gwrite(mid - 14, 12, "ESC in a game - back to menu", SCREEN_COLOR_DARK_GRAY);
    gclear_row(gh - 2, SCREEN_COLOR_BLACK);
    gwrite(0, gh - 1, "> ", SCREEN_COLOR_LIGHT_GREEN);
    gflush();
}

static int menu_read_choice(void)
{
    char buf[8];
    int n = 0;
    int py = gh - 1;

    for (;;) {
        key_event_t e = kbd_get_event();
        if (!e.ch && !e.key) {
            cpu_halt();
            continue;
        }
        if (e.released) continue;
        if (e.key == KEY_ENTER) {
            buf[n] = 0;
            if (strcmp(buf, "exit") == 0) return 0;
            if (n == 1 && buf[0] >= '1' && buf[0] <= '4') return buf[0] - '0';
            gwrite(0, gh - 2, "invalid: type 1-4 or 'exit'", SCREEN_COLOR_LIGHT_RED);
            gclear_row(py, SCREEN_COLOR_BLACK);
            gput(0, py, '>', SCREEN_COLOR_LIGHT_GREEN);
            gflush();
            n = 0;
            continue;
        }
        if (e.key == KEY_BACKSPACE) {
            if (n > 0) {
                n--;
                gput(2 + n, py, ' ', SCREEN_COLOR_BLACK);
                gflush();
            }
        } else if (e.ch >= 'a' && e.ch <= 'z') {
            if (n < 7) {
                buf[n] = e.ch;
                gput(2 + n, py, e.ch, SCREEN_COLOR_WHITE);
                n++;
                gflush();
            }
        } else if (e.ch >= 'A' && e.ch <= 'Z') {
            if (n < 7) {
                buf[n] = (char)(e.ch - 'A' + 'a');
                gput(2 + n, py, buf[n], SCREEN_COLOR_WHITE);
                n++;
                gflush();
            }
        } else if (e.ch >= '0' && e.ch <= '9') {
            if (n < 7) {
                buf[n] = e.ch;
                gput(2 + n, py, e.ch, SCREEN_COLOR_WHITE);
                n++;
                gflush();
            }
        }
    }
}

/* ---- pong ------------------------------------------------------------ */

static void draw_paddle(int x, int y)
{
    for (int i = 0; i < PADDLE_H; i++)
        gput(x, y + i, '|', SCREEN_COLOR_WHITE);
}

static int game_pong(void)
{
    int pl = gh / 2 - PADDLE_H / 2;
    int pr = pl;
    int bx = gw / 2, by = gh / 2;
    int bdx = 1, bdy = 1;
    int pls = 0, prs = 0;
    int up = 0, down = 0;

    gclear(SCREEN_COLOR_BLACK);

    for (;;) {
        key_event_t e = kbd_get_event();
        if (e.released) {
            if (e.key == KEY_UP) up = 0;
            if (e.key == KEY_DOWN) down = 0;
        } else if (e.key == KEY_ESC) {
            return 0;
        } else if (e.key == KEY_UP || e.ch == 'w' || e.ch == 'W') {
            up = 1;
        } else if (e.key == KEY_DOWN || e.ch == 's' || e.ch == 'S') {
            down = 1;
        }

        if (up && pl > 1) pl--;
        if (down && pl + PADDLE_H < gh - 1) pl++;
        if (pr + PADDLE_H / 2 < by && pr + PADDLE_H < gh - 1) pr++;
        if (pr + PADDLE_H / 2 > by && pr > 1) pr--;

        bx += bdx;
        by += bdy;
        if (by <= 1) { by = 1; bdy = 1; }
        if (by >= gh - 2) { by = gh - 2; bdy = -1; }
        if (bx <= 2 && by >= pl && by < pl + PADDLE_H) { bx = 3; bdx = 1; }
        if (bx >= gw - 3 && by >= pr && by < pr + PADDLE_H) { bx = gw - 4; bdx = -1; }
        if (bx < 2) {
            prs++;
            bx = gw / 2;
            by = gh / 2;
            bdx = -1;
            bdy = (rand_next() & 1) ? 1 : -1;
        }
        if (bx > gw - 3) {
            pls++;
            bx = gw / 2;
            by = gh / 2;
            bdx = 1;
            bdy = (rand_next() & 1) ? 1 : -1;
        }

        gclear(SCREEN_COLOR_BLACK);
        for (int x = 0; x < gw; x++) {
            gput(x, 0, '=', SCREEN_COLOR_CYAN);
            gput(x, gh - 1, '=', SCREEN_COLOR_CYAN);
        }
        draw_paddle(2, pl);
        draw_paddle(gw - 3, pr);
        gput(bx, by, 'o', SCREEN_COLOR_YELLOW);
        char sb[16];
        gwrite(2, 1, "P1:", SCREEN_COLOR_LIGHT_GREEN);
        itoa(pls, sb, 10);
        gwrite(5, 1, sb, SCREEN_COLOR_LIGHT_GREEN);
        gwrite(gw - 11, 1, "P2:", SCREEN_COLOR_LIGHT_RED);
        itoa(prs, sb, 10);
        gwrite(gw - 8, 1, sb, SCREEN_COLOR_LIGHT_RED);
        gwrite(gw - 14, 0, "[ESC] menu", SCREEN_COLOR_DARK_GRAY);
        gflush();

        if (pls >= PONG_WIN || prs >= PONG_WIN) {
            gwrite(gw / 2 - 6, gh / 2 - 1, pls > prs ? "P1 WINS!" : "P2 WINS!",
                   SCREEN_COLOR_YELLOW);
            gwrite(gw / 2 - 10, gh / 2, "press ESC to menu",
                   SCREEN_COLOR_LIGHT_GRAY);
            gflush();
            for (;;) {
                key_event_t e2 = kbd_get_event();
                if (e2.key == KEY_ESC && !e2.released) return 0;
                if (!e2.key && !e2.ch) cpu_halt();
            }
        }
        sleep_ms(70);
    }
}

/* ---- flappy bird ----------------------------------------------------- */

typedef struct {
    int x, gap;
    int scored;
} pipe_t;

static int game_flappy(void)
{
    pipe_t pipes[PIPE_MAX];
    int np = 0, since = 0, score = 0, alive = 1;
    int by = gh / 2, vy = 0;

    gclear(SCREEN_COLOR_BLACK);

    for (;;) {
        key_event_t e = kbd_get_event();
        if (!e.released && e.key == KEY_ESC) return 0;
        if (!e.released && (e.key == KEY_UP || e.ch == 'w' || e.ch == 'W' ||
                            e.ch == ' '))
            vy = -5;

        if (alive) {
            vy += 1;
            if (vy > 4) vy = 4;
            by += vy;

            if (since >= 26 && np < PIPE_MAX) {
                pipes[np].x = gw - 2;
                pipes[np].gap = 3 + (int)(rand_next() % (u32)(gh - 13));
                pipes[np].scored = 0;
                np++;
                since = 0;
            }
            since++;
            for (int i = 0; i < np; i++) pipes[i].x--;
            while (np > 0 && pipes[0].x < -1) {
                for (int i = 0; i < np - 1; i++) pipes[i] = pipes[i + 1];
                np--;
            }
            for (int i = 0; i < np; i++) {
                if (!pipes[i].scored && pipes[i].x == 8) {
                    pipes[i].scored = 1;
                    score++;
                }
                if (pipes[i].x == 10 &&
                    (by < pipes[i].gap || by >= pipes[i].gap + 7))
                    alive = 0;
            }
            if (by < 1 || by >= gh - 1) alive = 0;
        }

        gclear(SCREEN_COLOR_BLACK);
        for (int x = 0; x < gw; x++)
            gput(x, gh - 1, '=', SCREEN_COLOR_CYAN);
        for (int i = 0; i < np; i++) {
            int x = pipes[i].x;
            if (x < 0 || x >= gw) continue;
            for (int y = 0; y < pipes[i].gap; y++)
                gput(x, y, '#', SCREEN_COLOR_LIGHT_GREEN);
            for (int y = pipes[i].gap + 7; y < gh - 1; y++)
                gput(x, y, '#', SCREEN_COLOR_LIGHT_GREEN);
        }
        if (alive) {
            gput(10, by, '@', SCREEN_COLOR_YELLOW);
        } else {
            gput(10, by, 'X', SCREEN_COLOR_LIGHT_RED);
            gwrite(gw / 2 - 6, gh / 2 - 2, "GAME OVER", SCREEN_COLOR_LIGHT_RED);
            char sb[16];
            gwrite(gw / 2 - 8, gh / 2 - 1, "score: ", SCREEN_COLOR_LIGHT_GRAY);
            itoa(score, sb, 10);
            gwrite(gw / 2, gh / 2 - 1, sb, SCREEN_COLOR_LIGHT_GRAY);
            gwrite(gw / 2 - 10, gh / 2, "press ESC to menu",
                   SCREEN_COLOR_LIGHT_GRAY);
        }
        char sb[16];
        gwrite(2, 1, "score: ", SCREEN_COLOR_LIGHT_CYAN);
        itoa(score, sb, 10);
        gwrite(9, 1, sb, SCREEN_COLOR_LIGHT_CYAN);
        gwrite(gw - 14, 0, "[ESC] menu", SCREEN_COLOR_DARK_GRAY);
        gflush();

        if (!alive) {
            for (;;) {
                key_event_t e2 = kbd_get_event();
                if (e2.key == KEY_ESC && !e2.released) return 0;
                if (!e2.key && !e2.ch) cpu_halt();
            }
        }
        sleep_ms(60);
    }
}

/* ---- snake ----------------------------------------------------------- */

typedef struct {
    int x, y;
} seg_t;

static int game_snake(void)
{
    seg_t body[SNAKE_MAX];
    int len = 3;
    int dirx = 1, diry = 0;
    int ndx = 1, ndy = 0;
    int fx = -1, fy = -1;
    int score = 0, alive = 1;

    body[0].x = gw / 2;
    body[0].y = gh / 2;
    body[1].x = gw / 2 - 1;
    body[1].y = gh / 2;
    body[2].x = gw / 2 - 2;
    body[2].y = gh / 2;

    for (int tries = 0; tries < 500; tries++) {
        int x = 1 + (int)(rand_next() % (u32)(gw - 2));
        int y = 1 + (int)(rand_next() % (u32)(gh - 2));
        int on = 0;
        for (int i = 0; i < len; i++)
            if (body[i].x == x && body[i].y == y) on = 1;
        if (!on) {
            fx = x;
            fy = y;
            break;
        }
    }

    gclear(SCREEN_COLOR_BLACK);

    for (;;) {
        key_event_t e = kbd_get_event();
        if (e.released) {
        } else if (e.key == KEY_ESC) {
            return 0;
        } else if (e.key == KEY_UP || e.ch == 'w' || e.ch == 'W') {
            if (diry != 1) { ndx = 0; ndy = -1; }
        } else if (e.key == KEY_DOWN || e.ch == 's' || e.ch == 'S') {
            if (diry != -1) { ndx = 0; ndy = 1; }
        } else if (e.key == KEY_LEFT || e.ch == 'a' || e.ch == 'A') {
            if (dirx != 1) { ndx = -1; ndy = 0; }
        } else if (e.key == KEY_RIGHT || e.ch == 'd' || e.ch == 'D') {
            if (dirx != -1) { ndx = 1; ndy = 0; }
        }

        if (alive) {
            dirx = ndx;
            diry = ndy;
            int hx = body[0].x + dirx;
            int hy = body[0].y + diry;
            if (hx <= 0 || hx >= gw - 1 || hy <= 0 || hy >= gh - 1) alive = 0;
            if (alive)
                for (int i = 1; i < len; i++)
                    if (body[i].x == hx && body[i].y == hy) alive = 0;
            if (alive && hx == fx && hy == fy) {
                score++;
                if (len < SNAKE_MAX) {
                    for (int i = len; i > 0; i--) body[i] = body[i - 1];
                    len++;
                } else {
                    for (int i = len - 1; i > 0; i--) body[i] = body[i - 1];
                }
                for (int tries = 0; tries < 500; tries++) {
                    int x = 1 + (int)(rand_next() % (u32)(gw - 2));
                    int y = 1 + (int)(rand_next() % (u32)(gh - 2));
                    int on = 0;
                    for (int i = 0; i < len; i++)
                        if (body[i].x == x && body[i].y == y) on = 1;
                    if (!on) {
                        fx = x;
                        fy = y;
                        break;
                    }
                }
            } else if (alive) {
                for (int i = len - 1; i > 0; i--) body[i] = body[i - 1];
            }
            if (alive) {
                body[0].x = hx;
                body[0].y = hy;
            }
        }

        gclear(SCREEN_COLOR_BLACK);
        for (int x = 0; x < gw; x++) {
            gput(x, 0, '#', SCREEN_COLOR_CYAN);
            gput(x, gh - 1, '#', SCREEN_COLOR_CYAN);
        }
        for (int y = 0; y < gh; y++) {
            gput(0, y, '#', SCREEN_COLOR_CYAN);
            gput(gw - 1, y, '#', SCREEN_COLOR_CYAN);
        }
        for (int i = 0; i < len; i++)
            gput(body[i].x, body[i].y,
                 i == 0 ? '@' : '#',
                 i == 0 ? SCREEN_COLOR_YELLOW : SCREEN_COLOR_LIGHT_GREEN);
        if (fx >= 0) gput(fx, fy, '*', SCREEN_COLOR_LIGHT_RED);
        if (!alive) {
            gwrite(gw / 2 - 6, gh / 2 - 2, "GAME OVER", SCREEN_COLOR_LIGHT_RED);
            char sb[16];
            gwrite(gw / 2 - 8, gh / 2 - 1, "score: ", SCREEN_COLOR_LIGHT_GRAY);
            itoa(score, sb, 10);
            gwrite(gw / 2, gh / 2 - 1, sb, SCREEN_COLOR_LIGHT_GRAY);
            gwrite(gw / 2 - 10, gh / 2, "press ESC to menu",
                   SCREEN_COLOR_LIGHT_GRAY);
        }
        char sb[16];
        gwrite(2, 1, "score: ", SCREEN_COLOR_LIGHT_CYAN);
        itoa(score, sb, 10);
        gwrite(9, 1, sb, SCREEN_COLOR_LIGHT_CYAN);
        gwrite(gw - 14, 0, "[ESC] menu", SCREEN_COLOR_DARK_GRAY);
        gflush();

        if (!alive) {
            for (;;) {
                key_event_t e2 = kbd_get_event();
                if (e2.key == KEY_ESC && !e2.released) return 0;
                if (!e2.key && !e2.ch) cpu_halt();
            }
        }
        sleep_ms(80);
    }
}

/* ---- paint ------------------------------------------------------------ */

#define PAINT_BLOCK   0xDB          /* full block glyph (cp866) */
#define UNDO_MAX      64            /* undo strokes */
#define STROKE_MAX    512           /* cells per stroke */

typedef struct {
    u8  x, y;
    u16 old;
} undo_px_t;

typedef struct {
    undo_px_t px[STROKE_MAX];
    u16 n;
} undo_stroke_t;

static u16 canvas[GBUF_MAX_W * GBUF_MAX_H];

static undo_stroke_t undo_st[UNDO_MAX];
static int undo_cnt = 0;
static undo_px_t cur_stroke[STROKE_MAX];
static int cur_n = 0;

/* canvas rows: 1 .. gh-3; palette row: gh-1; status row: gh-2 */
static int cvs_top = 1;
static int cvs_h;              /* canvas height in cells */
static u8 paint_color = SCREEN_COLOR_YELLOW;
static char paint_msg[64];

static int paint_in_canvas(int x, int y)
{
    return x >= 0 && x < gw && y >= cvs_top && y < cvs_top + cvs_h;
}

static void paint_px(int x, int y, u16 v)
{
    canvas[y * gw + x] = v;
    gput(x, y, (char)(v & 0xFF), (u8)(v >> 8));
}

static void paint_record(int x, int y, u16 old)
{
    if (cur_n >= STROKE_MAX) return;
    for (int i = 0; i < cur_n; i++)
        if (cur_stroke[i].x == x && cur_stroke[i].y == y) return;
    cur_stroke[cur_n].x = (u8)x;
    cur_stroke[cur_n].y = (u8)y;
    cur_stroke[cur_n].old = old;
    cur_n++;
}

static void stroke_push(void)
{
    if (cur_n == 0) return;
    if (undo_cnt < UNDO_MAX) {
        undo_stroke_t *s = &undo_st[undo_cnt];
        s->n = (u16)cur_n;
        for (int i = 0; i < cur_n; i++) s->px[i] = cur_stroke[i];
        undo_cnt++;
    }
    cur_n = 0;
}

static void paint_undo(void)
{
    if (undo_cnt == 0) {
        strcpy(paint_msg, "nothing to undo");
        return;
    }
    undo_cnt--;
    undo_stroke_t *s = &undo_st[undo_cnt];
    for (int i = 0; i < s->n; i++) {
        int x = s->px[i].x;
        int y = s->px[i].y;
        if (paint_in_canvas(x, y)) paint_px(x, y, s->px[i].old);
    }
    strcpy(paint_msg, "undo");
}

static void paint_stroke(int x, int y, u16 v)
{
    if (!paint_in_canvas(x, y)) return;
    u16 old = canvas[y * gw + x];
    if (old == v) return;
    paint_record(x, y, old);
    paint_px(x, y, v);
}

static void draw_palette(void)
{
    for (int i = 0; i < 16; i++) {
        int x = i * 5;
        for (int j = 0; j < 4; j++)
            gput(x + j, gh - 1, PAINT_BLOCK, (u8)i);
        gput(x + 4, gh - 1, ' ', SCREEN_COLOR_BLACK);
    }
    gput(gw - 1, gh - 1, ' ', SCREEN_COLOR_BLACK);
}

static void draw_status(void)
{
    char b[64];
    gclear_row(gh - 2, SCREEN_COLOR_BLACK);
    gwrite(0, gh - 2, "color: ", SCREEN_COLOR_LIGHT_GRAY);
    itoa(paint_color, b, 10);
    gwrite(7, gh - 2, b, SCREEN_COLOR_LIGHT_GRAY);
    gwrite(10, gh - 2, " strokes: ", SCREEN_COLOR_LIGHT_GRAY);
    itoa(undo_cnt, b, 10);
    gwrite(20, gh - 2, b, SCREEN_COLOR_LIGHT_GRAY);
    if (paint_msg[0]) {
        int ml = strlen(paint_msg);
        if (ml > gw - 24) ml = gw - 24;
        for (int i = 0; i < ml; i++)
            gput(24 + i, gh - 2, paint_msg[i], SCREEN_COLOR_LIGHT_CYAN);
    }
}

static void draw_title(void)
{
    gclear_row(0, SCREEN_COLOR_BLACK);
    gwrite(0, 0, "Paint: LMB draw  RMB erase  Ctl-Z undo  Ctl-S save  ESC menu",
           SCREEN_COLOR_LIGHT_CYAN);
}

/* ask for a file name on the status row; returns 1 on Enter, 0 on ESC */
static int ask_name(char *out, int max)
{
    int n = 0;
    out[0] = 0;
    gclear_row(gh - 2, SCREEN_COLOR_BLACK);
    gwrite(0, gh - 2, "save as: ", SCREEN_COLOR_YELLOW);
    gflush();
    for (;;) {
        key_event_t e = kbd_get_event();
        if (!e.ch && !e.key) {
            cpu_halt();
            continue;
        }
        if (e.released) continue;
        if (e.key == KEY_ESC) return 0;
        if (e.key == KEY_ENTER) {
            out[n] = 0;
            return 1;
        }
        if (e.key == KEY_BACKSPACE) {
            if (n > 0) {
                n--;
                gput(10 + n, gh - 2, ' ', SCREEN_COLOR_BLACK);
                gflush();
            }
            continue;
        }
        if (e.ch >= 0x20 && n < max - 1) {
            out[n++] = e.ch;
            out[n] = 0;
            gput(10 + n - 1, gh - 2, e.ch, SCREEN_COLOR_WHITE);
            gflush();
        }
    }
}

/* save the canvas as a 24-bit BMP, 8x8 pixels per cell */
static int save_bmp(const char *name)
{
    u32 bw = (u32)gw * 8;
    u32 bh = (u32)cvs_h * 8;
    u32 row = bw * 3;
    u32 stride = (row + 3) & ~3u;
    u32 img = stride * bh;
    u32 total = 54 + img;
    char *buf = kmalloc(total);
    if (!buf) return 0;
    memset(buf, 0, total);
    buf[0] = 'B';
    buf[1] = 'M';
    *(u32 *)(buf + 2) = total;
    *(u32 *)(buf + 10) = 54;
    *(u32 *)(buf + 14) = 40;
    *(u32 *)(buf + 18) = bw;
    *(u32 *)(buf + 22) = bh;
    *(u16 *)(buf + 26) = 1;
    *(u16 *)(buf + 28) = 24;
    *(u32 *)(buf + 34) = img;

    for (int cy = 0; cy < cvs_h; cy++) {
        for (int cx = 0; cx < gw; cx++) {
            u16 v = canvas[(cvs_top + cy) * gw + cx];
            u8 col = (u8)((v >> 8) & 0x0F);
            u8 r, g, b;
            screen_palette_rgb(col, &r, &g, &b);
            for (int sy = 0; sy < 8; sy++) {
                u32 o = ((u32)(bh - 1) - (u32)cy * 8 - (u32)sy) * stride + (u32)cx * 3;
                buf[54 + o + 0] = b;
                buf[54 + o + 1] = g;
                buf[54 + o + 2] = r;
            }
        }
    }

    i32 e = fs_create(fs_cwd, name, 0);
    if (e < 0) {
        kfree(buf);
        return -1;
    }
    int rc = fs_write(e, buf, total);
    kfree(buf);
    return rc == 0 ? 1 : -2;
}

static int game_paint(void)
{
    cvs_top = 1;
    cvs_h = gh - 3;
    if (cvs_h < 1) cvs_h = 1;
    paint_color = SCREEN_COLOR_YELLOW;
    paint_msg[0] = 0;
    undo_cnt = 0;
    cur_n = 0;

    gclear(SCREEN_COLOR_BLACK);
    for (int y = cvs_top; y < cvs_top + cvs_h; y++)
        for (int x = 0; x < gw; x++)
            canvas[y * gw + x] = 0x0F00 | ' ';
    draw_title();
    draw_palette();
    draw_status();
    gflush();

    int first = 1;
    int saved_x = 0, saved_y = 0;
    int cur_x = -1, cur_y = -1;
    u8 kb_btns = 0, kb_btns_prev = 0;

    for (;;) {
        mouse_poll();
        mouse_t vm = *mouse_get();
        if (vm.moved) {
            cur_x = vm.x;
            cur_y = vm.y;
        }
        if (cur_x < 0) {
            cur_x = vm.x;
            cur_y = vm.y;
        }
        vm.x = cur_x;
        vm.y = cur_y;

        key_event_t e = kbd_get_event();
        if (e.key == KEY_ESC && !e.released) break;
        if (!e.released && ((e.mods & KEYMOD_CTRL) || e.ch == 0x1A || e.ch == 0x13)) {
            if (e.ch == 'z' || e.ch == 'Z' || e.ch == 0x1A) {
                stroke_push();
                paint_undo();
                draw_status();
                gflush();
            } else if (e.ch == 's' || e.ch == 'S' || e.ch == 0x13) {
                stroke_push();
                char name[33];
                if (ask_name(name, 33)) {
                    if (strlen(name) == 0) {
                        strcpy(paint_msg, "empty name");
                    } else if (strchr(name, ' ') >= 0) {
                        strcpy(paint_msg, "no spaces in name");
                    } else {
                        char full[40];
                        strcpy(full, name);
                        int has = 0;
                        int ln = strlen(full);
                        if (ln >= 4 && strcmp(full + ln - 4, ".bmp") == 0) has = 1;
                        if (!has) strcat(full, ".bmp");
                        if (strlen(full) >= FS_MAX_NAME) {
                            strcpy(paint_msg, "name too long");
                        } else {
                            int rc = save_bmp(full);
                            if (rc == 1) {
                                strcpy(paint_msg, "saved ");
                                strcat(paint_msg, full);
                            } else {
                                strcpy(paint_msg, "save failed");
                            }
                        }
                    }
                } else {
                    strcpy(paint_msg, "save cancelled");
                }
                draw_status();
                gflush();
            }
            continue;
        }

        /* keyboard fallback: arrows/WASD move the cursor, Space/Enter draw,
           Backspace erases (also works when no PS/2 mouse is present).
           Serial input has no release events, so moves are one-shot. */
        if (e.released) {
            if (e.ch == ' ' || e.key == KEY_ENTER) kb_btns &= (u8)~1;
            if (e.key == KEY_BACKSPACE) kb_btns &= (u8)~2;
        } else {
            if (e.ch == ' ' || e.key == KEY_ENTER) kb_btns |= 1;
            if (e.key == KEY_BACKSPACE) kb_btns |= 2;
            int dx = 0, dy = 0;
            if (e.key == KEY_UP || e.ch == 'w' || e.ch == 'W') dy = -1;
            else if (e.key == KEY_DOWN || e.ch == 's' || e.ch == 'S') dy = 1;
            else if (e.key == KEY_LEFT || e.ch == 'a' || e.ch == 'A') dx = -1;
            else if (e.key == KEY_RIGHT || e.ch == 'd' || e.ch == 'D') dx = 1;
            if (dx || dy) {
                cur_x += dx;
                cur_y += dy;
                if (cur_x < 0) cur_x = 0;
                if (cur_x >= gw) cur_x = gw - 1;
                if (cur_y < 0) cur_y = 0;
                if (cur_y >= gh) cur_y = gh - 1;
                vm.x = cur_x;
                vm.y = cur_y;
                vm.moved = 1;
            }
        }
        vm.buttons |= kb_btns;
        vm.btn_down |= (u8)(kb_btns & ~kb_btns_prev);
        vm.btn_up |= (u8)(kb_btns_prev & ~kb_btns);
        kb_btns_prev = kb_btns;
        kb_btns = 0;   /* one-shot: serial input has no release events */
        const mouse_t *m = &vm;

        /* color swatches on the bottom row */
        if (m->btn_down & 1 && m->y == gh - 1) {
            int i = m->x / 5;
            if (i >= 0 && i < 16 && m->x % 5 < 4) {
                paint_color = (u8)i;
                strcpy(paint_msg, "color set");
                draw_status();
            }
        }

        /* draw with the left button, erase with the right */
        if (m->btn_down & 1 && paint_in_canvas(m->x, m->y)) {
            paint_stroke(m->x, m->y, (u16)(paint_color << 8 | PAINT_BLOCK));
        }
        if ((m->buttons & 1) && (m->moved || m->btn_down) && paint_in_canvas(m->x, m->y)) {
            paint_stroke(m->x, m->y, (u16)(paint_color << 8 | PAINT_BLOCK));
        }
        if ((m->buttons & 2) && (m->moved || m->btn_down) && paint_in_canvas(m->x, m->y)) {
            paint_stroke(m->x, m->y, 0x0F00 | ' ');
        }
        if (m->btn_up & 1) stroke_push();

        /* cursor marker: inverted cell under the mouse */
        if (first) {
            first = 0;
            saved_x = m->x;
            saved_y = m->y;
        }
        if (m->moved || m->btn_down || m->btn_up || first) {
            gput(saved_x, saved_y, (char)(canvas[saved_y * gw + saved_x] & 0xFF),
                 (u8)((canvas[saved_y * gw + saved_x] >> 8) & 0x0F));
            gflush();
            saved_x = m->x;
            saved_y = m->y;
        }
        u16 cv = (saved_y >= 0 && saved_y < gh) ? canvas[saved_y * gw + saved_x] : 0x0F00;
        u8 fg = (u8)((cv >> 8) & 0x0F);
        u8 bg = (u8)((cv >> 12) & 0x0F);
        gput(saved_x, saved_y, (char)(cv & 0xFF), (u8)((fg << 4) | bg));
        gflush();

        sleep_ms(10);
    }
    return 0;
}

/* ---- launcher -------------------------------------------------------- */

void games_run(void)
{
    screen_set_cursor_visible(0);
    rng_state = timer_get_ticks() ^ 0xA5A5A5A5u;
    gsetup();
    for (;;) {
        draw_menu();
        int c = menu_read_choice();
        if (c == 0) break;
        if (c == 1) game_pong();
        else if (c == 2) game_flappy();
        else if (c == 3) game_snake();
        else if (c == 4) game_paint();
    }
    screen_set_cursor_visible(1);
    screen_clear();
    screen_set_cursor(0, 0);
}