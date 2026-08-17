/* KripOSReborn - network API: NE2000 driver + minimal ARP/IP/ICMP/TCP
   stack. QEMU user networking (slirp): guest = 10.0.2.15, host = 10.0.2.2. */

#ifndef NET_H
#define NET_H

#include "common.h"

#define NET_IP_TEXT "10.0.2.15"
#define NET_GW_TEXT "10.0.2.2"

int  net_init(void);        /* scan PCI, init the NIC; 1 = ready */
int  net_up(void);          /* NIC is up */
void net_poll(void);        /* process received packets */
void net_get_mac(char *out);/* "52:54:00:12:34:56" */

u32  net_ip_parse(const char *s);   /* "10.0.2.2" -> host-order u32 */
void net_ip_format(u32 ip, char *out);

int  net_ping(u32 ip, int timeout_ms);   /* 1 = reply received */

typedef struct tcp_conn tcp_conn_t;

tcp_conn_t *tcp_connect(u32 ip, u16 port, int timeout_ms); /* NULL on fail */
int  tcp_send(tcp_conn_t *c, const u8 *data, int len);     /* 0 = ok */
int  tcp_recv(tcp_conn_t *c, u8 *buf, int maxlen, int timeout_ms);
                                                  /* bytes, 0 = timeout, -1 = closed */
int  tcp_close(tcp_conn_t *c);
int  tcp_listen(u16 port);                       /* server side */
tcp_conn_t *tcp_accept(u16 port, int timeout_ms);/* NULL on timeout */
u32  tcp_peer_ip(tcp_conn_t *c);                 /* remote address, host order */

#endif