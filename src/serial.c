/* KripOSReborn - COM1 serial port driver (polling) */

#include "common.h"
#include "serial.h"

#define COM1 0x3F8

void serial_init(void)
{
    outb(COM1 + 1, 0x00);    /* disable interrupts */
    outb(COM1 + 3, 0x80);    /* enable DLAB */
    outb(COM1 + 0, 0x03);    /* divisor low: 38400 baud */
    outb(COM1 + 1, 0x00);    /* divisor high */
    outb(COM1 + 3, 0x03);    /* 8N1, DLAB off */
    outb(COM1 + 2, 0xC7);    /* FIFO enable, clear, 14-byte threshold */
    outb(COM1 + 4, 0x0B);    /* IRQs enabled, RTS/DSR set */
}

void serial_putchar(char c)
{
    /* wait for the transmit buffer to be empty */
    while (!(inb(COM1 + 5) & 0x20));
    outb(COM1, c);
    if (c == '\n')
        serial_putchar('\r');
}

void serial_write(const char *s)
{
    while (*s)
        serial_putchar(*s++);
}

int serial_has_input(void)
{
    return inb(COM1 + 5) & 0x01;
}

char serial_getc(void)
{
    while (!(inb(COM1 + 5) & 0x01));
    return (char)inb(COM1);
}
