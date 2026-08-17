/* KripOSReborn - 8086 interpreter (software CPU for DOS programs).
 *
 * Emulates a 16-bit 8086 CPU over a flat 1 MB address space with
 * A20-off wrap-around. Covers the complete 8086 opcode map plus
 * useful 186 extensions. IN/OUT and WAIT are no-ops, x87 (D8-DF)
 * and 386+ instructions (0x0F) abort with an "unsupported" error.
 *
 * The DOS layer (dos.c) hooks INT handlers and a break callback so
 * the guest can use DOS/BIOS services through KripOS kernel calls.
 */

#include <string.h>
#include "common.h"
#include "dosemu.h"
#include "screen.h"
#include "serial.h"

typedef int8_t  i8;
typedef int16_t i16;

/* forward decls */
static void dos_int(u8 n);
void dos_int_error(u8 n);
static void unsupported(u8 op);

u8        dos_mem[DOS_MEM_SIZE];
dos_cpu_t dos_cpu;

static dos_int_fn   int_handler = NULL;
static dos_break_fn break_handler = NULL;
static int halted = 0;

/* ---- flags ---- */
#define F_CF 0x0001
#define F_PF 0x0004
#define F_AF 0x0010
#define F_ZF 0x0040
#define F_SF 0x0080
#define F_TF 0x0100
#define F_IF 0x0200
#define F_DF 0x0400
#define F_OF 0x0800

/* ---- register halves ---- */
#define AL()  (u8)(dos_cpu.ax & 0xFF)
#define AH()  (u8)(dos_cpu.ax >> 8)
#define CL()  (u8)(dos_cpu.cx & 0xFF)
#define CH()  (u8)(dos_cpu.cx >> 8)
#define DL()  (u8)(dos_cpu.dx & 0xFF)
#define DH()  (u8)(dos_cpu.dx >> 8)
#define BL()  (u8)(dos_cpu.bx & 0xFF)
#define BH()  (u8)(dos_cpu.bx >> 8)
#define setAL(v) do { dos_cpu.ax = (u16)((dos_cpu.ax & 0xFF00) | (v)); } while (0)
#define setAH(v) do { dos_cpu.ax = (u16)((dos_cpu.ax & 0x00FF) | ((v) << 8)); } while (0)
#define setCL(v) do { dos_cpu.cx = (u16)((dos_cpu.cx & 0xFF00) | (v)); } while (0)
#define setCH(v) do { dos_cpu.cx = (u16)((dos_cpu.cx & 0x00FF) | ((v) << 8)); } while (0)
#define setDL(v) do { dos_cpu.dx = (u16)((dos_cpu.dx & 0xFF00) | (v)); } while (0)
#define setDH(v) do { dos_cpu.dx = (u16)((dos_cpu.dx & 0x00FF) | ((v) << 8)); } while (0)
#define setBL(v) do { dos_cpu.bx = (u16)((dos_cpu.bx & 0xFF00) | (v)); } while (0)
#define setBH(v) do { dos_cpu.bx = (u16)((dos_cpu.bx & 0x00FF) | ((v) << 8)); } while (0)

static inline int flag(u16 f) { return (dos_cpu.flags & f) ? 1 : 0; }
static inline void setf(u16 f)   { dos_cpu.flags |= f; }
static inline void clrf(u16 f)   { dos_cpu.flags &= (u16)~f; }

/* ---- fetch ---- */
static inline u8 fetch8(void)
{
    u8 v = dos_rd8(dos_pt(dos_cpu.cs, dos_cpu.ip));
    dos_cpu.ip++;
    return v;
}
static inline u16 fetch16(void)
{
    u16 v = dos_rd16(dos_pt(dos_cpu.cs, dos_cpu.ip));
    dos_cpu.ip += 2;
    return v;
}

/* ---- stack ---- */
static inline void push16(u16 v)
{
    dos_cpu.sp -= 2;
    dos_wr16(dos_pt(dos_cpu.ss, dos_cpu.sp), v);
}
static inline u16 pop16(void)
{
    u16 v = dos_rd16(dos_pt(dos_cpu.ss, dos_cpu.sp));
    dos_cpu.sp += 2;
    return v;
}

/* ---- flags helpers ---- */
static int parity8(u8 v)
{
    v ^= (u8)(v >> 4);
    v &= 0xF;
    return (0x9669 >> v) & 1;
}

static u16 flags_add8(u16 f, u8 a, u8 b, u8 r, int cf)
{
    f &= (u16)~(F_CF | F_OF | F_SF | F_ZF | F_AF | F_PF);
    if (r & 0x80) f |= F_SF;
    if (!r)      f |= F_ZF;
    if (parity8(r)) f |= F_PF;
    if ((a ^ b ^ r) & 0x10) f |= F_AF;
    if (((a ^ r) & (b ^ r)) & 0x80) f |= F_OF;
    if ((u16)a + b + cf > 0xFF) f |= F_CF;
    return f;
}

static u16 flags_add16(u16 f, u16 a, u16 b, u16 r, int cf)
{
    f &= (u16)~(F_CF | F_OF | F_SF | F_ZF | F_AF | F_PF);
    if (r & 0x8000) f |= F_SF;
    if (!r)         f |= F_ZF;
    if (parity8((u8)r)) f |= F_PF;
    if ((a ^ b ^ r) & 0x10) f |= F_AF;
    if (((a ^ r) & (b ^ r)) & 0x8000) f |= F_OF;
    if ((u32)a + b + cf > 0xFFFF) f |= F_CF;
    return f;
}

static u16 flags_sub8(u16 f, u8 a, u8 b, u8 r, int cf)
{
    f &= (u16)~(F_CF | F_OF | F_SF | F_ZF | F_AF | F_PF);
    if (r & 0x80) f |= F_SF;
    if (!r)      f |= F_ZF;
    if (parity8(r)) f |= F_PF;
    if ((a ^ b ^ r) & 0x10) f |= F_AF;
    if (((a ^ b) & (a ^ r)) & 0x80) f |= F_OF;
    if ((u16)a < (u16)b + cf) f |= F_CF;
    return f;
}

static u16 flags_sub16(u16 f, u16 a, u16 b, u16 r, int cf)
{
    f &= (u16)~(F_CF | F_OF | F_SF | F_ZF | F_AF | F_PF);
    if (r & 0x8000) f |= F_SF;
    if (!r)         f |= F_ZF;
    if (parity8((u8)r)) f |= F_PF;
    if ((a ^ b ^ r) & 0x10) f |= F_AF;
    if (((a ^ b) & (a ^ r)) & 0x8000) f |= F_OF;
    if ((u32)a < (u32)b + cf) f |= F_CF;
    return f;
}

static u16 flags_logic(u16 f, u16 r, int w)
{
    u16 m = w ? 0x8000 : 0x80;
    f &= (u16)~(F_CF | F_OF | F_SF | F_ZF | F_PF);
    clrf(F_AF);
    if (r & m) f |= F_SF;
    if (!r)    f |= F_ZF;
    if (parity8((u8)r)) f |= F_PF;
    return f;
}

static u16 flags_incdec(u16 f, u16 r, u16 old, int w, int dec)
{
    u16 m = w ? 0x8000 : 0x80;
    f &= (u16)~(F_OF | F_SF | F_ZF | F_AF | F_PF);
    if (r & m) f |= F_SF;
    if (!r)    f |= F_ZF;
    if ((r ^ old) & 0x10) f |= F_AF;
    if (dec ? (old & ~r & m) : (~old & r & m)) f |= F_OF;
    if (parity8((u8)r)) f |= F_PF;
    return f;
}

/* ---- ModRM ---- */
typedef struct { int mod, reg, rm; } modrm_t;

static modrm_t decode_modrm(void)
{
    u8 b = fetch8();
    modrm_t m;
    m.mod = (b >> 6) & 3;
    m.reg = (b >> 3) & 7;
    m.rm  = b & 7;
    return m;
}

static u16 reg16(int i)
{
    switch (i) {
    case 0: return dos_cpu.ax;
    case 1: return dos_cpu.cx;
    case 2: return dos_cpu.dx;
    case 3: return dos_cpu.bx;
    case 4: return dos_cpu.sp;
    case 5: return dos_cpu.bp;
    case 6: return dos_cpu.si;
    default: return dos_cpu.di;
    }
}

static void set_reg16(int i, u16 v)
{
    switch (i) {
    case 0: dos_cpu.ax = v; break;
    case 1: dos_cpu.cx = v; break;
    case 2: dos_cpu.dx = v; break;
    case 3: dos_cpu.bx = v; break;
    case 4: dos_cpu.sp = v; break;
    case 5: dos_cpu.bp = v; break;
    case 6: dos_cpu.si = v; break;
    default: dos_cpu.di = v; break;
    }
}

static u8 reg8(int i)
{
    switch (i) {
    case 0: return AL();
    case 1: return CL();
    case 2: return DL();
    case 3: return BL();
    case 4: return AH();
    case 5: return CH();
    case 6: return DH();
    default: return BH();
    }
}

static void set_reg8(int i, u8 v)
{
    switch (i) {
    case 0: setAL(v); break;
    case 1: setCL(v); break;
    case 2: setDL(v); break;
    case 3: setBL(v); break;
    case 4: setAH(v); break;
    case 5: setCH(v); break;
    case 6: setDH(v); break;
    default: setBH(v); break;
    }
}

/* segment override state: 0=DS default, 1=ES, 2=SS, 3=CS */
static int seg_ov = 0;

static u16 mem_seg(void)
{
    switch (seg_ov) {
    case 1: return dos_cpu.es;
    case 2: return dos_cpu.ss;
    case 3: return dos_cpu.cs;
    default: return dos_cpu.ds;
    }
}

/* effective address (mod 0/1/2); returns segment in *seg */
static u16 ea16(const modrm_t *m, u16 *seg)
{
    u16 base;
    *seg = dos_cpu.ds;
    switch (m->rm) {
    case 0: base = dos_cpu.bx + dos_cpu.si; break;
    case 1: base = dos_cpu.bx + dos_cpu.di; break;
    case 2: base = dos_cpu.bp + dos_cpu.si; *seg = dos_cpu.ss; break;
    case 3: base = dos_cpu.bp + dos_cpu.di; *seg = dos_cpu.ss; break;
    case 4: base = dos_cpu.si; break;
    case 5: base = dos_cpu.di; break;
    case 6:
        if (m->mod == 0) {
            base = fetch16();
        } else {
            base = dos_cpu.bp;
        }
        break;
    default: base = dos_cpu.bx; break;
    }
    if (m->mod == 1) base = (u16)(base + (i8)fetch8());
    if (m->mod == 2) base += fetch16();
    return base;
}

static u8  rd8_ea(const modrm_t *m)
{
    if (m->mod == 3) return reg8(m->rm);
    u16 seg;
    u16 ea = ea16(m, &seg);
    return dos_rd8(dos_pt(seg, ea));
}

static u16 rd16_ea(const modrm_t *m)
{
    if (m->mod == 3) return reg16(m->rm);
    u16 seg;
    u16 ea = ea16(m, &seg);
    return dos_rd16(dos_pt(seg, ea));
}

static void wr8_ea(const modrm_t *m, u8 v)
{
    if (m->mod == 3) { set_reg8(m->rm, v); return; }
    u16 seg;
    u16 ea = ea16(m, &seg);
    dos_wr8(dos_pt(seg, ea), v);
}

static void wr16_ea(const modrm_t *m, u16 v)
{
    if (m->mod == 3) { set_reg16(m->rm, v); return; }
    u16 seg;
    u16 ea = ea16(m, &seg);
    dos_wr16(dos_pt(seg, ea), v);
}

/* ---- conditions (Jcc) ---- */
static int cond(int cc)
{
    switch (cc) {
    case 0x0: return flag(F_OF);
    case 0x1: return !flag(F_OF);
    case 0x2: return flag(F_CF);
    case 0x3: return !flag(F_CF);
    case 0x4: return flag(F_ZF);
    case 0x5: return !flag(F_ZF);
    case 0x6: return flag(F_CF) || flag(F_ZF);
    case 0x7: return !(flag(F_CF) || flag(F_ZF));
    case 0x8: return flag(F_SF);
    case 0x9: return !flag(F_SF);
    case 0xA: return flag(F_PF);
    case 0xB: return !flag(F_PF);
    case 0xC: return flag(F_SF) != flag(F_OF);
    case 0xD: return flag(F_SF) == flag(F_OF);
    case 0xE: return flag(F_ZF) || (flag(F_SF) != flag(F_OF));
    default:  return !(flag(F_ZF) || (flag(F_SF) != flag(F_OF)));
    }
}

/* ---- group 1 (ADD/OR/ADC/SBB/AND/SUB/XOR/CMP with imm) ----
 * 0x80/0x81/0x82/0x83: kind comes from the ModRM reg field,
 * imm8 for 0x80/0x82, imm16 for 0x81, sign-extended imm8 for 0x83. */
static void grp1_imm(int w, int sign_ext)
{
    modrm_t m = decode_modrm();
    int kind = m.reg;
    u16 imm;
    if (sign_ext) imm = (u16)(i16)(i8)fetch8();
    else if (w) imm = fetch16();
    else imm = fetch8();

    if (w) {
        u16 a = rd16_ea(&m);
        u16 r;
        switch (kind) {
        case 0: r = a + imm; dos_cpu.flags = flags_add16(dos_cpu.flags, a, imm, r, 0); wr16_ea(&m, r); break;
        case 1: r = a | imm; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); wr16_ea(&m, r); break;
        case 2: r = a + imm + flag(F_CF); dos_cpu.flags = flags_add16(dos_cpu.flags, a, imm, r, flag(F_CF)); wr16_ea(&m, r); break;
        case 3: r = a - imm - flag(F_CF); dos_cpu.flags = flags_sub16(dos_cpu.flags, a, imm, r, flag(F_CF)); wr16_ea(&m, r); break;
        case 4: r = a & imm; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); wr16_ea(&m, r); break;
        case 5: r = a - imm; dos_cpu.flags = flags_sub16(dos_cpu.flags, a, imm, r, 0); wr16_ea(&m, r); break;
        case 6: r = a ^ imm; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); wr16_ea(&m, r); break;
        case 7: r = a - imm; dos_cpu.flags = flags_sub16(dos_cpu.flags, a, imm, r, 0); break;
        }
    } else {
        u8 a = rd8_ea(&m);
        u8 im = (u8)imm;
        u8 r;
        switch (kind) {
        case 0: r = a + im; dos_cpu.flags = flags_add8(dos_cpu.flags, a, im, r, 0); wr8_ea(&m, r); break;
        case 1: r = a | im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); wr8_ea(&m, r); break;
        case 2: r = a + im + flag(F_CF); dos_cpu.flags = flags_add8(dos_cpu.flags, a, im, r, flag(F_CF)); wr8_ea(&m, r); break;
        case 3: r = a - im - flag(F_CF); dos_cpu.flags = flags_sub8(dos_cpu.flags, a, im, r, flag(F_CF)); wr8_ea(&m, r); break;
        case 4: r = a & im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); wr8_ea(&m, r); break;
        case 5: r = a - im; dos_cpu.flags = flags_sub8(dos_cpu.flags, a, im, r, 0); wr8_ea(&m, r); break;
        case 6: r = a ^ im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); wr8_ea(&m, r); break;
        case 7: r = a - im; dos_cpu.flags = flags_sub8(dos_cpu.flags, a, im, r, 0); break;
        }
    }
}

/* ---- group 2 (shifts/rotates), cnt_mode: 0 = CL, 1 = imm8 (186) ---- */
static void grp2(int w, int cnt_mode)
{
    modrm_t m = decode_modrm();
    int kind = m.reg;
    int cnt = cnt_mode == 1 ? fetch8() : (cnt_mode == 2 ? 1 : CL());
    u16 val = w ? rd16_ea(&m) : rd8_ea(&m);
    u16 top = w ? 0x8000 : 0x80;
    u16 old_top = val & top;
    int i;
    u16 cf = flag(F_CF);

    cnt &= 0x1F;
    if (!cnt) return;

    for (i = 0; i < cnt; i++) {
        switch (kind) {
        case 0: /* ROL */
            cf = val & top;
            val = (u16)((val << 1) | (cf ? 1 : 0));
            break;
        case 1: /* ROR */
            cf = val & 1;
            val = (u16)((val >> 1) | (cf ? top : 0));
            break;
        case 2: /* RCL */
            {
                u16 c = cf;
                cf = val & top;
                val = (u16)((val << 1) | (c ? 1 : 0));
            }
            break;
        case 3: /* RCR */
            {
                u16 c = cf;
                cf = val & 1;
                val = (u16)((val >> 1) | (c ? top : 0));
            }
            break;
        case 4: /* SHL/SAL */
            cf = (val & top) ? 1 : 0;
            val <<= 1;
            break;
        case 5: /* SHR */
            cf = val & 1;
            val >>= 1;
            break;
        case 6: /* SAL (same as SHL) */
            cf = (val & top) ? 1 : 0;
            val <<= 1;
            break;
        case 7: /* SAR */
            cf = val & 1;
            val = (u16)((i16)val >> 1);
            break;
        }
    }

    /* flags: CF from last shift; OF valid only for count==1 */
    u16 f = dos_cpu.flags;
    f &= (u16)~(F_CF | F_OF | F_SF | F_ZF | F_AF | F_PF);
    if (val & top) f |= F_SF;
    if (!val)      f |= F_ZF;
    if (parity8((u8)val)) f |= F_PF;
    if (cnt == 1) {
        if (kind == 5) {              /* SHR: OF = old top bit */
            if (old_top) f |= F_OF;
        } else if (kind == 7) {       /* SAR: OF = 0 */
        } else if (kind <= 3) {       /* rotates: OF = CF ^ new top */
            if ((cf ? 1 : 0) != ((val & top) ? 1 : 0)) f |= F_OF;
        } else {                      /* SHL: OF = CF ^ new top */
            if (cf != ((val & top) ? 1 : 0)) f |= F_OF;
        }
    }
    if (cf) f |= F_CF;
    dos_cpu.flags = f;

    if (w) wr16_ea(&m, val); else wr8_ea(&m, (u8)val);
}

/* ---- group 3 (F6/F7) ---- */
static void grp3(int w)
{
    modrm_t m = decode_modrm();
    switch (m.reg) {
    case 0: /* TEST r/m,imm */
        if (w) {
            u16 v = rd16_ea(&m);
            u16 im = fetch16();
            dos_cpu.flags = flags_logic(dos_cpu.flags, (u16)(v & im), 1);
        } else {
            u8 v = rd8_ea(&m);
            u8 im = fetch8();
            dos_cpu.flags = flags_logic(dos_cpu.flags, (u16)(v & im), 0);
        }
        break;
    case 2: /* NOT */
        if (w) wr16_ea(&m, (u16)~rd16_ea(&m));
        else   wr8_ea(&m, (u8)~rd8_ea(&m));
        break;
    case 3: /* NEG */
        if (w) {
            u16 v = rd16_ea(&m);
            u16 r = (u16)-v;
            dos_cpu.flags = flags_sub16(dos_cpu.flags, 0, v, r, 0);
            wr16_ea(&m, r);
        } else {
            u8 v = rd8_ea(&m);
            u8 r = (u8)-v;
            dos_cpu.flags = flags_sub8(dos_cpu.flags, 0, v, r, 0);
            wr8_ea(&m, r);
        }
        break;
    case 4: /* MUL */
        if (w) {
            u16 v = rd16_ea(&m);
            u32 r = (u32)dos_cpu.ax * v;
            dos_cpu.dx = (u16)(r >> 16);
            dos_cpu.ax = (u16)r;
            if (dos_cpu.dx) setf(F_CF | F_OF); else clrf(F_CF | F_OF);
        } else {
            u8 v = rd8_ea(&m);
            u16 r = (u16)AL() * v;
            dos_cpu.ax = r;
            if (AH()) setf(F_CF | F_OF); else clrf(F_CF | F_OF);
        }
        break;
    case 5: /* IMUL */
        if (w) {
            i32 r = (i16)dos_cpu.ax * (i16)rd16_ea(&m);
            dos_cpu.dx = (u16)(r >> 16);
            dos_cpu.ax = (u16)r;
            if ((i16)dos_cpu.ax != (i32)(i16)r) setf(F_CF | F_OF);
            else clrf(F_CF | F_OF);
        } else {
            i16 r = (i8)AL() * (i8)rd8_ea(&m);
            dos_cpu.ax = (u16)r;
            if ((i8)dos_cpu.ax != r) setf(F_CF | F_OF);
            else clrf(F_CF | F_OF);
        }
        break;
    case 6: /* DIV */
        if (w) {
            u16 v = rd16_ea(&m);
            if (!v) { dos_int_error(0); return; }
            u32 n = ((u32)dos_cpu.dx << 16) | dos_cpu.ax;
            if (n / v > 0xFFFF) { dos_int_error(0); return; }
            dos_cpu.ax = (u16)(n / v);
            dos_cpu.dx = (u16)(n % v);
        } else {
            u8 v = rd8_ea(&m);
            if (!v) { dos_int_error(0); return; }
            u16 n = dos_cpu.ax;
            if (n / v > 0xFF) { dos_int_error(0); return; }
            setAL((u8)(n / v));
            setAH((u8)(n % v));
        }
        break;
    case 7: /* IDIV */
        if (w) {
            i16 v = (i16)rd16_ea(&m);
            if (!v) { dos_int_error(0); return; }
            i32 n = (i32)((u32)dos_cpu.dx << 16) | dos_cpu.ax;
            if ((i32)(n / v) > 0x7FFF || (i32)(n / v) < -0x8000) { dos_int_error(0); return; }
            dos_cpu.ax = (u16)(i16)(n / v);
            dos_cpu.dx = (u16)(i16)(n % v);
        } else {
            i8 v = (i8)rd8_ea(&m);
            if (!v) { dos_int_error(0); return; }
            i16 n = (i16)dos_cpu.ax;
            if ((i16)(n / v) > 127 || (i16)(n / v) < -128) { dos_int_error(0); return; }
            setAL((u8)(i8)(n / v));
            setAH((u8)(i8)(n % v));
        }
        break;
    }
}

/* ---- string ops ---- */
static void do_movs(int w)
{
    u32 src = dos_pt(mem_seg(), dos_cpu.si);
    u32 dst = dos_pt(dos_cpu.es, dos_cpu.di);
    if (w) {
        dos_wr16(dst, dos_rd16(src));
        dos_cpu.si += flag(F_DF) ? (u16)-2 : 2;
        dos_cpu.di += flag(F_DF) ? (u16)-2 : 2;
    } else {
        dos_wr8(dst, dos_rd8(src));
        dos_cpu.si += flag(F_DF) ? (u16)-1 : 1;
        dos_cpu.di += flag(F_DF) ? (u16)-1 : 1;
    }
}

static void do_cmps(int w)
{
    u32 a = dos_pt(mem_seg(), dos_cpu.si);
    u32 b = dos_pt(dos_cpu.es, dos_cpu.di);
    if (w) {
        u16 v1 = dos_rd16(a), v2 = dos_rd16(b);
        dos_cpu.flags = flags_sub16(dos_cpu.flags, v1, v2, (u16)(v1 - v2), 0);
        dos_cpu.si += flag(F_DF) ? (u16)-2 : 2;
        dos_cpu.di += flag(F_DF) ? (u16)-2 : 2;
    } else {
        u8 v1 = dos_rd8(a), v2 = dos_rd8(b);
        dos_cpu.flags = flags_sub8(dos_cpu.flags, v1, v2, (u8)(v1 - v2), 0);
        dos_cpu.si += flag(F_DF) ? (u16)-1 : 1;
        dos_cpu.di += flag(F_DF) ? (u16)-1 : 1;
    }
}

static void do_stos(int w)
{
    u32 dst = dos_pt(dos_cpu.es, dos_cpu.di);
    if (w) {
        dos_wr16(dst, dos_cpu.ax);
        dos_cpu.di += flag(F_DF) ? (u16)-2 : 2;
    } else {
        dos_wr8(dst, AL());
        dos_cpu.di += flag(F_DF) ? (u16)-1 : 1;
    }
}

static void do_lods(int w)
{
    u32 src = dos_pt(mem_seg(), dos_cpu.si);
    if (w) {
        dos_cpu.ax = dos_rd16(src);
        dos_cpu.si += flag(F_DF) ? (u16)-2 : 2;
    } else {
        setAL(dos_rd8(src));
        dos_cpu.si += flag(F_DF) ? (u16)-1 : 1;
    }
}

static void do_scas(int w)
{
    u32 b = dos_pt(dos_cpu.es, dos_cpu.di);
    if (w) {
        u16 v = dos_rd16(b);
        dos_cpu.flags = flags_sub16(dos_cpu.flags, dos_cpu.ax, v, (u16)(dos_cpu.ax - v), 0);
        dos_cpu.di += flag(F_DF) ? (u16)-2 : 2;
    } else {
        u8 v = dos_rd8(b);
        dos_cpu.flags = flags_sub8(dos_cpu.flags, AL(), v, (u8)(AL() - v), 0);
        dos_cpu.di += flag(F_DF) ? (u16)-1 : 1;
    }
}

/* ---- INT ---- */
static void dos_int(u8 n)
{
    if (int_handler && int_handler(n)) return;
    u32 vec = (u32)n * 4;
    u16 voff = dos_rd16(vec);
    u16 vseg = dos_rd16(vec + 2);
    if (!vseg && !voff) return;   /* unhandled vector: ignore */
    push16(dos_cpu.flags);
    push16(dos_cpu.cs);
    push16(dos_cpu.ip);
    dos_cpu.cs = vseg;
    dos_cpu.ip = voff;
}

void dos_int_error(u8 n)
{
    if (int_handler && int_handler(n)) return;
    halted = 1;
}

/* ---- unsupported opcode ---- */
static void unsupported(u8 op)
{
    static const char hex[] = "0123456789ABCDEF";
    screen_write_color("DOS: unsupported instruction 0x", SCREEN_COLOR_LIGHT_RED);
    screen_putchar(hex[op >> 4]);
    screen_putchar(hex[op & 0xF]);
    screen_write(" at CS:IP=");
    screen_putchar(hex[dos_cpu.cs >> 12]); screen_putchar(hex[(dos_cpu.cs >> 8) & 0xF]);
    screen_putchar(hex[(dos_cpu.cs >> 4) & 0xF]); screen_putchar(hex[dos_cpu.cs & 0xF]);
    screen_putchar(':');
    screen_putchar(hex[dos_cpu.ip >> 12]); screen_putchar(hex[(dos_cpu.ip >> 8) & 0xF]);
    screen_putchar(hex[(dos_cpu.ip >> 4) & 0xF]); screen_putchar(hex[dos_cpu.ip & 0xF]);
    screen_write("\n");
    halted = 1;
}

/* ---- one instruction ---- */
static void exec_insn(void)
{
    u8 op = fetch8();
    seg_ov = 0;

    switch (op) {
    /* prefixes */
    case 0x26: seg_ov = 1; return;
    case 0x2E: seg_ov = 3; return;
    case 0x36: seg_ov = 2; return;
    case 0x3E: seg_ov = 0; return;
    case 0xF0: return;      /* LOCK: ignore */
    case 0xF2:              /* REPNE/REPNZ */
    case 0xF3: {            /* REP/REPE */
        u8 next = fetch8();
        if (next >= 0xA4 && next <= 0xAF) {
            int repne = (op == 0xF2) && (next == 0xA6 || next == 0xA7 || next == 0xAE || next == 0xAF);
            int repe  = (op == 0xF3) && (next == 0xA6 || next == 0xA7 || next == 0xAE || next == 0xAF);
            while (dos_cpu.cx) {
                switch (next) {
                case 0xA4: do_movs(0); break;
                case 0xA5: do_movs(1); break;
                case 0xA6: do_cmps(0); break;
                case 0xA7: do_cmps(1); break;
                case 0xAA: do_stos(0); break;
                case 0xAB: do_stos(1); break;
                case 0xAC: do_lods(0); break;
                case 0xAD: do_lods(1); break;
                case 0xAE: do_scas(0); break;
                case 0xAF: do_scas(1); break;
                }
                dos_cpu.cx--;
                if (repne && flag(F_ZF)) break;
                if (repe && !flag(F_ZF)) break;
            }
            return;
        }
        /* REP before non-string op: ignore */
        op = next;
        break;
    }

    /* ADD */
    case 0x00: case 0x01: case 0x02: case 0x03:
    case 0x08: case 0x09: case 0x0A: case 0x0B:
    case 0x10: case 0x11: case 0x12: case 0x13:
    case 0x18: case 0x19: case 0x1A: case 0x1B:
    case 0x20: case 0x21: case 0x22: case 0x23:
    case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x38: case 0x39: case 0x3A: case 0x3B: {
        int w = op & 1;
        int kind = (op >> 3) & 7;
        int reg_dir = (op & 2) ? 1 : 0;   /* 1 = reg is dst (reg, r/m) */
        modrm_t m = decode_modrm();
        if (w) {
            u16 a = reg_dir ? reg16(m.reg) : rd16_ea(&m);
            u16 b = reg_dir ? rd16_ea(&m) : reg16(m.reg);
            u16 r;
            switch (kind) {
            case 0: r = a + b; dos_cpu.flags = flags_add16(dos_cpu.flags, a, b, r, 0); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            case 1: r = a | b; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            case 2: r = a + b + flag(F_CF); dos_cpu.flags = flags_add16(dos_cpu.flags, a, b, r, flag(F_CF)); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            case 3: r = a - b - flag(F_CF); dos_cpu.flags = flags_sub16(dos_cpu.flags, a, b, r, flag(F_CF)); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            case 4: r = a & b; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            case 5: r = a - b; dos_cpu.flags = flags_sub16(dos_cpu.flags, a, b, r, 0); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            case 6: r = a ^ b; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); if (reg_dir) set_reg16(m.reg, r); else wr16_ea(&m, r); break;
            default: r = a - b; dos_cpu.flags = flags_sub16(dos_cpu.flags, a, b, r, 0); break;
            }
        } else {
            u8 a = reg_dir ? reg8(m.reg) : rd8_ea(&m);
            u8 b = reg_dir ? rd8_ea(&m) : reg8(m.reg);
            u8 r;
            switch (kind) {
            case 0: r = a + b; dos_cpu.flags = flags_add8(dos_cpu.flags, a, b, r, 0); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            case 1: r = a | b; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            case 2: r = a + b + flag(F_CF); dos_cpu.flags = flags_add8(dos_cpu.flags, a, b, r, flag(F_CF)); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            case 3: r = a - b - flag(F_CF); dos_cpu.flags = flags_sub8(dos_cpu.flags, a, b, r, flag(F_CF)); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            case 4: r = a & b; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            case 5: r = a - b; dos_cpu.flags = flags_sub8(dos_cpu.flags, a, b, r, 0); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            case 6: r = a ^ b; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); if (reg_dir) set_reg8(m.reg, r); else wr8_ea(&m, r); break;
            default: r = a - b; dos_cpu.flags = flags_sub8(dos_cpu.flags, a, b, r, 0); break;
            }
        }
        break;
    }

    /* AL/AX,imm arithmetic */
    case 0x04: case 0x05: case 0x0C: case 0x0D:
    case 0x14: case 0x15: case 0x1C: case 0x1D:
    case 0x24: case 0x25: case 0x2C: case 0x2D:
    case 0x34: case 0x35: case 0x3C: case 0x3D: {
        int kind = (op >> 3) & 7;
        if (op & 1) {
            u16 im = fetch16();
            u16 a = dos_cpu.ax, r;
            switch (kind) {
            case 0: r = a + im; dos_cpu.flags = flags_add16(dos_cpu.flags, a, im, r, 0); dos_cpu.ax = r; break;
            case 1: r = a | im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); dos_cpu.ax = r; break;
            case 2: r = a + im + flag(F_CF); dos_cpu.flags = flags_add16(dos_cpu.flags, a, im, r, flag(F_CF)); dos_cpu.ax = r; break;
            case 3: r = a - im - flag(F_CF); dos_cpu.flags = flags_sub16(dos_cpu.flags, a, im, r, flag(F_CF)); dos_cpu.ax = r; break;
            case 4: r = a & im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); dos_cpu.ax = r; break;
            case 5: r = a - im; dos_cpu.flags = flags_sub16(dos_cpu.flags, a, im, r, 0); dos_cpu.ax = r; break;
            case 6: r = a ^ im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 1); dos_cpu.ax = r; break;
            default: r = a - im; dos_cpu.flags = flags_sub16(dos_cpu.flags, a, im, r, 0); break;
            }
        } else {
            u8 im = fetch8();
            u8 a = AL(), r;
            switch (kind) {
            case 0: r = a + im; dos_cpu.flags = flags_add8(dos_cpu.flags, a, im, r, 0); setAL(r); break;
            case 1: r = a | im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); setAL(r); break;
            case 2: r = a + im + flag(F_CF); dos_cpu.flags = flags_add8(dos_cpu.flags, a, im, r, flag(F_CF)); setAL(r); break;
            case 3: r = a - im - flag(F_CF); dos_cpu.flags = flags_sub8(dos_cpu.flags, a, im, r, flag(F_CF)); setAL(r); break;
            case 4: r = a & im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); setAL(r); break;
            case 5: r = a - im; dos_cpu.flags = flags_sub8(dos_cpu.flags, a, im, r, 0); setAL(r); break;
            case 6: r = a ^ im; dos_cpu.flags = flags_logic(dos_cpu.flags, r, 0); setAL(r); break;
            default: r = a - im; dos_cpu.flags = flags_sub8(dos_cpu.flags, a, im, r, 0); break;
            }
        }
        break;
    }

    case 0x06: push16(dos_cpu.es); break;
    case 0x07: dos_cpu.es = pop16(); break;
    case 0x0E: push16(dos_cpu.cs); break;
    case 0x16: push16(dos_cpu.ss); break;
    case 0x17: dos_cpu.ss = pop16(); break;
    case 0x1E: push16(dos_cpu.ds); break;
    case 0x1F: dos_cpu.ds = pop16(); break;

    case 0x27: {  /* DAA */
        u8 a = AL();
        if (flag(F_AF) || (a & 0xF) > 9) { a += 6; setf(F_AF); } else clrf(F_AF);
        if (flag(F_CF) || a > 0x9F) { a += 0x60; setf(F_CF); }
        setAL(a);
        dos_cpu.flags &= (u16)~(F_SF | F_ZF | F_PF);
        if (a & 0x80) setf(F_SF);
        if (!a) setf(F_ZF);
        if (parity8(a)) setf(F_PF);
        break;
    }
    case 0x2F: {  /* DAS */
        u8 a = AL();
        if (flag(F_AF) || (a & 0xF) > 9) { a -= 6; setf(F_AF); } else clrf(F_AF);
        if (flag(F_CF) || a > 0x9F) { a -= 0x60; setf(F_CF); }
        setAL(a);
        dos_cpu.flags &= (u16)~(F_SF | F_ZF | F_PF);
        if (a & 0x80) setf(F_SF);
        if (!a) setf(F_ZF);
        if (parity8(a)) setf(F_PF);
        break;
    }
    case 0x37: {  /* AAA */
        if (flag(F_AF) || (AL() & 0xF) > 9) {
            dos_cpu.ax = (u16)(dos_cpu.ax + 0x106);
            setf(F_AF); setf(F_CF);
        } else {
            setAL((u8)(AL() & 0x0F));
            clrf(F_AF); clrf(F_CF);
        }
        setAH((u8)(AH() & 0x0F));
        break;
    }
    case 0x3F: {  /* AAS */
        if (flag(F_AF) || (AL() & 0xF) > 9) {
            dos_cpu.ax = (u16)(dos_cpu.ax - 0x106);
            setf(F_AF); setf(F_CF);
        } else {
            setAL((u8)(AL() & 0x0F));
            clrf(F_AF); clrf(F_CF);
        }
        setAH((u8)(AH() & 0x0F));
        break;
    }

    /* INC/DEC reg16 */
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47: {
        int i = op & 7;
        u16 v = reg16(i);
        u16 r = (u16)(v + 1);
        dos_cpu.flags = flags_incdec(dos_cpu.flags, r, v, 1, op >= 0x48 && op <= 0x4F);
        set_reg16(i, r);
        break;
    }
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
        int i = op & 7;
        u16 v = reg16(i);
        u16 r = (u16)(v - 1);
        dos_cpu.flags = flags_incdec(dos_cpu.flags, r, v, 1, op >= 0x48 && op <= 0x4F);
        set_reg16(i, r);
        break;
    }

    /* PUSH/POP reg16 */
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
        push16(reg16(op & 7));
        break;
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        set_reg16(op & 7, pop16());
        break;

    case 0x60: {  /* PUSHA (186) */
        u16 spv = dos_cpu.sp;
        push16(dos_cpu.ax); push16(dos_cpu.cx); push16(dos_cpu.dx); push16(dos_cpu.bx);
        push16(spv); push16(dos_cpu.bp); push16(dos_cpu.si); push16(dos_cpu.di);
        break;
    }
    case 0x61: {  /* POPA (186) */
        dos_cpu.di = pop16(); dos_cpu.si = pop16(); dos_cpu.bp = pop16();
        dos_cpu.sp = (u16)(dos_cpu.sp + 2);   /* skip SP */
        dos_cpu.bx = pop16(); dos_cpu.dx = pop16(); dos_cpu.cx = pop16(); dos_cpu.ax = pop16();
        break;
    }
    case 0x68: {  /* PUSH imm16 (186) */
        push16(fetch16());
        break;
    }
    case 0x69: {  /* IMUL reg16, r/m16, imm16 (186) */
        modrm_t m = decode_modrm();
        u16 v = rd16_ea(&m);
        u16 im = fetch16();
        i32 r = (i16)v * (i16)im;
        set_reg16(m.reg, (u16)r);
        if ((i16)r != r) setf(F_CF | F_OF); else clrf(F_CF | F_OF);
        break;
    }
    case 0x6A: {  /* PUSH imm8 (186) */
        push16((u16)(i16)(i8)fetch8());
        break;
    }
    case 0x6B: {  /* IMUL reg16, r/m16, imm8 (186) */
        modrm_t m = decode_modrm();
        u16 v = rd16_ea(&m);
        i16 im = (i8)fetch8();
        i32 r = (i16)v * im;
        set_reg16(m.reg, (u16)r);
        if ((i16)r != r) setf(F_CF | F_OF); else clrf(F_CF | F_OF);
        break;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
        /* INS/OUTS (186): no I/O emulation, skip operands */
        decode_modrm();
        break;

    /* Jcc short */
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F:
        if (cond(op & 0xF)) { i8 disp = fetch8(); dos_cpu.ip += disp; }
        else dos_cpu.ip++;
        break;

    /* group 1 with imm (80-83) */
    case 0x80: grp1_imm(0, 0); break;
    case 0x81: grp1_imm(1, 0); break;
    case 0x82: grp1_imm(0, 0); break;
    case 0x83: grp1_imm(1, 1); break;
    case 0x84: {  /* TEST r/m8, reg8 */
        modrm_t m = decode_modrm();
        u8 v = rd8_ea(&m) & reg8(m.reg);
        dos_cpu.flags = flags_logic(dos_cpu.flags, v, 0);
        break;
    }
    case 0x85: {  /* TEST r/m16, reg16 */
        modrm_t m = decode_modrm();
        u16 v = rd16_ea(&m) & reg16(m.reg);
        dos_cpu.flags = flags_logic(dos_cpu.flags, v, 1);
        break;
    }
    case 0x86: {  /* XCHG r/m8, reg8 */
        modrm_t m = decode_modrm();
        u8 a = rd8_ea(&m);
        u8 b = reg8(m.reg);
        wr8_ea(&m, b);
        set_reg8(m.reg, a);
        break;
    }
    case 0x87: {  /* XCHG r/m16, reg16 */
        modrm_t m = decode_modrm();
        u16 a = rd16_ea(&m);
        u16 b = reg16(m.reg);
        wr16_ea(&m, b);
        set_reg16(m.reg, a);
        break;
    }
    case 0x88: case 0x89: case 0x8A: case 0x8B: {  /* MOV */
        modrm_t m = decode_modrm();
        if (op & 2) {   /* reg <- r/m */
            if (op & 1) set_reg16(m.reg, rd16_ea(&m));
            else        set_reg8(m.reg, rd8_ea(&m));
        } else {        /* r/m <- reg */
            if (op & 1) wr16_ea(&m, reg16(m.reg));
            else        wr8_ea(&m, reg8(m.reg));
        }
        break;
    }
    case 0x8C: {  /* MOV r/m16, Sreg */
        modrm_t m = decode_modrm();
        u16 v;
        switch (m.reg) {
        case 0: v = dos_cpu.es; break;
        case 1: v = dos_cpu.cs; break;
        case 2: v = dos_cpu.ss; break;
        default: v = dos_cpu.ds; break;
        }
        wr16_ea(&m, v);
        break;
    }
    case 0x8D: {  /* LEA reg16, r/m16 */
        modrm_t m = decode_modrm();
        u16 seg;
        set_reg16(m.reg, ea16(&m, &seg));
        break;
    }
    case 0x8E: {  /* MOV Sreg, r/m16 */
        modrm_t m = decode_modrm();
        u16 v = rd16_ea(&m);
        switch (m.reg) {
        case 0: dos_cpu.es = v; break;
        case 2: dos_cpu.ss = v; break;
        case 3: dos_cpu.ds = v; break;
        default: break;   /* CS: ignore (would be invalid) */
        }
        break;
    }
    case 0x8F: {  /* POP r/m16 */
        modrm_t m = decode_modrm();
        wr16_ea(&m, pop16());
        break;
    }

    case 0x90: break;   /* NOP */
    case 0x91: case 0x92: case 0x93: case 0x94:
    case 0x95: case 0x96: case 0x97: {  /* XCHG AX, reg16 */
        int i = op & 7;
        u16 t = reg16(i);
        set_reg16(i, dos_cpu.ax);
        dos_cpu.ax = t;
        break;
    }
    case 0x98:  /* CBW */
        dos_cpu.ax = (u16)(i16)(i8)AL();
        break;
    case 0x99:  /* CWD */
        dos_cpu.dx = (dos_cpu.ax & 0x8000) ? 0xFFFF : 0;
        break;
    case 0x9A: {  /* CALL far imm16:imm16 */
        u16 off = fetch16();
        u16 s = fetch16();
        push16(dos_cpu.cs);
        push16(dos_cpu.ip);
        dos_cpu.cs = s;
        dos_cpu.ip = off;
        break;
    }
    case 0x9B: break;   /* WAIT: no-op */
    case 0x9C: push16(dos_cpu.flags); break;
    case 0x9D: dos_cpu.flags = pop16(); break;
    case 0x9E: {  /* SAHF */
        u8 v = AH();
        dos_cpu.flags = (u16)((dos_cpu.flags & ~(F_CF | F_PF | F_AF | F_ZF | F_SF)) |
                        ((v & 0x01) ? F_CF : 0) | ((v & 0x04) ? F_PF : 0) |
                        ((v & 0x10) ? F_AF : 0) | ((v & 0x40) ? F_ZF : 0) |
                        ((v & 0x80) ? F_SF : 0));
        break;
    }
    case 0x9F:  /* LAHF */
        setAH((u8)((flag(F_CF) ? 0x01 : 0) | (flag(F_PF) ? 0x04 : 0) |
                   (flag(F_AF) ? 0x10 : 0) | (flag(F_ZF) ? 0x40 : 0) |
                   (flag(F_SF) ? 0x80 : 0)));
        break;

    /* moffs */
    case 0xA0: setAL(dos_rd8(dos_pt(mem_seg(), fetch16()))); break;
    case 0xA1: dos_cpu.ax = dos_rd16(dos_pt(mem_seg(), fetch16())); break;
    case 0xA2: dos_wr8(dos_pt(mem_seg(), fetch16()), AL()); break;
    case 0xA3: dos_wr16(dos_pt(mem_seg(), fetch16()), dos_cpu.ax); break;

    /* string ops (without REP) */
    case 0xA4: do_movs(0); break;
    case 0xA5: do_movs(1); break;
    case 0xA6: do_cmps(0); break;
    case 0xA7: do_cmps(1); break;
    case 0xA8: dos_cpu.flags = flags_logic(dos_cpu.flags, (u16)(AL() & fetch8()), 0); break;
    case 0xA9: dos_cpu.flags = flags_logic(dos_cpu.flags, (u16)(dos_cpu.ax & fetch16()), 1); break;
    case 0xAA: do_stos(0); break;
    case 0xAB: do_stos(1); break;
    case 0xAC: do_lods(0); break;
    case 0xAD: do_lods(1); break;
    case 0xAE: do_scas(0); break;
    case 0xAF: do_scas(1); break;

    /* MOV reg8/16, imm */
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        set_reg8(op & 7, fetch8());
        break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        set_reg16(op & 7, fetch16());
        break;

    /* shifts by imm8 (186, C0/C1) */
    case 0xC0: grp2(0, 1); break;
    case 0xC1: grp2(1, 1); break;

    case 0xC2: {  /* RET imm16 */
        u16 im = fetch16();
        dos_cpu.ip = pop16();
        dos_cpu.sp += im;
        break;
    }
    case 0xC3: dos_cpu.ip = pop16(); break;

    case 0xC4: {  /* LES reg16, r/m16 */
        modrm_t m = decode_modrm();
        u16 seg;
        u16 ea = ea16(&m, &seg);
        set_reg16(m.reg, dos_rd16(dos_pt(seg, ea)));
        dos_cpu.es = dos_rd16(dos_pt(seg, (u16)(ea + 2)));
        break;
    }
    case 0xC5: {  /* LDS */
        modrm_t m = decode_modrm();
        u16 seg;
        u16 ea = ea16(&m, &seg);
        set_reg16(m.reg, dos_rd16(dos_pt(seg, ea)));
        dos_cpu.ds = dos_rd16(dos_pt(seg, (u16)(ea + 2)));
        break;
    }
    case 0xC6: {  /* MOV r/m8, imm8 */
        modrm_t m = decode_modrm();
        if (m.mod != 3) {
            u16 seg;
            u16 ea = ea16(&m, &seg);
            u8 v = fetch8();
            dos_wr8(dos_pt(seg, ea), v);
        } else {
            u8 v = fetch8();
            set_reg8(m.rm, v);
        }
        break;
    }
    case 0xC7: {  /* MOV r/m16, imm16 */
        modrm_t m = decode_modrm();
        if (m.mod != 3) {
            u16 seg;
            u16 ea = ea16(&m, &seg);
            u16 v = fetch16();
            dos_wr16(dos_pt(seg, ea), v);
        } else {
            u16 v = fetch16();
            set_reg16(m.rm, v);
        }
        break;
    }
    case 0xC8: {  /* ENTER imm16, imm8 (186) */
        u16 size = fetch16();
        u8 level = fetch8() & 0x1F;
        u16 bpv = dos_cpu.bp;
        push16(bpv);
        u16 tmp = dos_cpu.sp;
        int i;
        for (i = 1; i < level; i++) {
            u16 p = dos_rd16(dos_pt(dos_cpu.ss, (u16)(bpv - (u16)(i * 2))));
            push16(p);
        }
        if (level) push16(tmp);
        dos_cpu.bp = tmp;
        dos_cpu.sp = (u16)(dos_cpu.sp - size);
        break;
    }
    case 0xC9:  /* LEAVE (186) */
        dos_cpu.sp = dos_cpu.bp;
        dos_cpu.bp = pop16();
        break;
    case 0xCA: {  /* RETF imm16 */
        u16 im = fetch16();
        dos_cpu.ip = pop16();
        dos_cpu.cs = pop16();
        dos_cpu.sp += im;
        break;
    }
    case 0xCB: dos_cpu.ip = pop16(); dos_cpu.cs = pop16(); break;
    case 0xCC: dos_int(3); break;
    case 0xCD: dos_int(fetch8()); break;
    case 0xCE: if (flag(F_OF)) dos_int(4); break;
    case 0xCF:  /* IRET */
        dos_cpu.ip = pop16();
        dos_cpu.cs = pop16();
        dos_cpu.flags = pop16();
        break;

    /* shifts by CL (D0-D3) */
    case 0xD0: grp2(0, 2); break;
    case 0xD1: grp2(1, 2); break;
    case 0xD2: grp2(0, 0); break;
    case 0xD3: grp2(1, 0); break;

    case 0xD4: {  /* AAM */
        u8 base = fetch8();
        if (!base) { dos_int_error(0); break; }
        setAH((u8)(AL() / base));
        setAL((u8)(AL() % base));
        dos_cpu.flags &= (u16)~(F_SF | F_ZF | F_PF);
        if (AL() & 0x80) setf(F_SF);
        if (!AL()) setf(F_ZF);
        if (parity8(AL())) setf(F_PF);
        break;
    }
    case 0xD5: {  /* AAD */
        u8 base = fetch8();
        setAL((u8)(AL() + AH() * base));
        setAH(0);
        dos_cpu.flags &= (u16)~(F_SF | F_ZF | F_PF);
        if (AL() & 0x80) setf(F_SF);
        if (!AL()) setf(F_ZF);
        if (parity8(AL())) setf(F_PF);
        break;
    }
    case 0xD7:  /* XLAT */
        setAL(dos_rd8(dos_pt(mem_seg(), (u16)(dos_cpu.bx + AL()))));
        break;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        unsupported(op);   /* x87 coprocessor */
        break;

    case 0xE0:  /* LOOPNE */
        dos_cpu.cx--;
        if (dos_cpu.cx && !flag(F_ZF)) {
            i8 disp = fetch8(); dos_cpu.ip += disp;
        } else {
            dos_cpu.ip++;
        }
        break;
    case 0xE1:  /* LOOPE */
        dos_cpu.cx--;
        if (dos_cpu.cx && flag(F_ZF)) {
            i8 disp = fetch8(); dos_cpu.ip += disp;
        } else {
            dos_cpu.ip++;
        }
        break;
    case 0xE2:  /* LOOP */
        dos_cpu.cx--;
        if (dos_cpu.cx) {
            i8 disp = fetch8(); dos_cpu.ip += disp;
        } else {
            dos_cpu.ip++;
        }
        break;
    case 0xE3:  /* JCXZ */
        if (!dos_cpu.cx) { i8 disp = fetch8(); dos_cpu.ip += disp; }
        else dos_cpu.ip++;
        break;
    case 0xE4: setAL(0); fetch8(); break;        /* IN AL, imm8: no I/O */
    case 0xE5: dos_cpu.ax = 0; fetch8(); break;
    case 0xE6: fetch8(); break;                   /* OUT imm8, AL */
    case 0xE7: fetch8(); break;
    case 0xE8: {  /* CALL near */
        u16 rel = fetch16();
        push16(dos_cpu.ip);
        dos_cpu.ip = (u16)(dos_cpu.ip + rel);
        break;
    }
    case 0xE9: i16 rel = fetch16(); dos_cpu.ip += rel; break;  /* JMP near */
    case 0xEA: {  /* JMP far */
        u16 off = fetch16();
        u16 s = fetch16();
        dos_cpu.cs = s;
        dos_cpu.ip = off;
        break;
    }
    case 0xEB: i8 disp = fetch8(); dos_cpu.ip += disp; break;  /* JMP short */
    case 0xEC: setAL(0); break;                   /* IN AL, DX */
    case 0xED: dos_cpu.ax = 0; break;
    case 0xEE: break;                             /* OUT DX, AL */
    case 0xEF: break;

    case 0xF4: break;   /* HLT: treat as no-op */
    case 0xF5:  /* CMC */
        dos_cpu.flags ^= F_CF;
        break;
    case 0xF6: grp3(0); break;
    case 0xF7: grp3(1); break;
    case 0xF8: clrf(F_CF); break;
    case 0xF9: setf(F_CF); break;
    case 0xFA: clrf(F_IF); break;
    case 0xFB: setf(F_IF); break;
    case 0xFC: clrf(F_DF); break;
    case 0xFD: setf(F_DF); break;
    case 0xFE: {  /* group 4: INC/DEC r/m8 */
        modrm_t m = decode_modrm();
        switch (m.reg) {
        case 0: {
            u8 v = rd8_ea(&m);
            u8 r = (u8)(v + 1);
            dos_cpu.flags = flags_incdec(dos_cpu.flags, r, v, 0, m.reg == 1);
            wr8_ea(&m, r);
            break;
        }
        case 1: {
            u8 v = rd8_ea(&m);
            u8 r = (u8)(v - 1);
            dos_cpu.flags = flags_incdec(dos_cpu.flags, r, v, 0, m.reg == 1);
            wr8_ea(&m, r);
            break;
        }
        default: unsupported(op); break;
        }
        break;
    }
    case 0xFF: {  /* group 5 */
        modrm_t m = decode_modrm();
        switch (m.reg) {
        case 0: {  /* INC r/m16 */
            u16 v = rd16_ea(&m);
            u16 r = (u16)(v + 1);
            dos_cpu.flags = flags_incdec(dos_cpu.flags, r, v, 1, m.reg == 1);
            wr16_ea(&m, r);
            break;
        }
        case 1: {  /* DEC r/m16 */
            u16 v = rd16_ea(&m);
            u16 r = (u16)(v - 1);
            dos_cpu.flags = flags_incdec(dos_cpu.flags, r, v, 1, m.reg == 1);
            wr16_ea(&m, r);
            break;
        }
        case 2: {  /* CALL r/m16 (near indirect) */
            u16 t = rd16_ea(&m);
            push16(dos_cpu.ip);
            dos_cpu.ip = t;
            break;
        }
        case 3: {  /* CALL r/m16:16 (far indirect) */
            u16 seg;
            u16 ea = ea16(&m, &seg);
            u16 off = dos_rd16(dos_pt(seg, ea));
            u16 s = dos_rd16(dos_pt(seg, (u16)(ea + 2)));
            push16(dos_cpu.cs);
            push16(dos_cpu.ip);
            dos_cpu.cs = s;
            dos_cpu.ip = off;
            break;
        }
        case 4: {  /* JMP r/m16 */
            dos_cpu.ip = rd16_ea(&m);
            break;
        }
        case 5: {  /* JMP r/m16:16 */
            u16 seg;
            u16 ea = ea16(&m, &seg);
            dos_cpu.ip = dos_rd16(dos_pt(seg, ea));
            dos_cpu.cs = dos_rd16(dos_pt(seg, (u16)(ea + 2)));
            break;
        }
        case 6: {  /* PUSH r/m16 */
            push16(rd16_ea(&m));
            break;
        }
        default: unsupported(op); break;
        }
        break;
    }

    default:
        unsupported(op);
        break;
    }
}

/* ---- public API ---- */
void dosemu_set_int_handler(dos_int_fn fn)     { int_handler = fn; }
void dosemu_set_break_handler(dos_break_fn fn) { break_handler = fn; }

void dosemu_reset(void)
{
    memset(&dos_cpu, 0, sizeof(dos_cpu));
    dos_cpu.flags = F_IF;
    halted = 0;
}

void dosemu_halt(void) { halted = 1; }

int dosemu_exec(u32 max_steps)
{
    u32 steps = 0;
    halted = 0;
    for (;;) {
        if (break_handler && (steps & 0x3FFF) == 0) {
            if (break_handler()) { halted = 1; return -1; }
        }
        if (steps >= max_steps) { halted = 1; return 1; }
        exec_insn();
        if (halted) return 0;
        steps++;
    }
}