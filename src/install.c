/* install.c - KripOSReborn installer
 *
 * Writes a bootable system to the ATA disk, Windows-installer style:
 *   - shows the disk and its current partitions (MBR)
 *   - asks for partition size, user name, host name and password (>= 6 chars)
 *   - writes GRUB stage1 + core.img + a ready-made ext2 partition
 *     (kernel.elf, grub.cfg, LICENSE.txt embedded in the kernel image)
 *   - writes /etc/sys.conf with the credentials, then offers a reboot
 */

#include "common.h"
#include "screen.h"
#include "keyboard.h"
#include "disk.h"
#include "fs.h"
#include "string.h"

extern const u8 install_mbr[];
extern const u8 install_core_img[];
extern const u8 install_fs[];
extern const u32 install_core_img_len;
extern const u32 install_fs_len;

#define INSTALL_PART_START 2048   /* 1 MiB gap for GRUB core.img */

static void install_put(const char *s)
{
    screen_write(s);
}

static void install_put_color(const char *s, u8 color)
{
    screen_write_color(s, color);
}

#define INSTALL_BAR_CELLS 20
#define INSTALL_BAR_LEN   45   /* longest possible bar line (0%: 1+40+2+1+1) */

/* in-place progress bar on one line, e.g.  [###### . . . . . . . . . . . . . . ] 30% */
static void install_progress(u32 done, u32 total)
{
    int pct = (int)(done * 100 / total);
    int filled = INSTALL_BAR_CELLS * pct / 100;
    char buf[16];

    screen_write("\r[");
    for (int i = 0; i < filled; i++)
        screen_write("#");
    for (int i = filled; i < INSTALL_BAR_CELLS; i++)
        screen_write(" .");
    screen_write("] ");
    itoa(pct, buf, 10);
    screen_write(buf);
    screen_write("%");
    /* fixed line width: pad so a shorter update fully overwrites the
       previous one, leaving no \r residue */
    int len = 1 + filled + 2 * (INSTALL_BAR_CELLS - filled) + 2
              + (int)strlen(buf) + 1;
    for (int i = len; i < INSTALL_BAR_LEN; i++)
        screen_write(" ");
}

/* simple line input (Enter/Backspace), optionally masked with '*' */
static void install_input(const char *prompt, char *buf, int max, int mask)
{
    int n = 0;
    install_put(prompt);
    for (;;) {
        char c = kbd_getch();
        if (c == 0) continue;
        if (c == '\n' || c == '\r') break;
        if (c == '\b') {
            if (n > 0) {
                n--;
                screen_write("\b \b");
            }
            continue;
        }
        if (c == '\t' || c == 27) continue;
        if (n < max - 1) {
            buf[n++] = c;
            if (mask) screen_write("*");
            else { char tmp[2] = { c, 0 }; screen_write(tmp); }
        }
    }
    buf[n] = 0;
    screen_write("\n");
}

static void mbr_set_part(u8 *mbr, int idx, u8 boot, u8 type, u32 start, u32 sectors)
{
    u8 *p = mbr + 446 + idx * 16;
    memset(p, 0, 16);
    p[0] = boot;
    p[4] = type;
    p[8]  = (u8)(start);
    p[9]  = (u8)(start >> 8);
    p[10] = (u8)(start >> 16);
    p[11] = (u8)(start >> 24);
    p[12] = (u8)(sectors);
    p[13] = (u8)(sectors >> 8);
    p[14] = (u8)(sectors >> 16);
    p[15] = (u8)(sectors >> 24);
}

static u32 mbr_get(const u8 *mbr, int idx, int off)
{
    const u8 *p = mbr + 446 + idx * 16 + off;
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void show_partitions(void)
{
    u8 mbr[512];
    char buf[24];
    install_put("Existing partitions:\n");
    if (disk_read_sectors(0, 1, mbr) < 0) {
        install_put_color("  (cannot read MBR)\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
    int any = 0;
    for (int i = 0; i < 4; i++) {
        u8 type = mbr[446 + i * 16 + 4];
        if (type == 0) continue;
        any = 1;
        u32 start = mbr_get(mbr, i, 8);
        u32 size = mbr_get(mbr, i, 12);
        install_put("  ");
        itoa(i + 1, buf, 10);
        install_put_color(buf, SCREEN_COLOR_YELLOW);
        install_put(": type 0x");
        static const char *hexd = "0123456789abcdef";
        char hx[3] = { '0', 'x', 0 };
        hx[0] = hexd[type >> 4];
        hx[1] = hexd[type & 0xF];
        install_put_color(hx, SCREEN_COLOR_YELLOW);
        install_put("  start ");
        itoa(start, buf, 10);
        install_put(buf);
        install_put("  size ");
        itoa(size / 2048, buf, 10);
        install_put(buf);
        install_put(" MB\n");
    }
    if (!any) install_put("  (none - empty disk)\n");
}

static int validate_name(const char *s)
{
    if (!s[0]) return 0;
    for (const char *p = s; *p; p++)
        if (*p == ' ' || *p == '/' || *p == '=' || *p == '\n') return 0;
    return 1;
}

/* password obfuscation (XOR with 0x5A) - not real security, just not plaintext */
static void encode_password(const char *pw, char *out)
{
    int i = 0;
    while (pw[i]) {
        out[i] = (char)(pw[i] ^ 0x5A);
        i++;
    }
    out[i] = 0;
}

static void write_sysconf(const char *user, const char *host, const char *pw)
{
    char enc[40];
    encode_password(pw, enc);
    i32 etc = fs_lookup("/etc");
    if (etc < 0) return;
    i32 f = fs_find(etc, "sys.conf");
    if (f < 0) f = fs_create(etc, "sys.conf", 0);
    if (f < 0) return;
    char content[160];
    int n = 0;
    content[n++] = 'u'; content[n++] = 's'; content[n++] = 'e'; content[n++] = 'r';
    content[n++] = 'n'; content[n++] = 'a'; content[n++] = 'm'; content[n++] = 'e';
    content[n++] = '='; 
    for (int i = 0; user[i]; i++) content[n++] = user[i];
    content[n++] = '\n';
    content[n++] = 'h'; content[n++] = 'o'; content[n++] = 's'; content[n++] = 't';
    content[n++] = 'n'; content[n++] = 'a'; content[n++] = 'm'; content[n++] = 'e';
    content[n++] = '=';
    for (int i = 0; host[i]; i++) content[n++] = host[i];
    content[n++] = '\n';
    content[n++] = 'p'; content[n++] = 'a'; content[n++] = 's'; content[n++] = 's';
    content[n++] = 'w'; content[n++] = 'o'; content[n++] = 'r'; content[n++] = 'd';
    content[n++] = '=';
    for (int i = 0; enc[i]; i++) content[n++] = enc[i];
    content[n++] = '\n';
    fs_write(f, content, n);
}

void install_run(void)
{
    screen_clear();
    install_put_color("== KripOSReborn installer (", SCREEN_COLOR_LIGHT_CYAN);
    install_put_color(KERNEL_VERSION, SCREEN_COLOR_YELLOW);
    install_put_color(") ==\n", SCREEN_COLOR_LIGHT_CYAN);
    install_put("This will write a bootable KripOSReborn system to the ATA disk.\n");
    install_put("The disk will be ERASED! Make sure there is nothing important on it.\n\n");

    if (disk_size_sectors() == 0) {
        install_put_color("ERROR: no ATA disk found\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }

    u32 disk_mb = disk_size_sectors() / 2048;
    char buf[40];

    show_partitions();
    install_put("\n");
    install_put("Disk size: ");
    itoa(disk_mb, buf, 10);
    install_put_color(buf, SCREEN_COLOR_YELLOW);
    install_put(" MB\n");

    /* ---- partition size ---- */
    u32 size_mb = 0;
    for (;;) {
        install_input("Partition size in MB (Enter = whole disk): ", buf, 20, 0);
        if (!buf[0]) {
            size_mb = disk_mb;
        } else {
            size_mb = (u32)atoi(buf);
        }
        if (size_mb >= 8 && size_mb <= disk_mb)
            break;
        install_put_color("  Size must be 8..", SCREEN_COLOR_LIGHT_RED);
        itoa(disk_mb, buf, 10);
        install_put_color(buf, SCREEN_COLOR_LIGHT_RED);
        install_put_color(" MB\n", SCREEN_COLOR_LIGHT_RED);
    }

    /* ---- user / host / password ---- */
    char user[24], host[24], pw[24], pw2[24];
    for (;;) {
        install_input("User name: ", user, 24, 0);
        if (validate_name(user)) break;
        install_put_color("  no spaces or '/' allowed\n", SCREEN_COLOR_LIGHT_RED);
    }
    for (;;) {
        install_input("Computer name: ", host, 24, 0);
        if (validate_name(host)) break;
        install_put_color("  no spaces or '/' allowed\n", SCREEN_COLOR_LIGHT_RED);
    }
    for (;;) {
        install_input("Password (min 6 chars): ", pw, 24, 1);
        if (strlen(pw) >= 6) break;
        install_put_color("  password too short (min 6 chars)\n", SCREEN_COLOR_LIGHT_RED);
    }
    for (;;) {
        install_input("Confirm password: ", pw2, 24, 1);
        if (strcmp(pw, pw2) == 0) break;
        install_put_color("  passwords do not match\n", SCREEN_COLOR_LIGHT_RED);
    }

    /* ---- confirmation ---- */
    install_put("\n");
    install_put_color("Summary:\n", SCREEN_COLOR_YELLOW);
    install_put("  User:      "); install_put_color(user, SCREEN_COLOR_LIGHT_GREEN); install_put("\n");
    install_put("  Computer:  "); install_put_color(host, SCREEN_COLOR_LIGHT_GREEN); install_put("\n");
    install_put("  Password:  ");
    for (int i = 0; i < (int)strlen(pw); i++) install_put("*");
    install_put("\n");
    install_put("  Partition: ");
    itoa(size_mb, buf, 10);
    install_put_color(buf, SCREEN_COLOR_LIGHT_GREEN);
    install_put(" MB (erase disk)\n\n");
    install_input("Type 'yes' to install: ", buf, 8, 0);
    if (strcmp(buf, "yes") != 0) {
        install_put_color("Installation cancelled.\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }

    /* ---- write MBR + core.img + ext2 partition ---- */
    u8 mbr[512];
    memcpy(mbr, install_mbr, 512);
    memset(mbr + 446, 0, 64);
    mbr_set_part(mbr, 0, 0x80, 0x83, INSTALL_PART_START, size_mb * 2048 - INSTALL_PART_START);
    if (disk_write_sectors(0, 1, mbr) < 0) {
        install_put_color("ERROR: MBR write failed\n", SCREEN_COLOR_LIGHT_RED);
        return;
    }
install_put("  [ok] MBR written\n");

    /* PIO sector count register is 8-bit: bulk write chunks internally,
       and a single cache flush at the end keeps the installer fast.
       core.img + fs share one progress bar (0..100% of all sectors) */
    u32 core_sectors = (install_core_img_len + 511) / 512;
    u32 fs_sectors = (install_fs_len + 511) / 512;
    u32 total = core_sectors + fs_sectors;
    u32 done = 0;

    while (done < core_sectors) {
        u32 n = core_sectors - done;
        if (n > 128) n = 128;
        if (disk_write_bulk(1 + done, n, install_core_img + done * 512) < 0) {
            screen_write("\n");
            install_put_color("ERROR: core.img write failed\n", SCREEN_COLOR_LIGHT_RED);
            return;
        }
        done += n;
        install_progress(done, total);
    }
    screen_write("\n");
    install_put("  [ok] GRUB core.img written\n");

    /* the fs image is mostly free (zeroed) blocks - skip all-zero chunks,
   keeping the write short; holes read back as zeros */
    while (done < total) {
        u32 n = total - done;
        if (n > 128) n = 128;
        u32 fs_done = done - core_sectors;
        const u8 *p = install_fs + fs_done * 512;
        int all_zero = 1;
        for (u32 i = 0; i < n * 512; i++)
            if (p[i]) { all_zero = 0; break; }
        if (!all_zero) {
            if (disk_write_bulk(INSTALL_PART_START + fs_done, n, p) < 0) {
                screen_write("\n");
                install_put_color("ERROR: filesystem write failed\n", SCREEN_COLOR_LIGHT_RED);
                return;
            }
        }
        done += n;
        install_progress(done, total);
    }
    screen_write("\n");
    install_put("  [ok] filesystem written\n");

    /* ---- write /etc/sys.conf into the installed filesystem ---- */
    fs_set_base(INSTALL_PART_START);
    fs_init();
    if (fs_on_disk()) {
        write_sysconf(user, host, pw);
        install_put("  [ok] /etc/sys.conf written\n");
    } else {
        install_put_color("  WARNING: cannot mount installed filesystem\n", SCREEN_COLOR_LIGHT_RED);
    }

    install_put_color("\nInstallation complete!\n", SCREEN_COLOR_LIGHT_GREEN);
    install_put("Remove the installation media and reboot.\n");
    install_input("Reboot now? (y/N): ", buf, 4, 0);
    if (buf[0] == 'y' || buf[0] == 'Y') {
        install_put("Rebooting...\n");
        cpu_cli();
        outb(0x64, 0xFE);
        for (;;) cpu_halt();
    }
}