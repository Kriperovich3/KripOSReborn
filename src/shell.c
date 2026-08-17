/* KripOSReborn - shell: command prompt with address line, history, commands */

#include "common.h"
#include "screen.h"
#include "string.h"
#include "keyboard.h"
#include "timer.h"
#include "fs.h"
#include "memory.h"
#include "disk.h"
#define CMD_LINE_MAX 256
#define CMD_HIST_MAX 32

extern void editor_run(const char *filename);
extern void games_run(void);
extern void settings_run(void);
extern void basic_run(const char *filename);
extern void bf_run(const char *filename);
extern void install_run(void);
extern void dos_run(const char *arg);
extern int cmd_ftp(const char *arg);
extern int cmd_ftpserv(const char *arg);

#include "net.h"

static char linebuf[CMD_LINE_MAX];
static int  line_len = 0;

static u8 line_start_x = 0;
static u8 line_start_y = 0;

static char history[CMD_HIST_MAX][CMD_LINE_MAX];
static int  hist_count = 0;
static int  hist_pos = -1;

static u8 prompt_color = SCREEN_COLOR_LIGHT_GREEN;
static u8 path_color   = SCREEN_COLOR_LIGHT_CYAN;

/* ---- system identity from /etc/sys.conf ---- */

static char sys_user[24] = "kripos";
static char sys_host[24] = "kripos-pc";
static char sys_pass[24] = "";

static void sys_load_config(void)
{
    i32 f = fs_lookup("/etc/sys.conf");
    if (f < 0 || fs_entry_is_dir(f)) return;
    u32 size = fs_entry_size(f);
    if (size == 0 || size > 512) return;
    char *buf = (char *)kmalloc(size + 1);
    if (!buf) return;
    fs_read(f, buf, size);
    buf[size] = 0;

    /* parse line by line: strtok splits on spaces only, useless here */
    char *p = buf;
    while (p && *p) {
        int nl = strchr(p, '\n');
        if (nl >= 0) p[nl] = 0;
        if (strncmp(p, "username=", 9) == 0 && p[9])
            strncpy(sys_user, p + 9, 23), sys_user[23] = 0;
        else if (strncmp(p, "hostname=", 9) == 0 && p[9])
            strncpy(sys_host, p + 9, 23), sys_host[23] = 0;
        else if (strncmp(p, "password=", 9) == 0) {
            int n = 0;
            while (p[9 + n] && n < 23) {
                sys_pass[n] = (char)(p[9 + n] ^ 0x5A);
                n++;
            }
            sys_pass[n] = 0;
        }
        p = nl >= 0 ? p + nl + 1 : NULL;
    }
    kfree(buf);
}

static void prompt_user(void)
{
    screen_set_color(prompt_color);
    screen_write(sys_user);
    screen_set_color(SCREEN_COLOR_LIGHT_GRAY);
    screen_write("@");
    screen_set_color(prompt_color);
    screen_write(sys_host);
    screen_set_color(SCREEN_COLOR_YELLOW);
    screen_write(":");
}

char *cwd_string(void)
{
    static char path[FS_MAX_ENTRIES * FS_MAX_NAME];
    char parts[FS_MAX_ENTRIES][FS_MAX_NAME];
    int n = 0;
    i32 cur = fs_cwd;
    while (cur > 0 && n < FS_MAX_ENTRIES) {
        strcpy(parts[n++], fs_entry_name(cur));
        cur = fs_entry_parent(cur);
    }
    path[0] = '/';
    path[1] = 0;
    for (int i = n - 1; i >= 0; i--) {
        strcat(path, parts[i]);
        if (i > 0) strcat(path, "/");
    }
    return path;
}

static void print_prompt(void)
{
    prompt_user();
    screen_set_color(path_color);
    screen_write(cwd_string());
    screen_set_color(SCREEN_COLOR_YELLOW);
    screen_write("> ");
    screen_set_color(SCREEN_COLOR_WHITE);
    screen_get_cursor(&line_start_x, &line_start_y);
}

static void clear_line(void)
{
    line_len = 0;
    linebuf[0] = 0;
}

/* Redraw the whole input line, always starting from the prompt position,
   so erased / replaced text can never linger or overlap. */
static void redraw_line(void)
{
    screen_set_cursor(line_start_x, line_start_y);

    /* clear everything from the prompt position up to the line capacity */
    int total = line_start_x + CMD_LINE_MAX;
    for (int i = 0; i < total; i++) {
        int pos = line_start_x + i;
        screen_putchar_at(' ', (u8)(pos % SCREEN_WIDTH),
                          (u8)(line_start_y + pos / SCREEN_WIDTH),
                          screen_get_color());
    }

    screen_set_cursor(line_start_x, line_start_y);
    screen_write(linebuf);
    line_len = strlen(linebuf);
}

static int read_line(void)
{
    clear_line();
    for (;;) {
        key_event_t e = kbd_get_event();
        if (!e.ch && !e.key) {
            cpu_halt();        /* idle until the next interrupt */
            continue;
        }
        if (e.released) continue;

        if (e.mods & KEYMOD_CTRL && (e.ch == 'c' || e.ch == 3)) {
            clear_line();
            screen_write("^C\n");
            return -1;
        }
        if (e.mods & KEYMOD_CTRL && (e.ch == 'l' || e.ch == 12)) {
            screen_clear();
            print_prompt();
            screen_get_cursor(&line_start_x, &line_start_y);
            redraw_line();
            continue;
        }

        switch (e.key) {
            case KEY_ENTER:
                screen_write("\n");
                if (line_len > 0) {
                    if (hist_count == 0 || strcmp(history[(hist_count - 1) % CMD_HIST_MAX], linebuf) != 0) {
                        strcpy(history[hist_count % CMD_HIST_MAX], linebuf);
                        hist_count++;
                    }
                }
                hist_pos = hist_count;
                return 0;
            case KEY_BACKSPACE:
                if (line_len > 0) {
                    line_len--;
                    linebuf[line_len] = 0;
                    redraw_line();
                }
                break;
            case KEY_TAB: {
                const char *tok = linebuf;
                for (int i = 0; linebuf[i]; i++) {
                    if (linebuf[i] == ' ') tok = &linebuf[i + 1];
                }
                usize pre = strlen(tok);
                int n = 0;
                const char *match = NULL;
                for (i32 c = fs_entry_first_child(fs_cwd); c >= 0; c = fs_entry_next_sib(c)) {
                    const char *nm = fs_entry_name(c);
                    if (strncmp(nm, tok, pre) == 0) {
                        if (!match) match = nm;
                        n++;
                    }
                }
                if (n == 1 && match) {
                    usize mlen = strlen(match);
                    for (usize i = pre; i < mlen; i++) {
                        if (line_len < CMD_LINE_MAX - 1) {
                            linebuf[line_len++] = match[i];
                            linebuf[line_len] = 0;
                        }
                    }
                    redraw_line();
                } else if (n > 1) {
                    screen_write("\n");
                    for (i32 c = fs_entry_first_child(fs_cwd); c >= 0; c = fs_entry_next_sib(c)) {
                        const char *nm = fs_entry_name(c);
                        if (strncmp(nm, tok, pre) == 0) {
                            screen_write(nm);
                            screen_write("  ");
                        }
                    }
                    screen_write("\n");
                    print_prompt();
                    screen_write(linebuf);
                }
                break;
            }
            case KEY_UP:
                if (hist_count > 0) {
                    if (hist_pos > 0) hist_pos--;
                    if (hist_pos >= 0 && hist_pos < hist_count) {
                        strcpy(linebuf, history[hist_pos % CMD_HIST_MAX]);
                        redraw_line();
                    }
                }
                break;
            case KEY_DOWN:
                if (hist_count > 0 && hist_pos < hist_count - 1) {
                    hist_pos++;
                    strcpy(linebuf, history[hist_pos % CMD_HIST_MAX]);
                    redraw_line();
                } else if (hist_pos >= hist_count - 1) {
                    hist_pos = hist_count;
                    clear_line();
                    redraw_line();
                }
                break;
            case KEY_ESC:
                clear_line();
                redraw_line();
                break;
            default:
                if (e.ch && line_len < CMD_LINE_MAX - 1) {
                    redraw_line();      /* sync cursor before appending */
                    linebuf[line_len++] = e.ch;
                    linebuf[line_len] = 0;
                    screen_putchar(e.ch);
                }
                break;
        }
    }
}

static void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d)
{
    asm volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf));
}

static void cmd_kripfetch(void)
{
    static const char *logo[] = {
        "             .  .           ",
        "            .+:+ +.         ",
        "            .-..  .+        ",
        "        :++++++:.++=        ",
        "        ++++++++++++=       ",
        "       +++++++++++++++      ",
        "     ++++-+++++ ++ :++      ",
        "   @@+......+++ . +++++     ",
        "   +++++....+++  .+++++     ",
        "     +.++=..+++ +  +++++    ",
        "      +.++++ :+ ++++++.     ",
        "       ++    ++++++         ",
        "            +++++           ",
        "            +++             ",
        "            +               ",
        ""
    };
    static const char *labels[] = { "OS", "USER", "HOST", "KERNEL", "RESOLUTION",
                                    "SHELL", "MEM", "FS", "DISK", "UPTIME", "CPU", "GPU" };
    char val[48];
    char t1[16];
    char t2[16];

    u32 sec = timer_get_ticks() / 100;
    u32 min = sec / 60;
    sec %= 60;

    char cpu[64];
    u32 a = 0, b = 0, c = 0, d = 0;
    cpuid(0, &a, &b, &c, &d);
    char vendor[13];
    *(u32 *)&vendor[0] = b;
    *(u32 *)&vendor[4] = d;
    *(u32 *)&vendor[8] = c;
    vendor[12] = 0;
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a >= 0x80000004) {
        for (int i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, &a, &b, &c, &d);
            ((u32 *)cpu)[i * 4 + 0] = a;
            ((u32 *)cpu)[i * 4 + 1] = b;
            ((u32 *)cpu)[i * 4 + 2] = c;
            ((u32 *)cpu)[i * 4 + 3] = d;
        }
        cpu[48] = 0;
    } else {
        strcpy(cpu, vendor);
    }

    int rows = 15;
    for (int i = 0; i < rows; i++) {
        screen_write_color(logo[i], SCREEN_COLOR_GREEN);
        if (i == 0) {
            screen_write_color("  ", SCREEN_COLOR_WHITE);
            screen_write_color("KripOSReborn", SCREEN_COLOR_LIGHT_CYAN);
            screen_write("  ");
            screen_write_color(KERNEL_VERSION, SCREEN_COLOR_LIGHT_GRAY);
        } else if (i <= 12) {
            screen_write_color("  ", SCREEN_COLOR_WHITE);
            screen_write_color(labels[i - 1], SCREEN_COLOR_YELLOW);
            screen_write(": ");
            switch (i - 1) {
                case 0:
                    strncpy(val, KERNEL_VERSION, 39); val[39] = 0;
                    break;
                case 1:
                    strncpy(val, sys_user, 23); val[23] = 0;
                    break;
                case 2:
                    strncpy(val, sys_host, 23); val[23] = 0;
                    break;
                case 3:
                    strcpy(val, KERNEL_NAME);
                    break;
                case 4: {
                    u32 rw, rh;
                    screen_logical_resolution(&rw, &rh);
                    if (!rw || !rh)
                        screen_fb_resolution(&rw, &rh);
                    if (rw && rh) {
                        itoa(rw, t1, 10);
                        strcpy(val, t1);
                        strcat(val, "x");
                        itoa(rh, t1, 10);
                        strcat(val, t1);
                    } else {
                        strcpy(val, "text 80x25");
                    }
                    break;
                }
                case 5:
                    strcpy(val, "kripos shell");
                    break;
                case 6:
                    itoa(kmalloc_used() / 1024, t1, 10);
                    strcpy(val, t1);
                    strcat(val, "K / 1M");
                    break;
                case 7:
                    if (fs_on_disk()) strcpy(val, "ext2 (persistent)");
                    else strcpy(val, "RAM");
                    break;
                case 8:
                    itoa(disk_size_sectors() * 512 / (1024 * 1024), t1, 10);
                    strcpy(val, t1);
                    strcat(val, " MB");
                    break;
                case 9:
                    itoa(min, t1, 10);
                    itoa(sec, t2, 10);
                    strcpy(val, t1);
                    strcat(val, "m ");
                    strcat(val, t2);
                    strcat(val, "s");
                    break;
                case 10:
                    strncpy(val, cpu, 47); val[47] = 0;
                    break;
                case 11:
                    strcpy(val, "VGA (Bochs/QEMU)");
                    break;
                default:
                    val[0] = 0;
                    break;
            }
            screen_write_color(val, SCREEN_COLOR_LIGHT_GRAY);
        }
        screen_write("\n");
    }
}

#define HELP_PAGE_SIZE 5

static const char *help_entries[][2] = {
    { "help [page]", "show commands (5 per page, 'help 2' = page 2)" },
    { "clear",       "clear the screen" },
    { "ver",         "show OS version" },
    { "changelog",   "version history and what's new" },
    { "info",        "system information" },
    { "time",        "uptime" },
    { "ls [path]",   "list directory" },
    { "cd <path>",   "change directory" },
    { "pwd",         "print working directory" },
    { "cat <file>",  "print file contents" },
    { "touch <file>","create empty file" },
    { "mkdir <dir>", "create directory" },
    { "rm <path>",   "remove file or empty dir" },
    { "rename <a> <b>", "rename a file" },
    { "echo <text>", "print text" },
    { "echo text > f", "write text to file" },
    { "edit <file>", "open vim-like editor" },
    { "vim <file>",  "same as edit" },
    { "kripfetch",   "system info (neofetch-style)" },
    { "install",     "install KripOSReborn to the disk (Windows-style)" },
    { "settings",    "fullscreen settings app (display resolution)" },
    { "tech-games",  "game menu: pong, flappy bird, snake" },
    { "basic",       "TinyBASIC interpreter (basic <file>)" },
    { "bf",          "run a Brainfuck program (bf <file>)" },
    { "ping <ip>",   "ICMP echo (default " NET_GW_TEXT ")" },
    { "ftp <ip>",    "FTP client (dir, get, put, cd, pwd)" },
    { "ftpserv",     "FTP server on port 21 (ESC to stop)" },
    { "dos <file>",  "run a DOS program (.COM/.EXE)" },
    { "reboot",      "reboot the system" },
    { "poweroff",    "power off (QEMU)" },
    { "whoami",      "current user" },
    { "uname",       "kernel name" },
};
#define HELP_ENTRIES (sizeof(help_entries) / sizeof(help_entries[0]))
#define HELP_PAGES   ((HELP_ENTRIES + HELP_PAGE_SIZE - 1) / HELP_PAGE_SIZE)

static void cmd_help(const char *arg)
{
    int page = 1;
    if (arg && arg[0]) {
        page = atoi(arg);
        if (page < 1 || page > (int)HELP_PAGES) {
            char buf[16];
            screen_write_color("help: no such page '", SCREEN_COLOR_LIGHT_RED);
            screen_write_color(arg, SCREEN_COLOR_LIGHT_RED);
            screen_write_color("' (pages 1-", SCREEN_COLOR_LIGHT_RED);
            itoa(HELP_PAGES, buf, 10);
            screen_write_color(buf, SCREEN_COLOR_LIGHT_RED);
            screen_write_color(")\n", SCREEN_COLOR_LIGHT_RED);
            return;
        }
    }

    char buf[16];
    screen_write("KripOSReborn shell commands (page ");
    itoa(page, buf, 10);
    screen_write(buf);
    screen_write("/");
    itoa(HELP_PAGES, buf, 10);
    screen_write(buf);
    screen_write("):\n");

    int first = (page - 1) * HELP_PAGE_SIZE;
    int last = first + HELP_PAGE_SIZE;
    if (last > (int)HELP_ENTRIES) last = (int)HELP_ENTRIES;
    for (int i = first; i < last; i++) {
        screen_write("  ");
        screen_write_color(help_entries[i][0], SCREEN_COLOR_LIGHT_CYAN);
        screen_write(" ");
        screen_write(help_entries[i][1]);
        screen_write("\n");
    }
    screen_write("Type 'help <page>' to see other pages (1-");
    itoa(HELP_PAGES, buf, 10);
    screen_write(buf);
    screen_write("). Keys: Up/Down = history, Ctrl+L = clear, Ctrl+C = cancel\n");
}

static void cmd_ping(const char *arg)
{
    if (!net_up()) {
        screen_write_color("ping: no network adapter\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    u32 ip = net_ip_parse(arg && arg[0] ? arg : NET_GW_TEXT);
    char ipstr[32];
    net_ip_format(ip, ipstr);
    screen_write_color("PING ", SCREEN_COLOR_LIGHT_GRAY);
    screen_write_color(ipstr, SCREEN_COLOR_LIGHT_CYAN);
    screen_write(" (64 bytes)\n");
    u32 t0 = timer_get_ticks();
    int r = net_ping(ip, 3000);
    u32 dt = timer_get_ticks() - t0;
    if (r > 0) {
        screen_write_color("64 bytes from ", SCREEN_COLOR_LIGHT_GREEN);
        screen_write_color(ipstr, SCREEN_COLOR_LIGHT_GREEN);
        screen_write(": icmp_seq=1 ttl=64 time=");
        char buf[16];
        itoa((int)dt * 10, buf, 10);
        screen_write(buf);
        screen_write(" ms\n");
    } else if (r == 0) {
        screen_write_color("timeout: no reply from ", SCREEN_COLOR_LIGHT_RED);
        screen_write_color(ipstr, SCREEN_COLOR_LIGHT_RED);
        screen_write("\n");
    } else {
        screen_write_color("ping: stack not ready\n", SCREEN_COLOR_LIGHT_RED);
    }
}

#define CHANGELOG_COUNT 17
static const char *changelog_vers[CHANGELOG_COUNT] = {
    "1.0-DEV-7", "1.0-DEV-6", "1.0-DEV-5", "1.0-DEV-4", "1.0-DEV-3", "1.0-DEV-2", "1.0-DEV-1", "0.9.1", "0.9", "0.8.1", "0.8", "0.7.1", "0.7", "0.6", "0.5", "0.4", "0.2",
};
static const char *changelog_text[CHANGELOG_COUNT] = {
    "  + Paint finished: PS/2 mouse driver (IRQ12) fully working\n"
    "  (3-byte packets, resync, edge buttons), cursor starts in the\n"
    "  middle of the screen; keyboard fallback in Paint: arrows move\n"
    "  the cursor, Space/Enter draw, Backspace erases\n",
    "  + installer: progress bar while writing the disk\n"
    "  ([####### . . . . . ] NN%)\n",
    "  + DOS programs support ('dos'): built-in 8086 interpreter\n"
    "  runs 16-bit .COM and MZ .EXE files from the filesystem\n"
    "  + DOS API INT 21h: console I/O, FCB/ASCIIZ file functions\n"
    "  (open/create/delete/rename/mkdir/chdir), date/time, INT 10h/16h/1Ah\n"
    "  (ported from the x16-PRos compatibility layer)\n",
    "  + network: NE2000 driver + ARP/IP/ICMP/TCP stack\n"
    "  + ping <host>: ICMP echo\n"
    "  + ftp <host>: FTP client (USER/PASS, dir, get, put, cd, pwd)\n"
    "  + ftpserv: FTP server inside the OS (LIST, RETR, STOR, PASV)\n"
    "  + GRUB menu: 'LiveCD' entry (was 'without install')\n",
    "  + settings app ('settings'): fullscreen UI without terminal\n"
    "  + display resolution setting: Fullscreen (auto), 640x480, 1280x720, 1920x1080\n",
    "  + GRUB menu: 'without install' and 'Installer' entries (boot cmdline)\n"
    "  + installer: Backspace now works when typing (kbd_getch)\n"
    "  + boots from the hard disk: core.img with partition prefix (hd0,msdos1)\n",
    "  + Windows-style installer ('install'): partition the disk (MBR),\n"
    "  set user name, computer name and password (>= 6 chars)\n"
    "  + boots from the hard disk (GRUB stage1 + core.img + ext2 partition)\n"
    "  + fastfetch renamed to kripfetch; USER and HOST rows\n"
    "  + LICENSE.txt shipped on the system by default\n",
    "  + boot: full-width color strip after the logo (all 16 VGA colors)\n"
    "  + fastfetch: RESOLUTION (framebuffer pixels), KERNEL, SHELL rows\n",
    "  + TinyBASIC interpreter (basic <file>): LET/PRINT/INPUT/IF/GOTO/\n"
    "  GOSUB/RETURN/FOR..NEXT, SAVE/LOAD programs to the filesystem\n"
    "  + Brainfuck interpreter (bf <file>), 30000-cell tape\n"
    "  + ESC or Ctrl+C breaks runaway programs\n",
    "  + changelog <version>: show what was added in a specific version\n",
    "  + tech-games: mini games (pong, flappy bird, snake)\n"
    "  + games use the full screen, ESC - back to menu, 'exit' - back to shell\n",
    "  + full-screen framebuffer 1920x1080 (was letterboxed 1024x768)\n",
    "  + boots on real hardware via Ventoy (multiboot2 + framebuffer console)\n"
    "  + help <page>: 5 commands per page\n"
    "  + new command: changelog\n",
    "  + persistent ext2 filesystem on ATA disk\n"
    "  + vim editor with .vimrc support\n"
    "  + fastfetch (CPUID/GPU)\n",
    "  + tab completion for file names\n"
    "  + OS version in GRUB menu and boot banner\n",
    "  + .vimrc parser fixes, shell history\n",
    "  + first release: shell, RAM filesystem, vim editor\n",
};

static void cmd_changelog(const char *arg)
{
    int i;
    if (arg && arg[0]) {
        for (i = 0; i < CHANGELOG_COUNT; i++)
            if (strcmp(arg, changelog_vers[i]) == 0)
                break;
        if (i < CHANGELOG_COUNT) {
            screen_write_color("== KripOSReborn ", SCREEN_COLOR_LIGHT_CYAN);
            screen_write_color(arg, SCREEN_COLOR_YELLOW);
            screen_write_color(" ==\n", SCREEN_COLOR_LIGHT_CYAN);
            screen_write(changelog_text[i]);
            return;
        }
        screen_write_color("changelog: no such version '", SCREEN_COLOR_LIGHT_RED);
        screen_write_color(arg, SCREEN_COLOR_LIGHT_RED);
        screen_write_color("' (1.0-DEV-7, 1.0-DEV-6, 1.0-DEV-5, 1.0-DEV-4, 1.0-DEV-3, 1.0-DEV-2, 1.0-DEV-1, 0.9.1, 0.9, 0.8.1, 0.8, 0.7.1, 0.7, 0.6, 0.5, 0.4, 0.2)\n",
                           SCREEN_COLOR_LIGHT_RED);
        return;
    }
    screen_write_color("== KripOSReborn changelog ==\n", SCREEN_COLOR_LIGHT_CYAN);
    screen_write_color(KERNEL_VERSION, SCREEN_COLOR_YELLOW);
    screen_write(" codename '");
    screen_write_color(KERNEL_CODENAME, SCREEN_COLOR_LIGHT_MAGENTA);
    screen_write("'\n");
    for (i = 0; i < CHANGELOG_COUNT; i++) {
        screen_write(changelog_vers[i]);
        screen_write(":\n");
        screen_write(changelog_text[i]);
    }
}

static void cmd_ls(const char *arg)
{
    i32 dir = fs_cwd;
    if (arg && arg[0]) {
        dir = fs_lookup(arg);
        if (dir < 0) {
            screen_write_color("ls: no such directory\n", SCREEN_COLOR_LIGHT_RED);
            return;
        }
        if (!fs_entry_is_dir(dir)) {
            screen_write_color("ls: not a directory\n", SCREEN_COLOR_LIGHT_RED);
            return;
        }
    }
    int count = 0;
    for (i32 c = fs_entry_first_child(dir); c >= 0; c = fs_entry_next_sib(c)) {
        if (fs_entry_is_dir(c)) {
            screen_set_color(SCREEN_COLOR_LIGHT_BLUE);
            screen_write(fs_entry_name(c));
            screen_write("/  ");
        } else {
            screen_set_color(SCREEN_COLOR_WHITE);
            screen_write(fs_entry_name(c));
            screen_write("  ");
        }
        count++;
    }
    if (count == 0) screen_write("(empty)");
    screen_write("\n");
    screen_set_color(SCREEN_COLOR_WHITE);
}

static void cmd_cd(const char *arg)
{
    if (!arg || !arg[0]) {
        fs_cwd = fs_root();
        return;
    }
    i32 dir = fs_lookup(arg);
    if (dir < 0 || !fs_entry_is_dir(dir)) {
        screen_write_color("cd: no such directory\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    fs_cwd = dir;
}

static void cmd_cat(const char *arg)
{
    if (!arg || !arg[0]) {
        screen_write_color("cat: usage: cat <file>\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    i32 f = fs_lookup(arg);
    if (f < 0 || fs_entry_is_dir(f)) {
        screen_write_color("cat: no such file\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    u32 size = fs_entry_size(f);
    if (size > 0) {
        char *buf = (char *)kmalloc(size + 1);
        if (buf) {
            fs_read(f, buf, size);
            buf[size] = 0;
            screen_write(buf);
            if (size == 0 || buf[size - 1] != '\n') screen_write("\n");
            kfree(buf);
        }
    } else {
        screen_write("\n");
    }
}

static void cmd_echo(const char *rest)
{
    char tmp[CMD_LINE_MAX];
    char text[CMD_LINE_MAX];
    strncpy(tmp, rest, CMD_LINE_MAX - 1);
    tmp[CMD_LINE_MAX - 1] = 0;
    text[0] = 0;

    char *save = NULL;
    char *tok = strtok(tmp, &save);
    char *redir_file = NULL;

    while (tok) {
        if (strcmp(tok, ">") == 0) {
            char *fname = strtok(NULL, &save);
            if (fname) { redir_file = fname; break; }
        } else {
            if (text[0]) strcat(text, " ");
            strcat(text, tok);
        }
        tok = strtok(NULL, &save);
    }

    if (redir_file) {
        i32 f = fs_lookup(redir_file);
        if (f < 0) f = fs_create(fs_cwd, redir_file, 0);
        if (f < 0 || fs_entry_is_dir(f)) {
            screen_write_color("echo: cannot write to file\n", SCREEN_COLOR_LIGHT_RED);
            return;
        }
        if (fs_write(f, text, strlen(text)) != 0)
            screen_write_color("echo: write failed\n", SCREEN_COLOR_LIGHT_RED);
    } else {
        screen_write(text);
        screen_write("\n");
    }
}

static void cmd_touch(const char *arg)
{
    if (!arg || !arg[0]) {
        screen_write_color("touch: usage: touch <file>\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    i32 f = fs_lookup(arg);
    if (f >= 0) {
        if (fs_entry_is_dir(f)) {
            screen_write_color("touch: is a directory\n", SCREEN_COLOR_LIGHT_RED);
        }
        return;
    }
    if (fs_create(fs_cwd, arg, 0) < 0)
        screen_write_color("touch: cannot create\n", SCREEN_COLOR_LIGHT_RED);
}

static void cmd_mkdir(const char *arg)
{
    if (!arg || !arg[0]) {
        screen_write_color("mkdir: usage: mkdir <dir>\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    i32 f = fs_lookup(arg);
    if (f >= 0) {
        screen_write_color("mkdir: already exists\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    if (fs_create(fs_cwd, arg, 1) < 0)
        screen_write_color("mkdir: cannot create\n", SCREEN_COLOR_LIGHT_RED);
}

static void cmd_rm(const char *arg)
{
    if (!arg || !arg[0]) {
        screen_write_color("rm: usage: rm <path>\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    i32 f = fs_lookup(arg);
    if (f <= 0) {
        screen_write_color("rm: no such file\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    if (fs_entry_is_dir(f)) {
        if (fs_entry_first_child(f) >= 0) {
            screen_write_color("rm: directory not empty (remove contents first)\n", SCREEN_COLOR_LIGHT_RED);
            return;
        }
    }
    if (fs_delete(f) != 0)
        screen_write_color("rm: failed\n", SCREEN_COLOR_LIGHT_RED);
}

static void cmd_rename(const char *a, const char *b)
{
    if (!a || !b) {
        screen_write_color("rename: usage: rename <old> <new>\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    i32 f = fs_lookup(a);
    if (f < 0) {
        screen_write_color("rename: no such file\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    if (fs_rename(f, b) != 0)
        screen_write_color("rename: failed\n", SCREEN_COLOR_LIGHT_RED);
}

static void cmd_info(void)
{
    screen_write_color("== KripOSReborn system info ==\n", SCREEN_COLOR_LIGHT_CYAN);
    screen_write("Memory used by kernel heap: ");
    char buf[32];
    itoa(kmalloc_used(), buf, 10);
    screen_write(buf);
    screen_write(" bytes\n");
    screen_write("FS entries in use: ");
    itoa(fs_count_entries(), buf, 10);
    screen_write(buf);
    screen_write("/128\n");
    screen_write("Timer: ");
    itoa(timer_get_ticks(), buf, 10);
    screen_write(buf);
    screen_write(" ticks (~");
    itoa(timer_get_ticks() / 100, buf, 10);
    screen_write(buf);
    screen_write(" seconds)\n");
}

static void cmd_time(void)
{
    char buf[32];
    screen_write("Uptime: ");
    itoa(timer_get_ticks() / 100, buf, 10);
    screen_write(buf);
    screen_write(" seconds\n");
}

static void reboot_system(void)
{
    screen_write("Rebooting...\n");
    cpu_cli();
    /* keyboard controller reset */
    outb(0x64, 0xFE);
    for (;;) cpu_halt();
}

static void poweroff_system(void)
{
    screen_write("Powering off...\n");
    cpu_cli();
    /* QEMU ACPI shutdown ports */
    outw(0xB004, 0x2000);
    outw(0x604, 0x2000);
    outw(0x4004, 0x3400);
    for (;;) cpu_halt();
}

void shell_start(void)
{
    sys_load_config();
    for (;;) {
        print_prompt();
        int r = read_line();
        if (r != 0) continue;
        if (line_len == 0) continue;

        char *save = NULL;
        char *cmd = strtok(linebuf, &save);
        if (!cmd) continue;

        if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
            cmd_help(strtok(NULL, &save));
        } else if (strcmp(cmd, "changelog") == 0) {
            cmd_changelog(strtok(NULL, &save));
        } else if (strcmp(cmd, "clear") == 0) {
            screen_clear();
        } else if (strcmp(cmd, "ver") == 0) {
            screen_write(KERNEL_VERSION);
            screen_write(" (32-bit i386), codename ");
            screen_write_color(KERNEL_CODENAME, SCREEN_COLOR_LIGHT_MAGENTA);
            screen_write("\n");
        } else if (strcmp(cmd, "kripfetch") == 0 || strcmp(cmd, "fastfetch") == 0) {
            cmd_kripfetch();
        } else if (strcmp(cmd, "install") == 0) {
            install_run();
        } else if (strcmp(cmd, "settings") == 0) {
            settings_run();
        } else if (strcmp(cmd, "tech-games") == 0 || strcmp(cmd, "games") == 0) {
            games_run();
        } else if (strcmp(cmd, "basic") == 0) {
            basic_run(strtok(NULL, &save));
        } else if (strcmp(cmd, "bf") == 0) {
            bf_run(strtok(NULL, &save));
        } else if (strcmp(cmd, "dos") == 0 || strcmp(cmd, "run") == 0) {
            dos_run(linebuf + 4);
        } else if (strcmp(cmd, "ping") == 0) {
            cmd_ping(strtok(NULL, &save));
        } else if (strcmp(cmd, "ftp") == 0) {
            cmd_ftp(linebuf + 4);
        } else if (strcmp(cmd, "ftpserv") == 0) {
            cmd_ftpserv(linebuf + 8);
        } else if (strcmp(cmd, "uname") == 0) {
            screen_write(KERNEL_NAME);
            screen_write(" i386\n");
        } else if (strcmp(cmd, "whoami") == 0) {
            screen_write(sys_user);
            screen_write("\n");
        } else if (strcmp(cmd, "info") == 0) {
            cmd_info();
        } else if (strcmp(cmd, "time") == 0 || strcmp(cmd, "uptime") == 0) {
            cmd_time();
        } else if (strcmp(cmd, "ls") == 0) {
            cmd_ls(strtok(NULL, &save));
        } else if (strcmp(cmd, "cd") == 0) {
            cmd_cd(strtok(NULL, &save));
        } else if (strcmp(cmd, "pwd") == 0) {
            screen_write(cwd_string());
            screen_write("\n");
        } else if (strcmp(cmd, "cat") == 0) {
            cmd_cat(strtok(NULL, &save));
        } else if (strcmp(cmd, "touch") == 0) {
            cmd_touch(strtok(NULL, &save));
        } else if (strcmp(cmd, "mkdir") == 0) {
            cmd_mkdir(strtok(NULL, &save));
        } else if (strcmp(cmd, "rm") == 0 || strcmp(cmd, "del") == 0) {
            cmd_rm(strtok(NULL, &save));
        } else if (strcmp(cmd, "rename") == 0 || strcmp(cmd, "mv") == 0) {
            char *a = strtok(NULL, &save);
            char *b = strtok(NULL, &save);
            cmd_rename(a, b);
        } else if (strcmp(cmd, "echo") == 0) {
            cmd_echo(linebuf + 5);
        } else if (strcmp(cmd, "edit") == 0 || strcmp(cmd, "editor") == 0 || strcmp(cmd, "vim") == 0) {
            char *fname = strtok(NULL, &save);
            if (!fname) {
                screen_write_color("edit: usage: edit <file>\n", SCREEN_COLOR_LIGHT_RED);
            } else {
                i32 f = fs_lookup(fname);
                if (f < 0) f = fs_create(fs_cwd, fname, 0);
                if (f < 0) {
                    screen_write_color("edit: cannot create file\n", SCREEN_COLOR_LIGHT_RED);
                } else {
                    editor_run(fname);
                }
            }
        } else if (strcmp(cmd, "reboot") == 0) {
            reboot_system();
        } else if (strcmp(cmd, "poweroff") == 0 || strcmp(cmd, "shutdown") == 0) {
            poweroff_system();
        } else {
            screen_write_color("sh: unknown command '", SCREEN_COLOR_LIGHT_RED);
            screen_write_color(cmd, SCREEN_COLOR_LIGHT_RED);
            screen_write_color("'. Type 'help'.\n", SCREEN_COLOR_LIGHT_RED);
        }
    }
}
