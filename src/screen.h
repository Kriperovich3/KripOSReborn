#ifndef SCREEN_H
#define SCREEN_H

#include "common.h"

#define SCREEN_COLOR_BLACK       0x00
#define SCREEN_COLOR_BLUE        0x01
#define SCREEN_COLOR_GREEN       0x02
#define SCREEN_COLOR_CYAN        0x03
#define SCREEN_COLOR_RED         0x04
#define SCREEN_COLOR_MAGENTA     0x05
#define SCREEN_COLOR_BROWN       0x06
#define SCREEN_COLOR_LIGHT_GRAY  0x07
#define SCREEN_COLOR_DARK_GRAY   0x08
#define SCREEN_COLOR_LIGHT_BLUE  0x09
#define SCREEN_COLOR_LIGHT_GREEN 0x0A
#define SCREEN_COLOR_LIGHT_CYAN  0x0B
#define SCREEN_COLOR_LIGHT_RED   0x0C
#define SCREEN_COLOR_LIGHT_MAGENTA 0x0D
#define SCREEN_COLOR_YELLOW      0x0E
#define SCREEN_COLOR_WHITE       0x0F

#define SCREEN_WIDTH  80
#define SCREEN_HEIGHT 25

void screen_init(void);
/* Switch to a linear framebuffer console (RGB, 24/32 bpp) if GRUB provided
   one (multiboot2 framebuffer tag). Falls back to VGA text 0xB8000 otherwise. */
void screen_fb_init(u32 addr, u32 pitch, u32 width, u32 height, u32 bpp,
                    u8 red_pos, u8 green_pos, u8 blue_pos);
void screen_set_color(u8 color);
u8   screen_get_color(void);
void screen_putchar_at(char c, u8 x, u8 y, u8 color);
void screen_scroll(void);
void screen_putchar(char c);
void screen_write(const char *s);
void screen_write_color(const char *s, u8 color);
void screen_clear(void);
void screen_get_cursor(u8 *x, u8 *y);
void screen_set_cursor(u8 x, u8 y);
void screen_set_cursor_visible(int visible);
void screen_get_size(u8 *w, u8 *h);

/* cell box size in pixels (framebuffer font scale, 8x8 in text mode) */
void screen_get_cell_box(u32 *cw, u32 *ch);

/* VGA palette color (0-15) -> RGB components */
void screen_palette_rgb(u8 color, u8 *r, u8 *g, u8 *b);

/* framebuffer pixel resolution (0,0 if VGA text mode) */
void screen_fb_resolution(u32 *w, u32 *h);

/* Logical console resolution (screen_set_resolution), 0,0 if VGA text mode */
void screen_logical_resolution(u32 *w, u32 *h);

/* Switch the logical console to the given pixel resolution: the cell grid
   becomes w/8 x h/8 with 1x font scale, centered on the physical
   framebuffer (letterboxed). No-op in VGA text mode. */
void screen_set_resolution(u32 w, u32 h);

#endif
