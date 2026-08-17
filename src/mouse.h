#ifndef MOUSE_H
#define MOUSE_H

#include "common.h"

typedef struct {
    int present;   /* 1 = PS/2 mouse found */
    int x, y;      /* position in cells (logical grid) */
    int moved;     /* 1 = moved since the last poll */
    u8  buttons;   /* current: bit0 left, bit1 right, bit2 middle */
    u8  btn_down;  /* buttons pressed since the last poll */
    u8  btn_up;    /* buttons released since the last poll */
} mouse_t;

void mouse_init(void);
void mouse_poll(void);
const mouse_t *mouse_get(void);

#endif
