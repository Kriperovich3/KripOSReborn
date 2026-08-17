/* KripOSReborn - network: PCI scan, NE2000 (Realtek 8029) driver and a
   minimal ARP/IPv4/ICMP/TCP stack. Static config for QEMU user networking
   (slirp): guest 10.0.2.15, host/gateway 10.0.2.2. Polling only, no IRQs.
   TCP is a simple state machine: SYN/SYN-ACK handshake, PSH|ACK data
   segments, ACK waits after every send (no retransmission - slirp is a
   reliable pipe). */

#include "common.h"
#include "net.h"
#include "string.h"
#include "timer.h"
#include "serial.h"

/* ---- byte order helpers ---- */

static u16 bswap16(u16 x) { return (u16)((x >> 8) | (x << 8)); }
static u32 bswap32(u32 x) { return ((x & 0xFF) << 24) | ((x & 0xFF00) << 8) |
                                    ((x >> 8) & 0xFF00) | ((x >> 24) & 0xFF); }

/* ---- NE2000 registers (offsets from the IO base) ---- */

#define NE_CR      0x00
#define NE_PSTART  0x01
#define NE_PSTOP   0x02
#define NE_BNRY    0x03
#define NE_TPSR    0x04
#define NE_TBCR0   0x05
#define NE_TBCR1   0x06
#define NE_ISR     0x07
#define NE_RSAR0   0x08
#define NE_RSAR1   0x09
#define NE_RBCR0   0x0A
#define NE_RBCR1   0x0B
#define NE_RCR     0x0C
#define NE_TCR     0x0D
#define NE_DCR     0x0E
#define NE_IMR     0x0F
#define NE_DATA    0x10
#define NE_CURR    0x07            /* page 1 */

#define CR_STP  0x01
#define CR_STA  0x02
#define CR_TXP  0x04
#define CR_RD2  0x08
#define CR_RD1  0x10
#define CR_RD0  0x20
#define CR_PS1  0x40

#define CR_DMA_READ   0x22         /* STA | RD0 = remote read  (001) */
#define CR_DMA_WRITE  0x12         /* STA | RD1 = remote write (010) */
#define CR_DMA_ABORT  0x02         /* STA, 000 = abort */
#define CR_START      0x22         /* STA, page 0 */

/* SRAM layout: TX packet at page 0x40, RX ring 0x46..0x60 (16-bit mode
   disabled, DCR = 8-bit little-endian) */
#define NE_TX_PAGE   0x40
#define NE_RX_START  0x46
#define NE_RX_STOP   0x60

static u16 ne_base = 0;
static u8  ne_mac[6];
static int net_ready = 0;
static u32 my_ip = (10u << 24) | (0u << 16) | (2u << 8) | 15u;

/* ---- PCI configuration space ---- */

static u32 pci_cfg_read(u8 bus, u8 dev, u8 func, u8 reg)
{
    outl(0xCF8, 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11) |
                ((u32)func << 8) | (reg & 0xFC));
    return inl(0xCFC);
}

/* find the first ne2k_pci (Realtek 8029); returns its IO base */
static int pci_find_ne2k(u16 *io_base)
{
    for (int dev = 0; dev < 32; dev++) {
        u32 id = pci_cfg_read(0, dev, 0, 0);
        if (id == 0xFFFFFFFF || id == 0) continue;
        u16 vendor = id & 0xFFFF;
        u16 device = id >> 16;
        if (vendor == 0x10EC && device == 0x8029) {
            u32 bar0 = pci_cfg_read(0, dev, 0, 0x10);
            if (!(bar0 & 1)) return 0;              /* not IO space */
            *io_base = (u16)(bar0 & 0xFFFC);
            return 1;
        }
    }
    return 0;
}

/* ---- NE2000 low level ---- */

static void ne_init(void)
{
    outb(ne_base + NE_CR, 0x21);                    /* STP | RD0, page 0 */
    io_wait();
    for (int i = 0; i < 100000; i++)                /* wait for reset */
        if (inb(ne_base + NE_ISR) & 0x80) break;

    /* read the MAC address from the onboard PROM (SRAM 0..11). QEMU's
       ne2000 duplicates every PROM byte (mem[2i] = mem[2i+1] = mem[i]),
       so take every other byte */
    u8 prom[12];
    outb(ne_base + NE_RSAR0, 0x00);
    outb(ne_base + NE_RSAR1, 0x00);
    outb(ne_base + NE_RBCR0, 12);
    outb(ne_base + NE_RBCR1, 0x00);
    outb(ne_base + NE_CR, CR_DMA_READ);
    for (int i = 0; i < 12; i++) {
        volatile u8 v = inb(ne_base + NE_DATA);
        prom[i] = v;
    }
    outb(ne_base + NE_CR, CR_DMA_ABORT);
    for (int i = 0; i < 6; i++)
        ne_mac[i] = prom[i * 2];

    outb(ne_base + NE_DCR, 0x48);                   /* 8-bit, little endian */
    outb(ne_base + NE_RBCR0, 0x00);
    outb(ne_base + NE_RBCR1, 0x00);
    outb(ne_base + NE_RCR, 0xEC);                   /* accept broadcast */
    outb(ne_base + NE_TCR, 0x00);
    outb(ne_base + NE_BNRY, NE_RX_START);
    outb(ne_base + NE_ISR, 0xFF);                   /* clear interrupts */
    outb(ne_base + NE_IMR, 0x00);                   /* polled, no IRQs */
    outb(ne_base + NE_PSTART, NE_RX_START);
    outb(ne_base + NE_PSTOP, NE_RX_STOP);
    outb(ne_base + NE_TPSR, NE_TX_PAGE);
    outb(ne_base + NE_CR, CR_START | CR_PS1);       /* page 1 */
    outb(ne_base + NE_CURR, NE_RX_START);           /* RX ring starts empty */
    outb(ne_base + NE_CR, CR_START);
}

/* remote DMA read: len bytes from SRAM address addr into buf */
static void ne_dma_read(u16 addr, u8 *buf, u16 len)
{
    outb(ne_base + NE_RSAR0, addr & 0xFF);
    outb(ne_base + NE_RSAR1, (addr >> 8) & 0xFF);
    outb(ne_base + NE_RBCR0, len & 0xFF);
    outb(ne_base + NE_RBCR1, (len >> 8) & 0xFF);
    outb(ne_base + NE_CR, CR_DMA_READ);
    for (int i = 0; i < len; i++)
        buf[i] = inb(ne_base + NE_DATA);
    outb(ne_base + NE_CR, CR_DMA_ABORT);
}

/* pull one received frame from the ring; returns its length (0 = none) */
static u16 ne_get_frame(u8 *buf)
{
    outb(ne_base + NE_CR, CR_START | CR_PS1);       /* page 1 */
    u8 cur = inb(ne_base + NE_CURR);
    outb(ne_base + NE_CR, CR_START);                /* page 0 */
    u8 bnr = inb(ne_base + NE_BNRY);
    if (cur == bnr) return 0;

    u8 hdr[4];
    ne_dma_read((u16)bnr << 8, hdr, 4);
    u16 len = (u16)hdr[2] | ((u16)hdr[3] << 8);
    u8 next = hdr[1];
    u16 plen = len > 4 ? len - 4 : 0;
    if (!(hdr[0] & 0x01) || plen > 1600) {          /* bad or oversized */
        bnr = (next >= NE_RX_STOP) ? NE_RX_START : next;
        outb(ne_base + NE_BNRY, bnr);
        return 0;
    }

    u16 addr = ((u16)bnr << 8) + 4;
    u16 ring_end = (u16)NE_RX_STOP << 8;
    if (addr + plen > ring_end) {                   /* wrapped packet */
        u16 first = (u16)(ring_end - addr);
        ne_dma_read(addr, buf, first);
        ne_dma_read((u16)NE_RX_START << 8, buf + first, plen - first);
    } else {
        ne_dma_read(addr, buf, plen);
    }
    bnr = (next >= NE_RX_STOP) ? NE_RX_START : next;
    outb(ne_base + NE_BNRY, bnr);
    return plen;
}

/* send one frame */
static void ne_send(const u8 *data, u16 len)
{
    for (int i = 0; i < 1000000; i++)               /* wait for free TX */
        if (!(inb(ne_base + NE_CR) & CR_TXP)) break;

    u16 plen = (u16)(len + (len & 1));              /* even count */
    outb(ne_base + NE_RSAR0, 0x00);
    outb(ne_base + NE_RSAR1, NE_TX_PAGE);
    outb(ne_base + NE_RBCR0, plen & 0xFF);
    outb(ne_base + NE_RBCR1, plen >> 8);
    outb(ne_base + NE_CR, CR_DMA_WRITE);
    for (int i = 0; i < len; i++)
        outb(ne_base + NE_DATA, data[i]);
    if (plen > len)
        outb(ne_base + NE_DATA, 0);
    outb(ne_base + NE_CR, CR_DMA_ABORT);

    outb(ne_base + NE_TPSR, NE_TX_PAGE);
    outb(ne_base + NE_TBCR0, len & 0xFF);
    outb(ne_base + NE_TBCR1, len >> 8);
    outb(ne_base + NE_CR, CR_STA | CR_TXP);         /* transmit */
    for (int i = 0; i < 10000000; i++) {
        u8 isr = inb(ne_base + NE_ISR);
        if (isr & 0x02) { outb(ne_base + NE_ISR, 0x02); break; }  /* ok */
        if (isr & 0x04) { outb(ne_base + NE_ISR, 0x04); break; }  /* error */
    }
}

/* ---- Ethernet ---- */

static u8 txbuf[1518];

static void eth_send(const u8 dst[6], u16 type, const void *payload, u16 plen)
{
    u8 *b = txbuf;
    memcpy(b, dst, 6); b += 6;
    memcpy(b, ne_mac, 6); b += 6;
    *b++ = (u8)(type >> 8); *b++ = (u8)type;
    memcpy(b, payload, plen); b += plen;
    u16 total = (u16)(b - txbuf);
    if (total < 60) {                               /* pad to min frame */
        memset(b, 0, 60 - total);
        total = 60;
    }
    ne_send(txbuf, total);
}

/* ---- ARP ---- */

typedef struct {
    u16 htype, ptype;                               /* 1, 0x0800 */
    u8  hlen, plen;                                 /* 6, 4 */
    u16 oper;                                       /* 1 request, 2 reply */
    u8  sha[6], spa[4], tha[6], tpa[4];
} __attribute__((packed)) arp_pkt_t;

static u8 arp_cache[8][10];                         /* ip(4) + mac(6) */
static int arp_cache_used = 0;

static void arp_cache_add(u32 ip, const u8 mac[6])
{
    if (arp_cache_used >= 8) return;
    *(u32 *)arp_cache[arp_cache_used] = ip;
    memcpy(arp_cache[arp_cache_used] + 4, mac, 6);
    arp_cache_used++;
}

static int arp_lookup(u32 ip, u8 mac[6])
{
    for (int i = 0; i < arp_cache_used; i++)
        if (*(u32 *)arp_cache[i] == ip) {
            memcpy(mac, arp_cache[i] + 4, 6);
            return 1;
        }
    return 0;
}

static void arp_send_request(u32 ip)
{
    arp_pkt_t a;
    memset(&a, 0, sizeof a);
    a.htype = bswap16(1);
    a.ptype = bswap16(0x0800);
    a.hlen = 6;
    a.plen = 4;
    a.oper = bswap16(1);
    memcpy(a.sha, ne_mac, 6);
    u32 ni = bswap32(my_ip);
    memcpy(a.spa, &ni, 4);
    u32 nw = bswap32(ip);
    memcpy(a.tpa, &nw, 4);
    u8 bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    eth_send(bcast, 0x0806, &a, sizeof a);
}

static void arp_handle(const u8 *pkt, u16 len)
{
    arp_pkt_t a;
    if (len < sizeof a) return;
    memcpy(&a, pkt, sizeof a);
    if (a.htype != bswap16(1) || a.ptype != bswap16(0x0800)) return;
    if (a.hlen != 6 || a.plen != 4) return;
    u32 spa, tpa;
    memcpy(&spa, a.spa, 4);
    memcpy(&tpa, a.tpa, 4);
    spa = bswap32(spa);
    tpa = bswap32(tpa);
    if (spa) arp_cache_add(spa, a.sha);             /* learn the sender */
    if (a.oper == bswap16(1) && tpa == my_ip) {
        arp_pkt_t r;
        memset(&r, 0, sizeof r);
        r.htype = bswap16(1);
        r.ptype = bswap16(0x0800);
        r.hlen = 6;
        r.plen = 4;
        r.oper = bswap16(2);
        memcpy(r.sha, ne_mac, 6);
        memcpy(r.spa, a.tpa, 4);
        memcpy(r.tha, a.sha, 6);
        memcpy(r.tpa, a.spa, 4);
        eth_send(a.sha, 0x0806, &r, sizeof r);
    }
}

/* resolve an IP to a MAC: cache, or a request/reply roundtrip (2 s) */
static int arp_resolve(u32 ip, u8 mac[6])
{
    if (arp_lookup(ip, mac)) return 1;
    arp_send_request(ip);
    u32 deadline = timer_get_ticks() + 200;
    while ((i32)(timer_get_ticks() - deadline) < 0) {
        net_poll();
        if (arp_lookup(ip, mac)) return 1;
    }
    return 0;
}

/* ---- IP ---- */

typedef struct {
    u8  ver_ihl;
    u8  tos;
    u16 total_len;
    u16 id;
    u16 frag;
    u8  ttl;
    u8  proto;
    u16 checksum;
    u32 src, dst;
} __attribute__((packed)) ip_hdr_t;

static u16 ip_checksum(const void *data, int len)
{
    const u8 *p = data;
    u32 sum = 0;
    while (len > 1) {
        sum += (u16)((u16)p[0] << 8 | p[1]);
        p += 2;
        len -= 2;
    }
    if (len) sum += (u16)(p[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)~sum;
}

static u16 ip_id = 0;

static void ip_send(u32 dst, u8 proto, const void *payload, u16 plen)
{
    u8 mac[6];
    if (!arp_resolve(dst, mac)) return;
    u8 pkt[1500];
    ip_hdr_t h;
    memset(&h, 0, sizeof h);
    h.ver_ihl = 0x45;
    h.total_len = bswap16((u16)(20 + plen));
    h.id = bswap16(++ip_id);
    h.ttl = 64;
    h.proto = proto;
    h.src = bswap32(my_ip);
    h.dst = bswap32(dst);
    memcpy(pkt, &h, 20);
    memcpy(pkt + 20, payload, plen);
    ((ip_hdr_t *)pkt)->checksum = bswap16(ip_checksum(pkt, 20));
    eth_send(mac, 0x0800, pkt, (u16)(20 + plen));
}

/* ---- ICMP ---- */

typedef struct {
    u8  type, code;
    u16 checksum;
    u16 id, seq;
} __attribute__((packed)) icmp_hdr_t;

static u16 ping_seq = 0;
static int ping_waiting = 0;
static u16 ping_want_id = 0;
static u16 ping_want_seq = 0;
static int ping_replied = 0;

static void icmp_handle(const u8 *pkt, u16 len, u32 src)
{
    icmp_hdr_t h;
    if (len < sizeof h) return;
    memcpy(&h, pkt, sizeof h);
    if (h.type == 8) {                              /* echo request -> reply */
        u8 buf[1500];
        if (len > 1500) len = 1500;
        memcpy(buf, pkt, len);
        icmp_hdr_t *r = (icmp_hdr_t *)buf;
        r->type = 0;
        r->checksum = 0;
        r->checksum = bswap16(ip_checksum(buf, len));
        ip_send(src, 1, buf, len);
    } else if (h.type == 0 && ping_waiting &&
               h.id == bswap16(ping_want_id) && h.seq == bswap16(ping_want_seq)) {
        ping_replied = 1;
        ping_waiting = 0;
    }
}

int net_ping(u32 ip, int timeout_ms)
{
    if (!net_ready) return -1;
    ping_want_id = (u16)(timer_get_ticks() * 2654435761u >> 8);
    ping_want_seq = ++ping_seq;
    ping_waiting = 1;
    ping_replied = 0;

    u8 buf[64];
    icmp_hdr_t *h = (icmp_hdr_t *)buf;
    memset(buf, 0x41, sizeof buf);
    h->type = 8;
    h->code = 0;
    h->checksum = 0;
    h->id = bswap16(ping_want_id);
    h->seq = bswap16(ping_want_seq);
    h->checksum = bswap16(ip_checksum(buf, 56));

    ip_send(ip, 1, buf, 56);
    u32 deadline = timer_get_ticks() + (u32)(timeout_ms / 10);
    while ((i32)(timer_get_ticks() - deadline) < 0) {
        net_poll();
        if (ping_replied) return 1;
    }
    ping_waiting = 0;
    return 0;
}

/* ---- TCP ---- */

#define TCP_MAX_CONN 8
#define TCP_RX_BUF   4096
#define TCP_MSS      1024

typedef enum {
    TCP_CLOSED = 0,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RCVD,
    TCP_ESTAB,
    TCP_FIN_WAIT1,
} tcp_state_t;

struct tcp_conn {
    tcp_state_t state;
    u32  ip;                    /* remote, host order */
    u16  sport;                 /* remote port */
    u16  dport;                 /* local port */
    u32  seq;                   /* our next sequence number */
    u32  ack;                   /* next byte we expect from the peer */
    u32  wait_ack;              /* seq of data awaiting ACK (0 = none) */
    u8   rxbuf[TCP_RX_BUF];
    u16  rxlen, rxpos;
    u32  ticks;
};

static tcp_conn_t conns[TCP_MAX_CONN];
static u16 tcp_ephemeral = 40000;

typedef struct {
    u16 sport, dport;
    u32 seq, ack;
    u8  off_flags;
    u8  flags;
    u16 window;
    u16 checksum;
    u16 urg;
} __attribute__((packed)) tcp_hdr_t;

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10

static u16 tcp_checksum(u32 src_ip, u32 dst_ip, const void *tcp, u16 tcp_len)
{
    u8 buf[1536];
    u8 *p = buf;
    u32 s = bswap32(src_ip), d = bswap32(dst_ip);
    memcpy(p, &s, 4); p += 4;
    memcpy(p, &d, 4); p += 4;
    *p++ = 0;
    *p++ = 6;
    *p++ = (u8)(tcp_len >> 8);
    *p++ = (u8)tcp_len;
    memcpy(p, tcp, tcp_len);
    return ip_checksum(buf, (int)((p - buf) + tcp_len));
}

static void tcp_send_seg(tcp_conn_t *c, u8 flags, u32 seq, u32 ack,
                         const u8 *data, u16 dlen)
{
    u8 seg[1536];
    tcp_hdr_t h;
    memset(&h, 0, sizeof h);
    h.sport = bswap16(c->dport);
    h.dport = bswap16(c->sport);
    h.seq = bswap32(seq);
    h.ack = bswap32(ack);
    h.off_flags = 0x50;
    h.flags = flags;
    h.window = bswap16(4096);
    memcpy(seg, &h, 20);
    if (dlen) memcpy(seg + 20, data, dlen);
    u16 total = (u16)(20 + dlen);
    ((tcp_hdr_t *)seg)->checksum = bswap16(tcp_checksum(my_ip, c->ip, seg, total));
    ip_send(c->ip, 6, seg, total);
}

static tcp_conn_t *tcp_find(u32 ip, u16 sport, u16 dport)
{
    for (int i = 0; i < TCP_MAX_CONN; i++) {
        tcp_conn_t *c = &conns[i];
        if (c->state != TCP_CLOSED && c->ip == ip &&
            c->sport == sport && c->dport == dport)
            return c;
    }
    return NULL;
}

static tcp_conn_t *tcp_free_conn(void)
{
    for (int i = 0; i < TCP_MAX_CONN; i++)
        if (conns[i].state == TCP_CLOSED) return &conns[i];
    return NULL;
}

static tcp_conn_t *tcp_listener(u16 dport)
{
    for (int i = 0; i < TCP_MAX_CONN; i++) {
        tcp_conn_t *c = &conns[i];
        if (c->state == TCP_LISTEN && c->dport == dport) return c;
    }
    return NULL;
}

static void tcp_handle(const u8 *pkt, u16 len, u32 src_ip, u16 sport, u16 dport)
{
    tcp_hdr_t h;
    if (len < 20) return;
    memcpy(&h, pkt, 20);
    u8 flags = h.flags;
    u32 seq = bswap32(h.seq);
    u32 ack = bswap32(h.ack);
    u16 hlen = (u16)((h.off_flags >> 4) * 4);
    if (hlen < 20 || hlen > len) return;
    u16 dlen = (u16)(len - hlen);
    const u8 *data = pkt + hlen;
    if (tcp_checksum(src_ip, my_ip, pkt, len) != 0) return;

    tcp_conn_t *c = tcp_find(src_ip, sport, dport);
    if (!c) {
        tcp_conn_t *l = tcp_listener(dport);
        if (l && (flags & TCP_SYN)) {
            c = tcp_free_conn();
            if (!c) return;
            memset(c, 0, sizeof *c);
            c->ip = src_ip;
            c->sport = sport;
            c->dport = dport;
            c->seq = ((u32)timer_get_ticks() * 2654435761u) | 0x40000000u;
            c->ack = seq + 1;
            c->state = TCP_SYN_RCVD;
            c->ticks = timer_get_ticks();
            tcp_send_seg(c, TCP_SYN | TCP_ACK, c->seq, c->ack, NULL, 0);
            c->seq++;
        }
        return;
    }
    c->ticks = timer_get_ticks();

    if (flags & TCP_RST) {
        c->state = TCP_CLOSED;
        return;
    }
    if (c->state == TCP_SYN_SENT) {
        if (flags & TCP_SYN) {                      /* SYN-ACK */
            c->ack = seq + 1;
            c->seq = ack;
            c->state = TCP_ESTAB;
            tcp_send_seg(c, TCP_ACK, c->seq, c->ack, NULL, 0);
        }
        return;
    }
    if (c->state == TCP_SYN_RCVD && (flags & TCP_ACK))
        c->state = TCP_ESTAB;
    if (c->state != TCP_ESTAB && c->state != TCP_FIN_WAIT1)
        return;

    if ((flags & TCP_ACK) && c->wait_ack &&
        (i32)(ack - c->wait_ack) >= 0)
        c->wait_ack = 0;

    if (dlen && (i32)(seq - c->ack) == 0) {         /* in-order data */
        u16 space = (u16)(TCP_RX_BUF - c->rxlen);
        if (dlen > space) dlen = space;
        if (dlen) {
            memcpy(c->rxbuf + c->rxlen, data, dlen);
            c->rxlen += dlen;
            c->ack += dlen;
            tcp_send_seg(c, TCP_ACK, c->seq, c->ack, NULL, 0);
        }
    } else if (dlen && (i32)(seq - c->ack) > 0) {
        tcp_send_seg(c, TCP_ACK, c->seq, c->ack, NULL, 0);  /* out of order */
    }
    if (flags & TCP_FIN) {
        c->ack = seq + dlen + 1;
        tcp_send_seg(c, TCP_ACK, c->seq, c->ack, NULL, 0);
        c->state = TCP_CLOSED;
    }
}

static void ip_handle(const u8 *pkt, u16 len)
{
    ip_hdr_t h;
    if (len < 20) return;
    memcpy(&h, pkt, 20);
    if ((h.ver_ihl >> 4) != 4) return;
    u16 total = bswap16(h.total_len);
    u32 dst = bswap32(h.dst);
    u32 src = bswap32(h.src);
    if (dst != my_ip && dst != 0xFFFFFFFF) return;
    if (total > len) total = len;
    if (ip_checksum(pkt, 20) != 0) return;
    if (h.proto == 1) {
        icmp_handle(pkt + 20, (u16)(total - 20), src);
    } else if (h.proto == 6) {
        tcp_hdr_t th;
        if (total < 40) return;
        memcpy(&th, pkt + 20, 20);
        tcp_handle(pkt + 20, (u16)(total - 20), src,
                   bswap16(th.sport), bswap16(th.dport));
    }
}

void net_poll(void)
{
    u8 frame[1600];
    u16 len;
    if (!net_ready) return;
    while ((len = ne_get_frame(frame)) > 0) {
        if (len < 14) continue;
        u16 etype = (u16)((u16)frame[12] << 8 | frame[13]);
        if (etype == 0x0806) {
            arp_handle(frame + 14, (u16)(len - 14));
        } else if (etype == 0x0800 && len >= 34) {
            ip_handle(frame + 14, (u16)(len - 14));
        }
    }
}

/* ---- public API ---- */

int net_init(void)
{
    u16 iobase;
    if (!pci_find_ne2k(&iobase)) return 0;
    ne_base = iobase;
    ne_init();
    net_ready = 1;
    return 1;
}

int net_up(void) { return net_ready; }

void net_get_mac(char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) {
        out[i * 3] = hex[ne_mac[i] >> 4];
        out[i * 3 + 1] = hex[ne_mac[i] & 0xF];
        out[i * 3 + 2] = (i < 5) ? ':' : 0;
    }
}

u32 net_ip_parse(const char *s)
{
    u32 ip = 0;
    u32 part = 0;
    int shifts = 3;
    while (*s) {
        if (*s == '.') {
            ip |= part << (shifts-- * 8);
            part = 0;
        } else if (*s >= '0' && *s <= '9') {
            part = part * 10 + (u32)(*s - '0');
        }
        s++;
    }
    if (shifts >= 0) ip |= part << (shifts * 8);
    return ip;
}

void net_ip_format(u32 ip, char *out)
{
    char tmp[8];
    itoa(ip >> 24, out, 10);
    strcat(out, ".");
    itoa((ip >> 16) & 0xFF, tmp, 10);
    strcat(out, tmp);
    strcat(out, ".");
    itoa((ip >> 8) & 0xFF, tmp, 10);
    strcat(out, tmp);
    strcat(out, ".");
    itoa(ip & 0xFF, tmp, 10);
    strcat(out, tmp);
}

/* ---- TCP public API ---- */

tcp_conn_t *tcp_connect(u32 ip, u16 port, int timeout_ms)
{
    tcp_conn_t *c;
    if (!net_ready) return NULL;
    c = tcp_free_conn();
    if (!c) return NULL;
    memset(c, 0, sizeof *c);
    c->ip = ip;
    c->sport = port;
    c->dport = ++tcp_ephemeral;
    c->state = TCP_SYN_SENT;
    c->seq = ((u32)timer_get_ticks() * 2654435761u + tcp_ephemeral) |
             0x40000000u;
    c->ticks = timer_get_ticks();
    tcp_send_seg(c, TCP_SYN, c->seq, 0, NULL, 0);
    c->seq++;
    u32 deadline = timer_get_ticks() + (u32)(timeout_ms / 10);
    while ((i32)(timer_get_ticks() - deadline) < 0) {
        net_poll();
        if (c->state == TCP_ESTAB) return c;
        if (c->state == TCP_CLOSED) break;          /* RST */
    }
    c->state = TCP_CLOSED;
    return NULL;
}

int tcp_send(tcp_conn_t *c, const u8 *data, int len)
{
    if (!net_ready || !c || c->state != TCP_ESTAB) return -1;
    while (len > 0) {
        int n = len > TCP_MSS ? TCP_MSS : len;
        tcp_send_seg(c, TCP_PSH | TCP_ACK, c->seq, c->ack, data, (u16)n);
        c->wait_ack = c->seq + (u32)n;
        c->seq += (u32)n;
        data += n;
        len -= n;
        u32 deadline = timer_get_ticks() + 100;     /* 1 s per chunk */
        while (c->wait_ack && (i32)(timer_get_ticks() - deadline) < 0) {
            net_poll();
            if (c->state != TCP_ESTAB) return -1;
        }
        if (c->wait_ack) return -1;
    }
    return 0;
}

int tcp_recv(tcp_conn_t *c, u8 *buf, int maxlen, int timeout_ms)
{
    u32 deadline = timer_get_ticks() + (u32)(timeout_ms / 10);
    for (;;) {
        net_poll();
        if (c->rxpos < c->rxlen) {
            int n = c->rxlen - c->rxpos;
            if (n > maxlen) n = maxlen;
            memcpy(buf, c->rxbuf + c->rxpos, n);
            c->rxpos += n;
            if (c->rxpos == c->rxlen) c->rxpos = c->rxlen = 0;
            return n;
        }
        if (c->state == TCP_CLOSED) return -1;
        if ((i32)(timer_get_ticks() - deadline) >= 0) return 0;
    }
}

int tcp_close(tcp_conn_t *c)
{
    if (!c || c->state == TCP_CLOSED) return 0;
    if (c->state == TCP_ESTAB) {
        tcp_send_seg(c, TCP_FIN | TCP_ACK, c->seq, c->ack, NULL, 0);
        c->seq++;
        c->state = TCP_FIN_WAIT1;
        u32 deadline = timer_get_ticks() + 50;      /* 0.5 s */
        while (c->state == TCP_FIN_WAIT1 &&
               (i32)(timer_get_ticks() - deadline) < 0)
            net_poll();
    }
    c->state = TCP_CLOSED;
    return 0;
}

int tcp_listen(u16 port)
{
    tcp_conn_t *c;
    if (!net_ready) return -1;
    if (tcp_listener(port)) return 0;
    c = tcp_free_conn();
    if (!c) return -1;
    memset(c, 0, sizeof *c);
    c->state = TCP_LISTEN;
    c->dport = port;
    return 0;
}

u32 tcp_peer_ip(tcp_conn_t *c)
{
    return c ? c->ip : 0;
}

tcp_conn_t *tcp_accept(u16 port, int timeout_ms)
{
    u32 deadline = timer_get_ticks() + (u32)(timeout_ms / 10);
    for (;;) {
        net_poll();
        for (int i = 0; i < TCP_MAX_CONN; i++) {
            tcp_conn_t *c = &conns[i];
            if (c->state == TCP_ESTAB && c->dport == port)
                return c;
        }
        if ((i32)(timer_get_ticks() - deadline) >= 0) return NULL;
    }
}