#ifndef SERIAL_H
#define SERIAL_H

#include "common.h"

void serial_init(void);
void serial_putchar(char c);
void serial_write(const char *s);
int  serial_has_input(void);
char serial_getc(void);

#endif
