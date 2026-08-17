/* KripOSReborn - FTP client ('ftp <ip> [port]') and server ('ftpserv').
   Client: anonymous login, PASV mode, dir/get/put/cd/pwd. Server: port 21,
   PASV data ports 21000+, LIST/RETR/STOR/CWD/CDUP/PWD/SYST/TYPE/FEAT/QUIT,
   one client at a time, ESC stops it. Transfers are buffered in the heap
   (max 256 KB per file - the 1 MB kmalloc pool). */

#include "common.h"
#include "string.h"
#include "screen.h"
#include "keyboard.h"
#include "timer.h"
#include "fs.h"
#include "net.h"

#define FTP_MAX_FILE 262144

/* ---- small helpers ---- */

extern char *cwd_string(void);

/* non-blocking ESC check (breaks transfers / server loop) */
static int user_esc(void)
{
    while (kbd_has_event()) {
        key_event_t e = kbd_get_event();
        if (!e.released && e.key == KEY_ESC) return 1;
    }
    return 0;
}

/* one line of user input; returns length, -1 = ESC/Ctrl+C */
static int ftp_readline(char *buf, int max)
{
    int n = 0;
    buf[0] = 0;
    for (;;) {
        key_event_t e = kbd_get_event();
        if (e.released) continue;
        if (!e.ch && !e.key) {
            cpu_halt();
            continue;
        }
        if (e.mods & KEYMOD_CTRL && (e.ch == 'c' || e.ch == 3)) {
            screen_write("\n");
            return -1;
        }
        if (e.key == KEY_ESC) {
            screen_write("\n");
            return -1;
        }
        if (e.key == KEY_ENTER) {
            screen_write("\n");
            return n;
        }
        if (e.key == KEY_BACKSPACE) {
            if (n > 0) {
                n--;
                buf[n] = 0;
                screen_write("\b \b");
            }
            continue;
        }
        if (e.ch >= 0x20 && n < max - 1) {
            buf[n++] = e.ch;
            buf[n] = 0;
            screen_putchar(e.ch);
        }
    }
}

/* read one CRLF-terminated line from the control connection;
   returns 1 = line, 0 = timeout, -1 = connection closed */
static char ftp_acc[512];
static int  ftp_acc_n = 0;

static int ftp_read_line(tcp_conn_t *c, char *out, int max, int timeout_ms)
{
    u32 deadline = timer_get_ticks() + (u32)(timeout_ms / 10);
    for (;;) {
        u8 b;
        int r = tcp_recv(c, &b, 1, timeout_ms);
        if (r > 0) {
            if (b == '\n') {
                if (ftp_acc_n && ftp_acc[ftp_acc_n - 1] == '\r')
                    ftp_acc_n--;
                int l = ftp_acc_n < max - 1 ? ftp_acc_n : max - 1;
                memcpy(out, ftp_acc, l);
                out[l] = 0;
                ftp_acc_n = 0;
                return 1;
            }
            if (b == '\r') continue;
            if (ftp_acc_n < 511) ftp_acc[ftp_acc_n++] = b;
        } else if (r == -1) {
            ftp_acc_n = 0;
            return -1;
        }
        if ((i32)(timer_get_ticks() - deadline) >= 0) return 0;
    }
}

static int ftp_send_cmd(tcp_conn_t *c, const char *cmd)
{
    u8 line[600];
    int n = strlen(cmd);
    if (n > 590) n = 590;
    memcpy(line, cmd, n);
    line[n++] = '\r';
    line[n++] = '\n';
    return tcp_send(c, line, n);
}

/* PASV (server side): open a listening data port, send the 227 response. */
static tcp_conn_t *ftp_pasv(tcp_conn_t *ctrl, u32 host_ip, char *resp, int rmax)
{
    static u16 data_port = 21000;
    data_port++;
    if (tcp_listen(data_port)) return NULL;
    char buf[64];
    buf[0] = 0;
    strcat(buf, "227 Entering Passive Mode (10,0,2,15,");
    itoa(data_port / 256, buf + strlen(buf), 10);
    strcat(buf, ",");
    itoa(data_port % 256, buf + strlen(buf), 10);
    strcat(buf, ")");
    ftp_send_cmd(ctrl, buf);
    if (ftp_read_line(ctrl, resp, rmax, 1000) != 1) return NULL;
    if (strncmp(resp, "227", 3) != 0) return NULL;
    return tcp_connect(host_ip, data_port, 2000);
}

/* PASV (client side): send PASV, parse the peer's 227, connect to it. */
static tcp_conn_t *ftp_pasv_connect(tcp_conn_t *ctrl, char *resp, int rmax)
{
    ftp_send_cmd(ctrl, "PASV");
    if (ftp_read_line(ctrl, resp, rmax, 1000) != 1) return NULL;
    if (strncmp(resp, "227", 3) != 0) return NULL;
    int i = strchr(resp, '(');
    if (i < 0) return NULL;
    const char *p = resp + i + 1;
    u32 ip = 0;
    int port = 0;
    for (int k = 0; k < 6; k++) {
        while (*p < '0' || *p > '9') {
            if (!*p) return NULL;
            p++;
        }
        int v = 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
        if (k < 4) ip = (ip << 8) | (u32)v;
        else port = port * 256 + v;
    }
    return tcp_connect(ip, (u16)port, 2000);
}

/* ---- FTP client ---- */

int cmd_ftp(const char *arg)
{
    if (!net_up()) {
        screen_write_color("ftp: no network adapter\n", SCREEN_COLOR_LIGHT_RED);
        return 0;
    }
    char host[64] = NET_GW_TEXT;
    u16 port = 21;
    if (arg && arg[0]) {
        char tmp[96];
        strncpy(tmp, arg, 95);
        tmp[95] = 0;
        int p = strchr(tmp, ' ');
        if (p >= 0) {
            tmp[p] = 0;
            const char *ps = tmp + p + 1;
            port = (u16)atoi(ps);
        }
        strncpy(host, tmp, 63);
        host[63] = 0;
    }
    u32 ip = net_ip_parse(host);
    char ipstr[32];
    net_ip_format(ip, ipstr);

    screen_write_color("Connecting to ", SCREEN_COLOR_LIGHT_GRAY);
    screen_write_color(ipstr, SCREEN_COLOR_LIGHT_CYAN);
    screen_write(":");
    char buf[8];
    itoa(port, buf, 10);
    screen_write(buf);
    screen_write("...\n");

    tcp_conn_t *c = tcp_connect(ip, port, 3000);
    if (!c) {
        screen_write_color("ftp: connection failed\n", SCREEN_COLOR_LIGHT_RED);
        return 0;
    }

    char line[512];
    if (ftp_read_line(c, line, 512, 1000) != 1) {
        screen_write_color("ftp: no greeting\n", SCREEN_COLOR_LIGHT_RED);
        tcp_close(c);
        return 0;
    }
    screen_write(line);
    screen_write("\n");

    ftp_send_cmd(c, "USER anonymous");
    if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
    screen_write(line);
    screen_write("\n");
    ftp_send_cmd(c, "PASS guest@");
    if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
    screen_write(line);
    screen_write("\n");
    if (strncmp(line, "230", 3) != 0) {
        screen_write_color("ftp: login rejected\n", SCREEN_COLOR_LIGHT_RED);
        tcp_close(c);
        return 0;
    }

    for (;;) {
        screen_write_color("ftp> ", SCREEN_COLOR_LIGHT_CYAN);
        char cmd[160];
        int n = ftp_readline(cmd, 160);
        if (n < 0) {
            ftp_send_cmd(c, "QUIT");
            tcp_close(c);
            return 0;
        }
        if (!n) continue;

        if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
            ftp_send_cmd(c, "QUIT");
            ftp_read_line(c, line, 512, 500);
            screen_write(line);
            screen_write("\n");
            tcp_close(c);
            return 0;
        }
        if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
            screen_write("  help        this text\n"
                         "  dir         list remote directory (PASV)\n"
                         "  get <file>  download a file (saved to current dir)\n"
                         "  put <file>  upload a local file\n"
                         "  cd <path>   change remote directory\n"
                         "  pwd         print remote directory\n"
                         "  quit        close the connection\n");
            continue;
        }

        int sp = strchr(cmd, ' ');
        char *argp = NULL;
        if (sp >= 0) {
            cmd[sp] = 0;
            argp = cmd + sp + 1;
        }

        if (strcmp(cmd, "pwd") == 0) {
            ftp_send_cmd(c, "PWD");
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
        } else if (strcmp(cmd, "cd") == 0) {
            if (!argp || !argp[0]) {
                screen_write_color("ftp: cd <path>\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            char q[600];
            strcpy(q, "CWD ");
            strcat(q, argp);
            ftp_send_cmd(c, q);
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
            if (strncmp(line, "250", 3) != 0)
                screen_write_color("ftp: cd failed\n", SCREEN_COLOR_LIGHT_RED);
        } else if (strcmp(cmd, "dir") == 0 || strcmp(cmd, "ls") == 0) {
            tcp_conn_t *d = ftp_pasv_connect(c, line, 512);
            if (!d) {
                screen_write_color("ftp: PASV failed\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            screen_write(line);
            screen_write("\n");
            ftp_send_cmd(c, "LIST");
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
            if (strncmp(line, "150", 3) != 0) {
                screen_write_color("ftp: LIST failed\n", SCREEN_COLOR_LIGHT_RED);
                tcp_close(d);
                continue;
            }
            u8 chunk[2048];
            for (;;) {
                int r = tcp_recv(d, chunk, sizeof chunk, 5000);
                if (r <= 0) break;
                for (int i = 0; i < r; i++)
                    screen_putchar(chunk[i]);
            }
            tcp_close(d);
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
        } else if (strcmp(cmd, "get") == 0) {
            if (!argp || !argp[0]) {
                screen_write_color("ftp: get <file>\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            tcp_conn_t *d = ftp_pasv_connect(c, line, 512);
            if (!d) {
                screen_write_color("ftp: PASV failed\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            char q[600];
            strcpy(q, "RETR ");
            strcat(q, argp);
            ftp_send_cmd(c, q);
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
            if (strncmp(line, "150", 3) != 0 && strncmp(line, "125", 3) != 0) {
                screen_write_color("ftp: RETR failed\n", SCREEN_COLOR_LIGHT_RED);
                tcp_close(d);
                continue;
            }
            u8 *data = kmalloc(FTP_MAX_FILE);
            if (!data) {
                screen_write_color("ftp: out of memory\n", SCREEN_COLOR_LIGHT_RED);
                tcp_close(d);
                continue;
            }
            int total = 0;
            int abort = 0;
            while (total < FTP_MAX_FILE) {
                int r = tcp_recv(d, data + total, FTP_MAX_FILE - total, 5000);
                if (r == -1) break;
                if (r == 0) { abort = 1; break; }
                total += r;
                if (user_esc()) { abort = 1; break; }
            }
            tcp_close(d);
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
            if (abort) {
                kfree(data);
                continue;
            }
            const char *name = argp;
            for (const char *s = argp; *s; s++)
                if (*s == '/') name = s + 1;
            i32 f = fs_find(fs_cwd, name);
            if (f < 0) f = fs_create(fs_cwd, name, 0);
            if (f < 0 || fs_write(f, (char *)data, total) != 0) {
                screen_write_color("ftp: cannot save file\n", SCREEN_COLOR_LIGHT_RED);
            } else {
                screen_write_color("saved ", SCREEN_COLOR_LIGHT_GREEN);
                screen_write_color(name, SCREEN_COLOR_LIGHT_GREEN);
                screen_write(" (");
                char nb[12];
                itoa(total, nb, 10);
                screen_write(nb);
                screen_write(" bytes)\n");
            }
            kfree(data);
        } else if (strcmp(cmd, "put") == 0) {
            if (!argp || !argp[0]) {
                screen_write_color("ftp: put <file>\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            i32 f = fs_lookup(argp);
            if (f < 0) {
                screen_write_color("ftp: no such local file\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            u32 size = fs_entry_size(f);
            if (size > FTP_MAX_FILE) {
                screen_write_color("ftp: file too big (256 KB max)\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            u8 *data = kmalloc(size ? size : 1);
            if (!data) {
                screen_write_color("ftp: out of memory\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            fs_read(f, (char *)data, size);
            tcp_conn_t *d = ftp_pasv_connect(c, line, 512);
            if (!d) {
                kfree(data);
                screen_write_color("ftp: PASV failed\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            char q[600];
            strcpy(q, "STOR ");
            const char *name = argp;
            for (const char *s = argp; *s; s++)
                if (*s == '/') name = s + 1;
            strcat(q, name);
            ftp_send_cmd(c, q);
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
            if (strncmp(line, "150", 3) != 0) {
                screen_write_color("ftp: STOR rejected\n", SCREEN_COLOR_LIGHT_RED);
                tcp_close(d);
                kfree(data);
                continue;
            }
            int r = tcp_send(d, data, (int)size);
            tcp_close(d);
            kfree(data);
            if (r != 0) {
                screen_write_color("ftp: upload failed\n", SCREEN_COLOR_LIGHT_RED);
                continue;
            }
            if (ftp_read_line(c, line, 512, 1000) != 1) goto lost;
            screen_write(line);
            screen_write("\n");
            if (strncmp(line, "226", 3) == 0)
                screen_write_color("upload ok\n", SCREEN_COLOR_LIGHT_GREEN);
        } else {
            screen_write_color("ftp: unknown command (try 'help')\n", SCREEN_COLOR_LIGHT_RED);
        }
        continue;
lost:
        screen_write_color("ftp: connection lost\n", SCREEN_COLOR_LIGHT_RED);
        break;
    }
    tcp_close(c);
    return 0;
}

/* ---- FTP server ---- */

static void fsrv_send(tcp_conn_t *c, const char *s)
{
    u8 line[600];
    int n = strlen(s);
    if (n > 590) n = 590;
    memcpy(line, s, n);
    line[n++] = '\r';
    line[n++] = '\n';
    tcp_send(c, line, n);
}

static char fsrv_acc[512];
static int  fsrv_acc_n = 0;

static int fsrv_read_line(tcp_conn_t *c, char *out, int max)
{
    for (;;) {
        u8 b;
        int r = tcp_recv(c, &b, 1, 5000);
        if (r <= 0) return -1;
        if (b == '\n') {
            int l = fsrv_acc_n < max - 1 ? fsrv_acc_n : max - 1;
            memcpy(out, fsrv_acc, l);
            out[l] = 0;
            fsrv_acc_n = 0;
            return l;
        }
        if (b == '\r') continue;
        if (fsrv_acc_n < 511) fsrv_acc[fsrv_acc_n++] = b;
    }
}

/* build an ls-style listing of the current directory */
static char *fsrv_listing(void)
{
    u32 cap = 8192;
    char *out = kmalloc(cap);
    if (!out) return NULL;
    u32 len = 0;
    for (i32 e = fs_entry_first_child(fs_cwd); e >= 0; e = fs_entry_next_sib(e)) {
        const char *nm = fs_entry_name(e);
        u32 sz = fs_entry_size(e);
        int is_dir = fs_entry_is_dir(e);
        char line[128];
        line[0] = 0;
        strcpy(line, is_dir ? "drwxr-xr-x 1 0 0 4096 Jan 01 00:00 " :
                              "-rw-r--r-- 1 0 0 ");
        if (!is_dir) {
            char nb[12];
            itoa(sz, nb, 10);
            strcat(line, nb);
            strcat(line, " Jan 01 00:00 ");
        }
        strcat(line, nm);
        strcat(line, "\r\n");
        u32 add = strlen(line);
        if (len + add + 1 > cap) break;
        memcpy(out + len, line, add);
        len += add;
    }
    out[len] = 0;
    return out;
}

int cmd_ftpserv(const char *arg)
{
    (void)arg;
    if (!net_up()) {
        screen_write_color("ftpserv: no network adapter\n", SCREEN_COLOR_LIGHT_RED);
        return 0;
    }
    if (tcp_listen(21)) {
        screen_write_color("ftpserv: cannot listen on port 21\n", SCREEN_COLOR_LIGHT_RED);
        return 0;
    }
    screen_write_color("FTP server listening on port 21 (ESC to stop)\n",
                       SCREEN_COLOR_LIGHT_GREEN);

    for (;;) {
        screen_write("Waiting for a client...\n");
        tcp_conn_t *c = tcp_accept(21, 3000);
        if (!c) {
            if (user_esc()) break;
            continue;
        }
        char ipstr[32];
        net_ip_format(tcp_peer_ip(c), ipstr);
        screen_write_color("client ", SCREEN_COLOR_LIGHT_CYAN);
        screen_write_color(ipstr, SCREEN_COLOR_LIGHT_CYAN);
        screen_write(" connected\n");

        fsrv_send(c, "220 KripOSReborn FTP server ready");
        char line[512];
        for (;;) {
            if (user_esc()) break;
            if (fsrv_read_line(c, line, 512) < 0) break;
            int sp = strchr(line, ' ');
            char *argp = NULL;
            if (sp >= 0) {
                line[sp] = 0;
                argp = line + sp + 1;
                while (*argp == ' ') argp++;
            }

            if (strcmp(line, "USER") == 0) {
                fsrv_send(c, "331 Password required");
            } else if (strcmp(line, "PASS") == 0) {
                fsrv_send(c, "230 Logged in");
            } else if (strcmp(line, "SYST") == 0) {
                fsrv_send(c, "215 UNIX Type: L8");
            } else if (strcmp(line, "TYPE") == 0) {
                fsrv_send(c, "200 Type set");
            } else if (strcmp(line, "FEAT") == 0) {
                fsrv_send(c, "211 End");
            } else if (strcmp(line, "PWD") == 0 || strcmp(line, "XPWD") == 0) {
                char r[600];
                strcpy(r, "257 \"");
                strcat(r, cwd_string());
                strcat(r, "\" is the current directory");
                fsrv_send(c, r);
            } else if (strcmp(line, "CDUP") == 0) {
                i32 p = fs_entry_parent(fs_cwd);
                if (p >= 0) fs_cwd = p;
                fsrv_send(c, "250 OK");
            } else if (strcmp(line, "CWD") == 0) {
                if (argp && argp[0]) {
                    i32 f = fs_lookup(argp);
                    if (f >= 0 && fs_entry_is_dir(f)) {
                        fs_cwd = f;
                        fsrv_send(c, "250 OK");
                    } else {
                        fsrv_send(c, "550 No such directory");
                    }
                } else {
                    fsrv_send(c, "550 Missing argument");
                }
            } else if (strcmp(line, "LIST") == 0) {
                char resp[512];
                tcp_conn_t *d = ftp_pasv(c, tcp_peer_ip(c), resp, 512);
                if (!d) {
                    fsrv_send(c, "425 Cannot open data connection");
                    continue;
                }
                fsrv_send(c, "150 Here comes the directory listing");
                char *lst = fsrv_listing();
                if (lst) {
                    tcp_send(d, (u8 *)lst, strlen(lst));
                    kfree(lst);
                }
                tcp_close(d);
                fsrv_send(c, "226 Directory send OK");
            } else if (strcmp(line, "RETR") == 0) {
                if (!argp || !argp[0]) {
                    fsrv_send(c, "550 Missing argument");
                    continue;
                }
                i32 f = fs_lookup(argp);
                if (f < 0) {
                    fsrv_send(c, "550 No such file");
                    continue;
                }
                u32 size = fs_entry_size(f);
                if (size > FTP_MAX_FILE) {
                    fsrv_send(c, "550 File too big");
                    continue;
                }
                u8 *data = kmalloc(size ? size : 1);
                if (!data) {
                    fsrv_send(c, "451 Out of memory");
                    continue;
                }
                fs_read(f, (char *)data, size);
                char resp[512];
                tcp_conn_t *d = ftp_pasv(c, tcp_peer_ip(c), resp, 512);
                if (!d) {
                    kfree(data);
                    fsrv_send(c, "425 Cannot open data connection");
                    continue;
                }
                fsrv_send(c, "150 Opening data connection");
                int r = tcp_send(d, data, (int)size);
                tcp_close(d);
                kfree(data);
                fsrv_send(c, r == 0 ? "226 Transfer complete"
                                    : "426 Connection closed");
            } else if (strcmp(line, "STOR") == 0) {
                if (!argp || !argp[0]) {
                    fsrv_send(c, "550 Missing argument");
                    continue;
                }
                char resp[512];
                tcp_conn_t *d = ftp_pasv(c, tcp_peer_ip(c), resp, 512);
                if (!d) {
                    fsrv_send(c, "425 Cannot open data connection");
                    continue;
                }
                fsrv_send(c, "150 Ok to send data");
                u8 *data = kmalloc(FTP_MAX_FILE);
                if (!data) {
                    tcp_close(d);
                    fsrv_send(c, "451 Out of memory");
                    continue;
                }
                int total = 0;
                int fail = 0;
                for (;;) {
                    int r = tcp_recv(d, data + total, FTP_MAX_FILE - total, 5000);
                    if (r == -1) break;
                    if (r == 0) { fail = 1; break; }
                    total += r;
                    if (total >= FTP_MAX_FILE) break;
                }
                tcp_close(d);
                if (fail) {
                    kfree(data);
                    fsrv_send(c, "426 Connection closed");
                    continue;
                }
                const char *name = argp;
                for (const char *s = argp; *s; s++)
                    if (*s == '/') name = s + 1;
                i32 f = fs_find(fs_cwd, name);
                if (f < 0) f = fs_create(fs_cwd, name, 0);
                if (f < 0 || fs_write(f, (char *)data, total) != 0) {
                    kfree(data);
                    fsrv_send(c, "550 Cannot store file");
                    continue;
                }
                kfree(data);
                screen_write_color("received ", SCREEN_COLOR_LIGHT_GREEN);
                screen_write(name);
                screen_write(" (");
                char nb[12];
                itoa(total, nb, 10);
                screen_write(nb);
                screen_write(" bytes)\n");
                fsrv_send(c, "226 Transfer complete");
            } else if (strcmp(line, "QUIT") == 0) {
                fsrv_send(c, "221 Goodbye");
                break;
            } else if (strcmp(line, "NOOP") == 0) {
                fsrv_send(c, "200 OK");
            } else {
                fsrv_send(c, "502 Command not implemented");
            }
        }
        tcp_close(c);
        screen_write("client disconnected\n");
    }
    screen_write("FTP server stopped\n");
    return 0;
}