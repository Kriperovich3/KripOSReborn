/* KripOSReborn - IDT, PIC remap, ISR/IRQ dispatch */

#include "common.h"
#include "screen.h"
#include "string.h"

#define IDT_ENTRIES 256

typedef struct {
    u16 base_low;
    u16 sel;
    u8  zero;
    u8  flags;
    u16 base_high;
} __attribute__((packed)) idt_entry_t;

typedef struct {
    u16 limit;
    u32 base;
} __attribute__((packed)) idt_descriptor_t;

typedef struct {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u32 int_no, err_code;
    u32 eip, cs, eflags, user_esp, user_ss;
} __attribute__((packed)) registers_t;

static idt_entry_t idt[IDT_ENTRIES];
static idt_descriptor_t idt_descriptor;

static void (*irq_handlers[16])(registers_t *);

void _idt_load(void *descriptor);

static const char *exception_names[32] = {
    "Division By Zero",
    "Debug",
    "Non Maskable Interrupt",
    "Breakpoint",
    "Into Detected Overflow",
    "Out of Bounds Index",
    "Invalid Opcode",
    "No Coprocessor",
    "Double Fault",
    "Coprocessor Segment Overrun",
    "Bad TSS",
    "Segment Not Present",
    "Stack Fault",
    "General Protection Fault",
    "Page Fault",
    "Unknown Interrupt",
    "Coprocessor Fault",
    "Alignment Check",
    "Machine Check",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved"
};

static void idt_set_gate(u8 i, u32 base, u16 sel, u8 flags)
{
    idt[i].base_low  = base & 0xFFFF;
    idt[i].base_high = (base >> 16) & 0xFFFF;
    idt[i].sel = sel;
    idt[i].zero = 0;
    idt[i].flags = flags;
}

void idt_init(void)
{
    memset(&idt, 0, sizeof(idt));
    memset(irq_handlers, 0, sizeof(irq_handlers));

    /* remap PIC 8259: IRQ0-7 -> int 32-39, IRQ8-15 -> int 40-47 */
    outb(0x20, 0x11);
    outb(0xA0, 0x11);
    outb(0x21, 0x20);
    outb(0xA1, 0x28);
    outb(0x21, 0x04);
    outb(0xA1, 0x02);
    outb(0x21, 0x01);
    outb(0xA1, 0x01);
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);

    extern void isr0(void); extern void isr1(void); extern void isr2(void);
    extern void isr3(void); extern void isr4(void); extern void isr5(void);
    extern void isr6(void); extern void isr7(void); extern void isr8(void);
    extern void isr9(void); extern void isr10(void); extern void isr11(void);
    extern void isr12(void); extern void isr13(void); extern void isr14(void);
    extern void isr15(void); extern void isr16(void); extern void isr17(void);
    extern void isr18(void); extern void isr19(void); extern void isr20(void);
    extern void isr21(void); extern void isr22(void); extern void isr23(void);
    extern void isr24(void); extern void isr25(void); extern void isr26(void);
    extern void isr27(void); extern void isr28(void); extern void isr29(void);
    extern void isr30(void); extern void isr31(void);

    extern void irq0(void); extern void irq1(void); extern void irq2(void);
    extern void irq3(void); extern void irq4(void); extern void irq5(void);
    extern void irq6(void); extern void irq7(void); extern void irq8(void);
    extern void irq9(void); extern void irq10(void); extern void irq11(void);
    extern void irq12(void); extern void irq13(void); extern void irq14(void);
    extern void irq15(void);

    void *stubs[] = {
        isr0, isr1, isr2, isr3, isr4, isr5, isr6, isr7,
        isr8, isr9, isr10, isr11, isr12, isr13, isr14, isr15,
        isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23,
        isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31
    };
    for (int i = 0; i < 32; i++)
        idt_set_gate(i, (u32)stubs[i], 0x08, 0x8E);

    void *irqs[] = {
        irq0, irq1, irq2, irq3, irq4, irq5, irq6, irq7,
        irq8, irq9, irq10, irq11, irq12, irq13, irq14, irq15
    };
    for (int i = 0; i < 16; i++)
        idt_set_gate(32 + i, (u32)irqs[i], 0x08, 0x8E);

    idt_descriptor.limit = sizeof(idt) - 1;
    idt_descriptor.base = (u32)&idt;
    _idt_load(&idt_descriptor);
}

void isr_handler(registers_t *r)
{
    if (r->int_no < 32) {
        u8 x, y;
        screen_get_cursor(&x, &y);
        screen_set_color(SCREEN_COLOR_LIGHT_RED);
        screen_write("\n*** KERNEL EXCEPTION: ");
        screen_write(exception_names[r->int_no]);
        screen_write(" (int ");
        char buf[16];
        itoa(r->int_no, buf, 10);
        screen_write(buf);
        screen_write(", error 0x");
        itoa(r->err_code, buf, 16);
        screen_write(buf);
        screen_write(")\nEIP=0x");
        itoa(r->eip, buf, 16);
        screen_write(buf);
        screen_write("\n");
        screen_set_color(SCREEN_COLOR_WHITE);
        for (;;) cpu_halt();
    }
}

void irq_ack(int irq)
{
    if (irq >= 8) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

void irq_handler(registers_t *r)
{
    int irq = r->int_no - 32;
    irq_ack(irq);
    if (irq < 16 && irq_handlers[irq])
        irq_handlers[irq](r);
}

void irq_register(int irq, void (*handler)(registers_t *))
{
    if (irq < 16) {
        irq_handlers[irq] = handler;
        /* unmask the IRQ in the PIC */
        if (irq < 8)
            outb(0x21, inb(0x21) & ~(u8)(1 << irq));
        else
            outb(0xA1, inb(0xA1) & ~(u8)(1 << (irq - 8)));
    }
}
