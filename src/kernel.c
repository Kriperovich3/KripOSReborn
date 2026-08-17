/* KripOSReborn - kernel entry, hardware init, boot banner */

#include "common.h"
#include "screen.h"
#include "string.h"
#include "serial.h"
#include "gdt.h"
#include "idt.h"
#include "timer.h"
#include "keyboard.h"
#include "mouse.h"
#include "fs.h"
#include "logo.h"
#include "net.h"

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002
#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289

typedef struct {
    u32 tabsize;
    u32 strsize;
    u32 addr;
    u32 reserved;
} multiboot_aout_t;

typedef struct {
    u32 flags;
    u32 mem_lower;
    u32 mem_upper;
    u32 boot_device;
    u32 cmdline;
    u32 mods_count;
    u32 mods_addr;
    multiboot_aout_t aout;
    u32 mmap_length;
    u32 mmap_addr;
} multiboot_info_t;

/* multiboot2 info structure: u32 total_size, u32 reserved, then tags */
typedef struct {
    u32 type;
    u32 size;
} multiboot2_tag_t;

#define MB2_TAG_END        0
#define MB2_TAG_CMDLINE    1
#define MB2_TAG_MMAP       6
#define MB2_TAG_FRAMEBUFFER 8

#define MB2_MMAP_AVAILABLE 1

typedef struct {
    u64 addr;
    u64 len;
    u32 type2;
    u32 zero;
} __attribute__((packed)) multiboot2_mmap_entry_t;

/* multiboot2 framebuffer tag (type 8): common part only, color info follows */
typedef struct {
    u32 type;
    u32 size;
    u64 framebuffer_addr;
    u32 framebuffer_pitch;
    u32 framebuffer_width;
    u32 framebuffer_height;
    u8  framebuffer_bpp;
    u8  framebuffer_type;   /* 0 indexed, 1 RGB, 2 EGA text */
    u8  reserved;
    u8  color_info[6];      /* RGB: red/green/blue field positions + sizes */
} __attribute__((packed)) multiboot2_framebuffer_tag_t;

/* parse the multiboot2 info structure: initialize the framebuffer console
   if GRUB provided one (type 1 = RGB linear framebuffer) */
static void mb2_setup_video(u32 mbi_addr)
{
    multiboot2_tag_t *tag = (multiboot2_tag_t *)(mbi_addr + 8);
    u32 total = *(u32 *)mbi_addr;

    while ((u32)tag < mbi_addr + total) {
        if (tag->type == MB2_TAG_END) break;
        if (tag->type == MB2_TAG_FRAMEBUFFER) {
            multiboot2_framebuffer_tag_t *fb = (multiboot2_framebuffer_tag_t *)tag;
            if (fb->framebuffer_type == 1) {
                u8 red_pos = 16, green_pos = 8, blue_pos = 0;
                if (fb->framebuffer_bpp == 24) {
                    red_pos = 8;
                }
                screen_fb_init((u32)fb->framebuffer_addr,
                               fb->framebuffer_pitch,
                               fb->framebuffer_width,
                               fb->framebuffer_height,
                               fb->framebuffer_bpp,
                               red_pos, green_pos, blue_pos);
                /* default console: fullscreen (settings can pick 640x480,
                   1280x720 or 1920x1080) */
                screen_set_resolution(0, 0);
            }
            /* type 2 (EGA text): nothing to do, VGA text is already up */
        }
        tag = (multiboot2_tag_t *)((u8 *)tag + ((tag->size + 7) & ~7u));
    }
}

static u32 mb2_total_memory(u32 mbi_addr)
{
    multiboot2_tag_t *tag = (multiboot2_tag_t *)(mbi_addr + 8);
    u32 total = *(u32 *)mbi_addr;
    u64 sum = 0;

    while ((u32)tag < mbi_addr + total) {
        if (tag->type == MB2_TAG_END) break;
        if (tag->type == MB2_TAG_MMAP) {
            u8 *p = (u8 *)tag + 16;   /* skip type,size,entry_size,entry_version */
            u32 entry_size = *(u32 *)((u8 *)tag + 8);
            u32 entries = (tag->size - 16) / entry_size;
            for (u32 i = 0; i < entries; i++) {
                multiboot2_mmap_entry_t *e = (multiboot2_mmap_entry_t *)p;
                if (e->type2 == MB2_MMAP_AVAILABLE) sum += e->len;
                p += entry_size;
            }
        }
        tag = (multiboot2_tag_t *)((u8 *)tag + ((tag->size + 7) & ~7u));
    }
    return (u32)(sum / 1024);
}

void install_run(void);
void shell_start(void);

/* return the multiboot2 boot command line, or "" if none (tag type 1) */
static const char *mb2_cmdline(u32 mbi_addr)
{
    multiboot2_tag_t *tag = (multiboot2_tag_t *)(mbi_addr + 8);
    u32 total = *(u32 *)mbi_addr;

    while ((u32)tag < mbi_addr + total) {
        if (tag->type == MB2_TAG_END) break;
        if (tag->type == MB2_TAG_CMDLINE)
            return (const char *)((u8 *)tag + 8);
        tag = (multiboot2_tag_t *)((u8 *)tag + ((tag->size + 7) & ~7u));
    }
    return "";
}

/* does s contain needle? (no strstr in the minimal string.c) */
static int str_contains(const char *s, const char *needle)
{
    for (; *s; s++) {
        const char *a = s, *b = needle;
        while (*b && *a == *b) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}

void kmain(u32 magic, u32 mbi_addr)
{
    serial_init();

    /* initialize all subsystems */
    screen_init();
    gdt_init();
    idt_init();
    timer_init();
    keyboard_init();
    mouse_init();
    fs_init();

    /* set up the display: GRUB (multiboot2) may provide a framebuffer */
    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC)
        mb2_setup_video(mbi_addr);

    /* seed the demo structure only for the RAM filesystem;
       on a real ext2 disk everything comes from the disk itself */
    if (!fs_on_disk()) {
    /* seed the filesystem with a demo structure */
    i32 home = fs_create(fs_root(), "home", 1);
    i32 kripo = fs_create(home, "kripos", 1);
    i32 sys = fs_create(fs_root(), "system", 1);
    fs_create(sys, "config", 1);
    i32 readme = fs_create(kripo, "readme.txt", 0);
    fs_write(readme, "Welcome to KripOSReborn!\n"
                     "This is a 32-bit OS with:\n"
                     " - shell with commands\n"
                     " - RAM filesystem\n"
                     " - vim-like editor (edit <file>)\n"
                     "Type 'help' to see all commands.\n",
                     strlen("Welcome to KripOSReborn!\n"
                     "This is a 32-bit OS with:\n"
                     " - shell with commands\n"
                     " - RAM filesystem\n"
                     " - vim-like editor (edit <file>)\n"
                     "Type 'help' to see all commands.\n"));
    i32 todo = fs_create(kripo, "todo.txt", 0);
    fs_write(todo, "make KripOSReborn even cooler\n"
                   "add a desktop environment\n"
                   "invent time travel\n",
                   strlen("make KripOSReborn even cooler\n"
                   "add a desktop environment\n"
                   "invent time travel\n"));
    fs_create(home, "docs", 1);
    }
    fs_cwd = 0;
    if (fs_on_disk()) {
        i32 start = fs_lookup("/home/kripos");
        if (start >= 0) fs_cwd = start;
    }

    u8 x, y;
    screen_get_cursor(&x, &y);

    /* boot logo from logo.txt (or built-in fallback) */
    screen_set_color(SCREEN_COLOR_LIGHT_MAGENTA);
#if KRIPOS_LOGO
    screen_write(KRIPOS_LOGO_TEXT);
#else
        screen_write(" ____  __             __      ____                __          \n");
        screen_write("/ __ \\/ /_  ____ ___ / /__   / __ \\__  ______ ___ / /__ __  __ \n");
        screen_write("/ /_/ / __ \\/ __ `__ \\/ _ \\ / /_/ / / / / __ `__ \\/ _ `/ / / /\n");
        screen_write("\\____/\\__/\\/ / / / / /  __/ \\____/_/ /_/ / / / / / /_/ \\/_/ / /\n");
        screen_write("          /_/ /_/ /_/\\___/             /_/ /_/ /_/\\__,_/\\__,  / \n");
        screen_write("                                                      /____/  \n");
#endif
    screen_set_color(SCREEN_COLOR_WHITE);

    /* color strip: full width, one run of cells per VGA color (0xDB = block) */
    u8 sw, sh;
    screen_get_size(&sw, &sh);
    int per = sw / 16;
    for (int c = 0; c < 16; c++) {
        screen_set_color((u8)c);
        int n = per;
        if (c == 15) n += sw % 16;
        for (int i = 0; i < n; i++) screen_putchar(0xDB);
    }
    screen_set_color(SCREEN_COLOR_WHITE);
    screen_write("\n");

    if (magic != MULTIBOOT_BOOTLOADER_MAGIC && magic != MULTIBOOT2_BOOTLOADER_MAGIC) {
        screen_write_color("WARNING: not booted by a Multiboot loader!\n", SCREEN_COLOR_YELLOW);
    } else if (magic == MULTIBOOT_BOOTLOADER_MAGIC) {
        multiboot_info_t *mbi = (multiboot_info_t *)mbi_addr;
        if (mbi && (mbi->flags & (1 << 0))) {
            char buf[32];
            screen_write("Memory: ");
            itoa(mbi->mem_lower + mbi->mem_upper, buf, 10);
            screen_write(buf);
            screen_write(" KB total\n");
        }
    } else {
        char buf[32];
        screen_write("Memory: ");
        itoa(mb2_total_memory(mbi_addr), buf, 10);
        screen_write(buf);
        screen_write(" KB total\n");
    }

    screen_write(KERNEL_VERSION);
    screen_write(" | 32-bit i386 | kernel heap 1 MB | ");
    if (fs_on_disk()) {
        screen_write_color("ext2 filesystem (persistent)", SCREEN_COLOR_GREEN);
    } else {
        screen_write_color("RAM filesystem", SCREEN_COLOR_YELLOW);
    }
    if (net_init()) {
        screen_write(" | ");
        screen_write_color("network up", SCREEN_COLOR_GREEN);
        char mac[24];
        net_get_mac(mac);
        screen_write(" (");
        screen_write(mac);
        screen_write(", " NET_IP_TEXT ")");
    }
    screen_write(" | vim-editor\n");
    screen_write("\n");

    /* enable interrupts and go to shell */
    cpu_sti();

    /* "install" on the command line (GRUB "Installer" menu entry):
       run the installer directly instead of dropping to the shell */
    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC &&
        str_contains(mb2_cmdline(mbi_addr), "install")) {
        install_run();
        for (;;) cpu_halt();
    }

    shell_start();

    for (;;) cpu_halt();
}
