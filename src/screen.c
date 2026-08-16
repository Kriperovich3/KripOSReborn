/* KripOSReborn - display driver: VGA text mode (0xB8000) and/or
   linear framebuffer (multiboot2 framebuffer tag, RGB 24/32 bpp).
   The logical screen is an 80x25 cell buffer; every change is flushed
   to the active output (VGA text memory or the framebuffer with an
   embedded 8x8 console font, cp866: ASCII + Cyrillic + box-drawing). */

#include "common.h"
#include "screen.h"
#include "serial.h"
#include "font8x8.h"

#define VGA_MEMORY 0xB8000
#define VGA_WIDTH  80
#define VGA_HEIGHT 25

#define FB_FONT_W 8
#define FB_FONT_H 8

/* maximum logical grid (144x96 covers 3456x2304 at 3x scale, 2304x1536 at
   2x scale and 1152x768 at 1x without clamping) */
#define CELLS_MAX_W 144
#define CELLS_MAX_H 96

static volatile u16 *vga = (volatile u16 *)VGA_MEMORY;

/* logical cell buffer: color<<8 | char, written by all screen_* functions */
static u16 cells[CELLS_MAX_W * CELLS_MAX_H];

/* logical grid size: 80x25 in VGA text mode, bigger in framebuffer mode */
static int scr_w = VGA_WIDTH;
static int scr_h = VGA_HEIGHT;
static int fb_scale = 1;        /* font pixel scale in framebuffer mode */

static u8 screen_color = 0x0F;      /* white on black */
static u8 screen_cursor_x = 0;
static u8 screen_cursor_y = 0;

/* framebuffer state (active only after screen_fb_init) */
static int  fb_enabled = 0;
static u32  fb_addr = 0;
static u32  fb_pitch = 0;
static u32  fb_w = 0;
static u32  fb_h = 0;
static u32  fb_bpp = 32;            /* 32 or 24 */
static u8   fb_red_pos = 16;
static u8   fb_green_pos = 8;
static u8   fb_blue_pos = 0;
static u32  fb_xoff = 0;            /* text area offset (centered) */
static u32  fb_yoff = 0;
static int  cur_cell_rendered = 0;  /* software cursor cell is inverted */
static int  cur_cell_x = -1;
static int  cur_cell_y = -1;
static int  cursor_visible = 1;     /* games hide the cursor */

/* VGA 16-color palette -> RGB */
static const u8 palette[16][3] = {
    {   0,   0,   0 }, /* black        */
    {   0,   0, 170 }, /* blue         */
    {   0, 170,   0 }, /* green        */
    {   0, 170, 170 }, /* cyan         */
    { 170,   0,   0 }, /* red          */
    { 170,   0, 170 }, /* magenta      */
    { 170,  85,   0 }, /* brown        */
    { 170, 170, 170 }, /* light gray   */
    {  85,  85,  85 }, /* dark gray    */
    {  85,  85, 255 }, /* light blue   */
    {  85, 255,  85 }, /* light green  */
    {  85, 255, 255 }, /* light cyan   */
    { 255,  85,  85 }, /* light red    */
    { 255,  85, 255 }, /* light magenta*/
    { 255, 255,  85 }, /* yellow       */
    { 255, 255, 255 }, /* white        */
};

static void fb_pixel(u32 x, u32 y, u32 rgb)
{
    u8 *p = (u8 *)(fb_addr + y * fb_pitch + x * (fb_bpp / 8));
    if (fb_bpp == 32) {
        *(u32 *)p = rgb;
    } else {
        p[0] = (u8)(rgb & 0xFF);
        p[1] = (u8)((rgb >> 8) & 0xFF);
        p[2] = (u8)((rgb >> 16) & 0xFF);
    }
}

/* Draw one cell (optionally inverted for the software cursor) */
static void fb_draw_cell(int cx, int cy, int invert)
{
    u16 v = cells[cy * scr_w + cx];
    u8  fg = (u8)((v >> 8) & 0x0F);   /* attribute: low nibble = fg */
    u8  bg = (u8)((v >> 12) & 0x0F);  /* high nibble = bg */
    if (invert) { u8 t = fg; fg = bg; bg = t; }
    const u8 *glyph = font8x8[(u8)v & 0xFF];

    u32 x0 = fb_xoff + (u32)cx * FB_FONT_W * fb_scale;
    u32 y0 = fb_yoff + (u32)cy * FB_FONT_H * fb_scale;
    u32 frgb = (u32)palette[fg & 0xF][0] << fb_red_pos
             | (u32)palette[fg & 0xF][1] << fb_green_pos
             | (u32)palette[fg & 0xF][2] << fb_blue_pos;
    u32 brgb = (u32)palette[bg & 0xF][0] << fb_red_pos
             | (u32)palette[bg & 0xF][1] << fb_green_pos
             | (u32)palette[bg & 0xF][2] << fb_blue_pos;

    for (int row = 0; row < FB_FONT_H; row++) {
        u8 bits = glyph[row];
        for (int col = 0; col < FB_FONT_W; col++) {
            u32 colrgb = (bits & (0x80 >> col)) ? frgb : brgb;
            for (int dy = 0; dy < fb_scale; dy++)
                for (int dx = 0; dx < fb_scale; dx++)
                    fb_pixel(x0 + (u32)col * fb_scale + (u32)dx,
                             y0 + (u32)row * fb_scale + (u32)dy, colrgb);
        }
    }
}

/* write one cell (char+color) to the active output */
static void flush_cell(int x, int y)
{
    u16 v = cells[y * scr_w + x];
    if (fb_enabled) {
        fb_draw_cell(x, y, 0);
    } else {
        vga[y * VGA_WIDTH + x] = v;
    }
}

/* software cursor (framebuffer has no hardware text cursor) */
static void render_cursor(void)
{
    if (!fb_enabled) return;
    if (!cursor_visible) return;
    if (cur_cell_rendered) {
        fb_draw_cell(cur_cell_x, cur_cell_y, 0);
        cur_cell_rendered = 0;
    }
    cur_cell_x = screen_cursor_x;
    cur_cell_y = screen_cursor_y;
    fb_draw_cell(cur_cell_x, cur_cell_y, 1);
    cur_cell_rendered = 1;
}

static void update_cursor(void)
{
    u16 pos = (u16)screen_cursor_y * VGA_WIDTH + screen_cursor_x;
    outb(0x3D4, 14);
    outb(0x3D5, (u8)(pos >> 8));
    outb(0x3D4, 15);
    outb(0x3D5, (u8)(pos & 0xFF));
    render_cursor();
}

void screen_init(void)
{
    scr_w = VGA_WIDTH;
    scr_h = VGA_HEIGHT;
    fb_scale = 1;
    for (int i = 0; i < scr_w * scr_h; i++)
        cells[i] = 0x0F00 | ' ';
    screen_cursor_x = 0;
    screen_cursor_y = 0;
    update_cursor();
}

/* switch to a linear framebuffer provided by GRUB (multiboot2 tag) */
void screen_fb_init(u32 addr, u32 pitch, u32 width, u32 height, u32 bpp,
                    u8 red_pos, u8 green_pos, u8 blue_pos)
{
    if (!addr || (bpp != 24 && bpp != 32)) return;
    fb_addr = addr;
    fb_pitch = pitch;
    fb_w = width;
    fb_h = height;
    fb_bpp = bpp;
    fb_red_pos = red_pos;
    fb_green_pos = green_pos;
    fb_blue_pos = blue_pos;

    /* fill the whole screen: pick the largest font scale (3x, 2x, 1x)
       that still fits the whole grid into the cell buffer, so the text
       area covers the full framebuffer (no centering / letterboxing) */
    int scale;
    for (scale = 3; scale >= 1; scale--)
        if ((int)(width / (FB_FONT_W * scale)) <= CELLS_MAX_W &&
            (int)(height / (FB_FONT_H * scale)) <= CELLS_MAX_H)
            break;
    fb_scale = scale;
    scr_w = (int)(width / (FB_FONT_W * fb_scale));
    scr_h = (int)(height / (FB_FONT_H * fb_scale));
    if (scr_w < 1) scr_w = 1;
    if (scr_h < 1) scr_h = 1;
    if (scr_w > CELLS_MAX_W) scr_w = CELLS_MAX_W;
    if (scr_h > CELLS_MAX_H) scr_h = CELLS_MAX_H;
    fb_xoff = 0;
    fb_yoff = 0;

    fb_enabled = 1;
    screen_clear();
}

void screen_set_color(u8 color) { screen_color = color; }
u8   screen_get_color(void)     { return screen_color; }

void screen_putchar_at(char c, u8 x, u8 y, u8 color)
{
    if (x >= scr_w || y >= scr_h) return;
    cells[y * scr_w + x] = (u16)color << 8 | (u8)c;
    flush_cell(x, y);
}

void screen_scroll(void)
{
    /* drop the software cursor before shifting cells */
    if (fb_enabled && cur_cell_rendered) {
        fb_draw_cell(cur_cell_x, cur_cell_y, 0);
        cur_cell_rendered = 0;
    }
    for (int y = 0; y < scr_h - 1; y++)
        for (int x = 0; x < scr_w; x++) {
            cells[y * scr_w + x] = cells[(y + 1) * scr_w + x];
            flush_cell(x, y);
        }
    for (int x = 0; x < scr_w; x++) {
        cells[(scr_h - 1) * scr_w + x] = 0x0F00 | ' ';
        flush_cell(x, scr_h - 1);
    }
    screen_cursor_y = scr_h - 1;
}

void screen_putchar(char c)
{
    serial_putchar(c);
    if (c == '\n') {
        screen_cursor_x = 0;
        screen_cursor_y++;
    } else if (c == '\r') {
        screen_cursor_x = 0;
    } else if (c == '\t') {
        screen_cursor_x = (u8)((screen_cursor_x + 4) & ~3);
    } else if (c == '\b') {
        if (screen_cursor_x > 0) {
            screen_cursor_x--;
            screen_putchar_at(' ', screen_cursor_x, screen_cursor_y, screen_color);
        }
    } else {
        screen_putchar_at(c, screen_cursor_x, screen_cursor_y, screen_color);
        screen_cursor_x++;
    }

    if (screen_cursor_x >= scr_w) {
        screen_cursor_x = 0;
        screen_cursor_y++;
    }
    if (screen_cursor_y >= scr_h)
        screen_scroll();
    update_cursor();
}

void screen_write(const char *s)
{
    while (*s)
        screen_putchar(*s++);
}

void screen_write_color(const char *s, u8 color)
{
    u8 old = screen_color;
    screen_color = color;
    screen_write(s);
    screen_color = old;
}

void screen_clear(void)
{
    for (int i = 0; i < scr_w * scr_h; i++)
        cells[i] = 0x0F00 | ' ';
    if (fb_enabled) {
        for (u32 y = 0; y < fb_h; y++) {
            u8 *row = (u8 *)(fb_addr + y * fb_pitch);
            for (u32 x = 0; x < fb_w * (fb_bpp / 8); x++)
                row[x] = 0;
        }
    } else {
        for (int i = 0; i < scr_w * scr_h; i++)
            vga[i] = 0x0F00 | ' ';
    }
    screen_cursor_x = 0;
    screen_cursor_y = 0;
    update_cursor();
}

void screen_get_cursor(u8 *x, u8 *y) { *x = screen_cursor_x; *y = screen_cursor_y; }
void screen_set_cursor(u8 x, u8 y)
{
    screen_cursor_x = x;
    screen_cursor_y = y;
    update_cursor();
}

/* hide/show the text cursor (games take over the screen) */
void screen_set_cursor_visible(int visible)
{
    cursor_visible = visible;
    if (!fb_enabled) {
        outb(0x3D4, 0x0A);
        u8 v = inb(0x3D5);
        outb(0x3D5, (u8)(visible ? (v & ~0x20) : (v | 0x20)));
        return;
    }
    if (!visible && cur_cell_rendered) {
        fb_draw_cell(cur_cell_x, cur_cell_y, 0);
        cur_cell_rendered = 0;
    }
}

void screen_get_size(u8 *w, u8 *h)
{
    *w = (u8)scr_w;
    *h = (u8)scr_h;
}

void screen_fb_resolution(u32 *w, u32 *h)
{
    if (fb_enabled) {
        *w = fb_w;
        *h = fb_h;
    } else {
        *w = 0;
        *h = 0;
    }
}