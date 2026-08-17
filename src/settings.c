/* KripOSReborn - settings: fullscreen system settings app (no terminal),
   cell-based rendering like tech-games. Currently one setting:
   display resolution (640x480 default, 1280x720, 1920x1080). */

#include "common.h"
#include "screen.h"
#include "keyboard.h"
#include "string.h"
#include "settings.h"

#define SBUF_MAX_W 240
#define SBUF_MAX_H 135

static int sw, sh;
static u16 scur[SBUF_MAX_W * SBUF_MAX_H];
static u16 sprev[SBUF_MAX_W * SBUF_MAX_H];

static void ssetup(void)
{
    u8 w, h;
    screen_get_size(&w, &h);
    sw = w;
    sh = h;
    memset(sprev, 0xFF, sizeof(sprev));
    memset(scur, 0, sizeof(scur));
}

static void sclear(u8 color)
{
    for (int i = 0; i < sw * sh; i++)
        scur[i] = (u16)((color << 8) | ' ');
}

static void sput(int x, int y, char c, u8 color)
{
    if (x < 0 || x >= sw || y < 0 || y >= sh) return;
    scur[y * sw + x] = (u16)((color << 8) | (u8)c);
}

static void sflush(void)
{
    for (int y = 0; y < sh; y++)
        for (int x = 0; x < sw; x++) {
            int i = y * sw + x;
            if (scur[i] != sprev[i]) {
                sprev[i] = scur[i];
                screen_putchar_at((char)(scur[i] & 0xFF), (u8)x, (u8)y,
                                  (u8)(scur[i] >> 8));
            }
        }
}

static void swrite(int x, int y, const char *s, u8 color)
{
    while (*s) {
        sput(x, y, *s, color);
        x++;
        s++;
    }
}

/* ---- resolution submenu ---------------------------------------------- */

static const u32 res_opt[4][2] = {
    { 0, 0 },
    { 640, 480 },
    { 1280, 720 },
    { 1920, 1080 },
};

static void res_name(u32 w, u32 h, char *out)
{
    if (w == 0 && h == 0)
        strcpy(out, "Fullscreen (auto)");
    else if (w == 640 && h == 480)
        strcpy(out, "640x480");
    else if (w == 1280 && h == 720)
        strcpy(out, "1280x720 (720p)");
    else if (w == 1920 && h == 1080)
        strcpy(out, "1920x1080 (1080p)");
    else
        strcpy(out, "custom");
}

static void draw_resolution(int cur)
{
    int mid = sw / 2;
    u32 lw, lh;
    char name[24];
    screen_logical_resolution(&lw, &lh);

    sclear(SCREEN_COLOR_BLACK);
    swrite(mid - 11, 1, "== display resolution ==", SCREEN_COLOR_LIGHT_CYAN);
    res_name(lw, lh, name);
    swrite(mid - 12, 3, "current: ", SCREEN_COLOR_LIGHT_GRAY);
    swrite(mid - 2, 3, name, SCREEN_COLOR_WHITE);
    for (int i = 0; i < 4; i++) {
        int is_cur = (res_opt[i][0] == lw && res_opt[i][1] == lh);
        u8 color = (i == cur) ? SCREEN_COLOR_LIGHT_GREEN : SCREEN_COLOR_LIGHT_GRAY;
        char line[32];
        line[0] = '0' + (char)(i + 1);
        line[1] = '.';
        line[2] = ' ';
        res_name(res_opt[i][0], res_opt[i][1], line + 3);
        swrite(mid - 9, 6 + i, line, color);
        if (is_cur)
            sput(mid + 10 + (int)strlen(line), 6 + i, '*', SCREEN_COLOR_YELLOW);
    }
    swrite(mid - 14, 11, "[1-4] select, ESC back",
           SCREEN_COLOR_DARK_GRAY);
    sflush();
}

static void submenu_resolution(void)
{
    int cur = 0;
    u32 lw, lh;
    screen_logical_resolution(&lw, &lh);
    for (int i = 0; i < 4; i++)
        if (res_opt[i][0] == lw && res_opt[i][1] == lh)
            cur = i;

    for (;;) {
        draw_resolution(cur);
        key_event_t e = kbd_get_event();
        if (e.key == KEY_ESC) return;
        if (e.key == KEY_ENTER) {
            screen_set_resolution(res_opt[cur][0], res_opt[cur][1]);
            ssetup();
            continue;
        }
        if (e.key == KEY_UP && cur > 0) cur--;
        if (e.key == KEY_DOWN && cur < 3) cur++;
        if (e.ch >= '1' && e.ch <= '4') {
            cur = e.ch - '1';
            screen_set_resolution(res_opt[cur][0], res_opt[cur][1]);
            ssetup();
        }
    }
}

/* ---- main settings menu ---------------------------------------------- */

static void draw_settings(void)
{
    int mid = sw / 2;
    u32 lw, lh;
    char name[24];
    screen_logical_resolution(&lw, &lh);

    sclear(SCREEN_COLOR_BLACK);
    swrite(mid - 4, 1, "== settings ==", SCREEN_COLOR_LIGHT_CYAN);
    swrite(mid - 8, 2, "system settings", SCREEN_COLOR_DARK_GRAY);
    swrite(mid - 12, 5, "1. Display resolution", SCREEN_COLOR_LIGHT_GREEN);
    res_name(lw, lh, name);
    swrite(mid + 9, 5, "[", SCREEN_COLOR_DARK_GRAY);
    swrite(mid + 10, 5, name, SCREEN_COLOR_WHITE);
    swrite(mid + 10 + (int)strlen(name), 5, "]", SCREEN_COLOR_DARK_GRAY);
    swrite(mid - 14, 8, "[1] open, ESC to exit", SCREEN_COLOR_DARK_GRAY);
    sflush();
}

void settings_run(void)
{
    screen_set_cursor_visible(0);
    ssetup();

    for (;;) {
        draw_settings();
        key_event_t e = kbd_get_event();
        if (e.key == KEY_ESC) break;
        if (e.key == KEY_ENTER || e.ch == '1')
            submenu_resolution();
    }

    screen_set_cursor_visible(1);
    screen_clear();
}