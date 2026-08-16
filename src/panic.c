/* KripOSReborn - fatal error handling */

#include "common.h"
#include "screen.h"

void kernel_panic(const char *msg)
{
    cpu_cli();
    screen_set_color(SCREEN_COLOR_WHITE | (SCREEN_COLOR_RED << 4));
    screen_write("\n*** KERNEL PANIC ***\n");
    screen_write(msg);
    screen_write("\nSystem halted.\n");
    for (;;) cpu_halt();
}
