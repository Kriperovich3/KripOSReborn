#ifndef TIMER_H
#define TIMER_H

#include "common.h"

void timer_init(void);
u32  timer_get_ticks(void);
void sleep_ms(u32 ms);

#endif
