#ifndef DISK_H
#define DISK_H

#include "common.h"

#define SECTOR_SIZE 512

int  disk_init(void);                    /* returns 1 if a disk is present */
int  disk_read_sectors(u32 lba, u32 count, void *buf);
int  disk_write_sectors(u32 lba, u32 count, const void *buf);
int  disk_write_bulk(u32 lba, u32 count, const void *buf); /* one flush at end */
u32  disk_size_sectors(void);

#endif
