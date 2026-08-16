/* KripOSReborn - PIT timer (IRQ0), ~100 Hz tick */

#include "common.h"
#include "idt.h"

#define PIT_FREQ 100

static volatile u32 timer_ticks = 0;

static void timer_handler(registers_t *r)
{
    (void)r;
    timer_ticks++;
}

void timer_init(void)
{
    u32 divisor = 1193182 / PIT_FREQ;
    outb(0x43, 0x36);
    outb(0x40, divisor & 0xFF);
    outb(0x40, (divisor >> 8) & 0xFF);
    irq_register(0, timer_handler);
}

u32 timer_get_ticks(void) { return timer_ticks; }

void sleep_ms(u32 ms)
{
    u32 target = timer_ticks + ms / (1000 / PIT_FREQ);
    while (timer_ticks < target) cpu_halt();
}
