/* KripOSReborn - minimal string / memory helpers (freestanding, no libc) */

#include "common.h"
#include "string.h"

usize strlen(const char *s)
{
    const char *p = s;
    while (*p) p++;
    return (usize)(p - s);
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)((u8)*a - (u8)*b);
}

int strncmp(const char *a, const char *b, usize n)
{
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (int)((u8)*a - (u8)*b);
}

char *strcpy(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++));
    return dst;
}

char *strncpy(char *dst, const char *src, usize n)
{
    usize i = 0;
    while (i < n && src[i]) { dst[i] = src[i]; i++; }
    while (i < n) { dst[i] = 0; i++; }
    return dst;
}

char *strcat(char *dst, const char *src)
{
    char *d = dst + strlen(dst);
    strcpy(d, src);
    return dst;
}

int strchr(const char *s, char c)
{
    for (usize i = 0; s[i]; i++)
        if (s[i] == c) return (int)i;
    return -1;
}

void *memcpy(void *dst, const void *src, usize n)
{
    u8 *d = dst;
    const u8 *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, usize n)
{
    u8 *d = dst;
    while (n--) *d++ = (u8)c;
    return dst;
}

int memcmp(const void *a, const void *b, usize n)
{
    const u8 *x = a, *y = b;
    while (n--) {
        if (*x != *y) return (int)*x - (int)*y;
        x++; y++;
    }
    return 0;
}

void itoa(u32 value, char *buf, int base)
{
    char tmp[33];
    int i = 0;
    int negative = 0;

    if (value == 0) {
        buf[0] = '0';
        buf[1] = 0;
        return;
    }
    if (base == 10 && (i32)value < 0) {
        negative = 1;
        value = (u32)(-(i32)value);
    }
    while (value > 0) {
        int d = value % base;
        tmp[i++] = d < 10 ? '0' + d : 'A' + d - 10;
        value /= base;
    }
    int n = 0;
    if (negative) buf[n++] = '-';
    while (i > 0) buf[n++] = tmp[--i];
    buf[n] = 0;
}

int atoi(const char *s)
{
    int r = 0;
    int sign = 1;
    while (*s == ' ') s++;
    if (*s == '-') { sign = -1; s++; }
    while (*s >= '0' && *s <= '9') {
        r = r * 10 + (*s - '0');
        s++;
    }
    return r * sign;
}

/* Split 'str' into tokens by spaces. Returns pointer to next token or NULL. */
char *strtok(char *str, char **save)
{
    char *p = str ? str : *save;
    if (!p) return NULL;
    while (*p == ' ') p++;
    if (*p == 0) { *save = NULL; return NULL; }
    char *tok = p;
    while (*p && *p != ' ') p++;
    if (*p) { *p = 0; *save = p + 1; }
    else *save = NULL;
    return tok;
}
