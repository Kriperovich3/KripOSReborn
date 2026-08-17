/* KripOSReborn - common kernel types, ports, low-level helpers */

#ifndef COMMON_H
#define COMMON_H

#include <stdint.h>
#include <stddef.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  i32;
typedef size_t   usize;

#define KERNEL_NAME    "KripOSReborn 32 bit Kernel"
#define KERNEL_VERSION "KripOSReborn 1.0-DEV-7"
#define KERNEL_CODENAME "paint"

/* x86 port I/O */
static inline void outb(u16 port, u8 val)  { __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port)); }
static inline u8   inb(u16 port)           { u8 r; __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port)); return r; }
static inline void outw(u16 port, u16 val) { __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port)); }
static inline u16  inw(u16 port)           { u16 r; __asm__ volatile("inw %1, %0" : "=a"(r) : "Nd"(port)); return r; }
static inline void io_wait(void)           { outb(0x80, 0); }

static inline void cpu_halt(void)      { __asm__ volatile("hlt"); }
static inline void cpu_cli(void)       { __asm__ volatile("cli"); }
static inline void cpu_sti(void)       { __asm__ volatile("sti"); }

static inline void outl(u32 port, u32 val) { __asm__ volatile("outl %0, %1" : : "a"(val), "d"((u16)port)); }
static inline u32  inl(u32 port)           { u32 r; __asm__ volatile("inl %1, %0" : "=a"(r) : "d"((u16)port)); return r; }

void kmain(u32 magic, u32 mbi_addr);

void *kmalloc(usize size);
void  kfree(void *ptr);
usize kmalloc_used(void);

void kernel_panic(const char *msg);

#endif
