/* KripOSReborn - ATA (PATA) driver, PIO mode, LBA28, primary channel 0x1F0 */

#include "common.h"
#include "disk.h"

#define ATA_DATA     0x1F0
#define ATA_ERR      0x1F1
#define ATA_SECCOUNT 0x1F2
#define ATA_LBA_LO   0x1F3
#define ATA_LBA_MID  0x1F4
#define ATA_LBA_HI   0x1F5
#define ATA_DRIVE    0x1F6
#define ATA_CMD      0x1F7
#define ATA_STATUS   0x1F7

#define ATA_CMD_READ       0x20
#define ATA_CMD_WRITE      0x30
#define ATA_CMD_IDENTIFY   0xEC

static u32 disk_sectors = 0;

static int ata_wait_bsy(void)
{
    /* generous timeout: cache flush (0xE7) can take a while under
       writethrough (real fsync to the host file) */
    for (volatile u32 i = 0; i < 50000000; i++) {
        if (!(inb(ATA_STATUS) & 0x80))
            return 0;
    }
    return -1;   /* timeout */
}

static int ata_wait_drq(void)
{
    for (int i = 0; i < 100000; i++) {
        u8 st = inb(ATA_STATUS);
        if (st & 0x01) return -1;      /* error */
        if (st & 0x08) return 0;       /* DRQ ready */
    }
    return -1;
}

static int ata_pio_read(u32 lba, u32 count, void *buf)
{
    if (lba + count > disk_sectors) return -1;
    if (ata_wait_bsy() < 0) return -1;

    outb(ATA_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    outb(ATA_SECCOUNT, (u8)count);
    outb(ATA_LBA_LO, (u8)(lba & 0xFF));
    outb(ATA_LBA_MID, (u8)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HI, (u8)((lba >> 16) & 0xFF));
    outb(ATA_CMD, ATA_CMD_READ);

    u16 *p = (u16 *)buf;
    for (u32 s = 0; s < count; s++) {
        if (ata_wait_bsy() < 0) return -1;
        if (ata_wait_drq() < 0) return -1;
        for (int i = 0; i < 256; i++)
            p[s * 256 + i] = inw(ATA_DATA);
    }
    return 0;
}

static int ata_pio_write(u32 lba, u32 count, const void *buf)
{
    if (lba + count > disk_sectors) return -1;
    if (ata_wait_bsy() < 0) return -1;

    outb(ATA_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    outb(ATA_SECCOUNT, (u8)count);
    outb(ATA_LBA_LO, (u8)(lba & 0xFF));
    outb(ATA_LBA_MID, (u8)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HI, (u8)((lba >> 16) & 0xFF));
    outb(ATA_CMD, ATA_CMD_WRITE);

    const u16 *p = (const u16 *)buf;
    for (u32 s = 0; s < count; s++) {
        if (ata_wait_bsy() < 0) return -1;
        if (ata_wait_drq() < 0) return -1;
        for (int i = 0; i < 256; i++)
            outw(ATA_DATA, p[s * 256 + i]);
        io_wait();
    }
    if (ata_wait_bsy() < 0) return -1;
    outb(ATA_CMD, 0xE7);   /* cache flush: guarantee data hits the host file */
    return ata_wait_bsy();
}

int disk_init(void)
{
    /* probe the disk by sending IDENTIFY and checking the response */
    if (ata_wait_bsy() < 0) return 0;

    outb(ATA_DRIVE, 0xE0);
    outb(ATA_SECCOUNT, 0);
    outb(ATA_LBA_LO, 0);
    outb(ATA_LBA_MID, 0);
    outb(ATA_LBA_HI, 0);
    outb(ATA_CMD, ATA_CMD_IDENTIFY);

    /* no disk: status stays 0xFF forever */
    for (int i = 0; i < 100; i++) {
        u8 st = inb(ATA_STATUS);
        if (st == 0xFF) continue;
        if (st & 0x01) return 0;      /* error: no device */
        if (st & 0x40) break;         /* DRDY */
    }

    if (ata_wait_bsy() < 0) return 0;
    if (ata_wait_drq() < 0) return 0;

    u16 id[256];
    for (int i = 0; i < 256; i++)
        id[i] = inw(ATA_DATA);

    /* word 60-61 = number of LBA28 sectors */
    disk_sectors = ((u32)id[61] << 16) | id[60];
    if (disk_sectors == 0) return 0;
    return 1;
}

int disk_read_sectors(u32 lba, u32 count, void *buf)
{
    return ata_pio_read(lba, count, buf);
}

int disk_write_sectors(u32 lba, u32 count, const void *buf)
{
    return ata_pio_write(lba, count, buf);
}

/* bulk write: chunked internally (PIO sector count is 8-bit), ONE cache
   flush at the end - much faster than many disk_write_sectors calls,
   each of which flushes and re-waits the device */
int disk_write_bulk(u32 lba, u32 count, const void *buf)
{
    if (lba + count > disk_sectors) return -1;
    if (ata_wait_bsy() < 0) return -1;

    const u8 *p = (const u8 *)buf;
    u32 done = 0;
    while (done < count) {
        u32 n = count - done;
        if (n > 128) n = 128;

        outb(ATA_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
        outb(ATA_SECCOUNT, (u8)n);
        outb(ATA_LBA_LO, (u8)(lba & 0xFF));
        outb(ATA_LBA_MID, (u8)((lba >> 8) & 0xFF));
        outb(ATA_LBA_HI, (u8)((lba >> 16) & 0xFF));
        outb(ATA_CMD, ATA_CMD_WRITE);

        const u16 *w = (const u16 *)p;
        for (u32 s = 0; s < n; s++) {
            if (ata_wait_bsy() < 0) return -1;
            if (ata_wait_drq() < 0) return -1;
            for (int i = 0; i < 256; i++)
                outw(ATA_DATA, w[s * 256 + i]);
            io_wait();
        }
        if (ata_wait_bsy() < 0) return -1;   /* device idle before next chunk */
        p += n * 512;
        lba += n;
        done += n;
    }
    if (ata_wait_bsy() < 0) return -1;
    outb(ATA_CMD, 0xE7);   /* cache flush: guarantee data hits the host file */
    return ata_wait_bsy();
}

u32 disk_size_sectors(void)
{
    return disk_sectors;
}
