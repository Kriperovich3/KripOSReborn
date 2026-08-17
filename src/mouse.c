/* KripOSReborn - PS/2 mouse driver (IRQ12), standard 3-byte packets.
   Polled API: mouse_poll() refreshes the shared state (cell coords,
   button edges). The games use it for the paint app. */

#include "common.h"
#include "mouse.h"
#include "idt.h"
#include "screen.h"
#include "string.h"

#define KBD_STATUS 0x64
#define KBD_DATA   0x60

static volatile u8 pkt[3];
static volatile int pkt_n = 0;
static volatile int mouse_ready = 0;

static int m_px = 0;              /* pixel position (clamped) */
static int m_py = 0;
static u8  btn_cur = 0;
static u8  btn_prev = 0;
static int pos_init = 0;          /* initial position set lazily */

static mouse_t state;

static void wait_out(void)
{
    for (int i = 0; i < 100000; i++)
        if (!(inb(KBD_STATUS) & 0x02)) return;
}

static void wait_in(void)
{
    for (int i = 0; i < 100000; i++)
        if (inb(KBD_STATUS) & 0x01) return;
}

static void mouse_handler(registers_t *r)
{
    (void)r;
    u8 status = inb(KBD_STATUS);
    if (!(status & 0x20)) return;          /* not from the aux device */
    u8 b = inb(KBD_DATA);
    if (pkt_n == 0 && !(b & 0x08)) return; /* resync on byte0 (bit3 always set) */
    pkt[pkt_n++] = b;
    if (pkt_n < 3) return;
    pkt_n = 0;
    if (pkt[0] & 0x40) return;             /* 4-byte packet: ignore */

    int dx = (int)pkt[1];
    int dy = (int)pkt[2];
    if (pkt[0] & 0x10) dx -= 256;
    if (pkt[0] & 0x20) dy -= 256;
    btn_cur = (u8)(pkt[0] & 0x07);

    u8 w, h;
    u32 cw, ch;
    screen_get_size(&w, &h);
    screen_get_cell_box(&cw, &ch);
    int maxx = (int)w * (int)cw - 1;
    int maxy = (int)h * (int)ch - 1;
    m_px += dx;
    m_py -= dy;                            /* screen Y grows down */
    if (m_px < 0) m_px = 0;
    if (m_py < 0) m_py = 0;
    if (m_px > maxx) m_px = maxx;
    if (m_py > maxy) m_py = maxy;
}

void mouse_init(void)
{
    wait_out();
    outb(KBD_STATUS, 0xA8);                /* enable aux device */
    wait_out();
    outb(KBD_STATUS, 0x20);                /* read command byte */
    wait_in();
    u8 cmd = inb(KBD_DATA);
    cmd = (u8)((cmd | 0x02) & ~0x20);      /* IRQ12 on, mouse clock on */
    wait_out();
    outb(KBD_STATUS, 0x60);
    wait_out();
    outb(KBD_DATA, cmd);

    wait_out();
    outb(KBD_STATUS, 0xD4);
    wait_out();
    outb(KBD_DATA, 0xF6);                  /* defaults: 3-byte packets */
    wait_out();
    outb(KBD_STATUS, 0xD4);
    wait_out();
    outb(KBD_DATA, 0xF4);                  /* enable data reporting */

    irq_register(12, mouse_handler);
    mouse_ready = 1;
    memset(&state, 0, sizeof(state));
    state.present = 1;
}

void mouse_poll(void)
{
    if (!mouse_ready) return;
    u8 w, h;
    u32 cw, ch;
    screen_get_size(&w, &h);
    screen_get_cell_box(&cw, &ch);
    if (!pos_init) {
        /* the first poll happens after the framebuffer is up: put the
           cursor in the middle of the screen, not at (0,0) */
        pos_init = 1;
        m_px = (int)w * (int)cw / 2;
        m_py = (int)h * (int)ch / 2;
    }
    int nx = m_px / (int)cw;
    int ny = m_py / (int)ch;
    if (nx >= (int)w) nx = (int)w - 1;
    if (ny >= (int)h) ny = (int)h - 1;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    state.moved = (nx != state.x || ny != state.y);
    state.x = nx;
    state.y = ny;
    state.btn_down = (u8)(btn_cur & ~btn_prev);
    state.btn_up = (u8)(btn_prev & ~btn_cur);
    state.buttons = btn_cur;
    btn_prev = btn_cur;
}

const mouse_t *mouse_get(void)
{
    return &state;
}
