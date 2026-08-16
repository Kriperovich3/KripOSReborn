/* KripOSReborn - tech-games: game launcher with mini games
   (Pong, Flappy Bird, Snake). Cell-based rendering on the logical
   text grid; only changed cells are flushed to the screen. */

#include "common.h"
#include "screen.h"
#include "keyboard.h"
#include "timer.h"
#include "string.h"
#include "games.h"

#define GBUF_MAX_W 144
#define GBUF_MAX_H 96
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
            if (n == 1 && buf[0] >= '1' && buf[0] <= '3') return buf[0] - '0';
            gwrite(0, gh - 2, "invalid: type 1-3 or 'exit'", SCREEN_COLOR_LIGHT_RED);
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
    }
    screen_set_cursor_visible(1);
    screen_clear();
    screen_set_cursor(0, 0);
}