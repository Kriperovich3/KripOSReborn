#ifndef IDT_H
#define IDT_H

#include "common.h"

typedef struct {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u32 int_no, err_code;
    u32 eip, cs, eflags, user_esp, user_ss;
} __attribute__((packed)) registers_t;

void idt_init(void);
void irq_register(int irq, void (*handler)(registers_t *));

#endif
