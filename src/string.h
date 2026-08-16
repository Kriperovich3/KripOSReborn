#ifndef STRING_H
#define STRING_H

#include "common.h"

usize strlen(const char *s);
int   strcmp(const char *a, const char *b);
int   strncmp(const char *a, const char *b, usize n);
char *strcpy(char *dst, const char *src);
char *strncpy(char *dst, const char *src, usize n);
char *strcat(char *dst, const char *src);
int   strchr(const char *s, char c);

void *memcpy(void *dst, const void *src, usize n);
void *memset(void *dst, int c, usize n);
int   memcmp(const void *a, const void *b, usize n);

void itoa(u32 value, char *buf, int base);
int  atoi(const char *s);
char *strtok(char *str, char **save);

#endif
