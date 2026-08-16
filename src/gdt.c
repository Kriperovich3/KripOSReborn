/* KripOSReborn - GDT setup (flat 32-bit model) */

#include "common.h"
#include "serial.h"
#include "string.h"

typedef struct {
    u16 limit_low;
    u16 base_low;
    u8  base_mid;
    u8  access;
    u8  granularity;
    u8  base_high;
} __attribute__((packed)) gdt_entry_t;

typedef struct {
    u16 limit;
    u32 base;
} __attribute__((packed)) gdt_descriptor_t;

static gdt_entry_t gdt[6];

gdt_descriptor_t _gdt_descriptor;

static void gdt_set_entry(int i, u32 base, u32 limit, u8 access, u8 granularity)
{
    gdt[i].base_low = base & 0xFFFF;
    gdt[i].base_mid = (base >> 16) & 0xFF;
    gdt[i].base_high = (base >> 24) & 0xFF;
    gdt[i].limit_low = limit & 0xFFFF;
    gdt[i].granularity = (limit >> 16) & 0x0F;
    gdt[i].granularity |= granularity & 0xF0;
    gdt[i].access = access;
}

void __cpu_flush_gdt(void *descriptor);
void __cpu_set_ds(u16 selector);

void gdt_init(void)
{
    gdt_set_entry(0, 0, 0, 0, 0);                          /* null */
    gdt_set_entry(1, 0, 0xFFFFF, 0x9A, 0xCF);              /* kernel code  */
    gdt_set_entry(2, 0, 0xFFFFF, 0x92, 0xCF);              /* kernel data  */
    gdt_set_entry(3, 0, 0xFFFFF, 0xFA, 0xCF);              /* user code    */
    gdt_set_entry(4, 0, 0xFFFFF, 0xF2, 0xCF);              /* user data    */
    gdt_set_entry(5, 0, 0xFFFFF, 0x89, 0xCF);              /* TSS (stub)   */

    _gdt_descriptor.limit = sizeof(gdt) - 1;
    _gdt_descriptor.base = (u32)gdt;

    __cpu_flush_gdt(&_gdt_descriptor);
    __cpu_set_ds(0x10);
}
