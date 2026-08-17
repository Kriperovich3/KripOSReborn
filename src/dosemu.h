/* KripOSReborn - DOS emulation: 8086 interpreter (software CPU).
 * Runs 16-bit real-mode .COM/.EXE programs inside the 32-bit kernel.
 * The interpreter implements the full 8086 instruction set plus the
 * commonly used 186 extensions (PUSHA/POPA, IMUL imm, shifts by imm,
 * ENTER/LEAVE). 386+ opcodes (0x0F prefix) are not supported. */

#ifndef DOSEMU_H
#define DOSEMU_H

#include "common.h"

#define DOS_MEM_SIZE 0x100000   /* 1 MB flat address space (A20-off wrap) */

typedef struct {
    u16 ax, bx, cx, dx, si, di, bp, sp;
    u16 ip;
    u16 cs, ds, es, ss;
    u16 flags;
} dos_cpu_t;

extern u8        dos_mem[DOS_MEM_SIZE];
extern dos_cpu_t dos_cpu;

/* callbacks set by the DOS layer */
typedef int (*dos_int_fn)(u8 n);        /* returns 1 if handled */
typedef int (*dos_break_fn)(void);      /* returns 1 to abort execution */
void dosemu_set_int_handler(dos_int_fn fn);
void dosemu_set_break_handler(dos_break_fn fn);

void dosemu_reset(void);
/* run until halt. returns: 0 = program halted, 1 = step limit, -1 = break */
int  dosemu_exec(u32 max_steps);
void dosemu_halt(void);

/* 20-bit physical address from segment:offset (wraps like A20 off) */
static inline u32 dos_pt(u16 seg, u16 off)
{
    return (((u32)seg << 4) + off) & 0xFFFFF;
}

static inline u8  dos_rd8(u32 a)  { return dos_mem[a & 0xFFFFF]; }
static inline u16 dos_rd16(u32 a)
{
    a &= 0xFFFFF;
    return (u16)dos_mem[a] | (u16)(dos_mem[(a + 1) & 0xFFFFF] << 8);
}
static inline void dos_wr8(u32 a, u8 v)  { dos_mem[a & 0xFFFFF] = v; }
static inline void dos_wr16(u32 a, u16 v)
{
    a &= 0xFFFFF;
    dos_mem[a] = (u8)v;
    dos_mem[(a + 1) & 0xFFFFF] = (u8)(v >> 8);
}

#endif