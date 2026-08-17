/* KripOSReborn - ext2 filesystem over the ATA disk.
 * Implements the fs.h API against a real ext2 partition so that all
 * changes persist on the disk across reboots (usable from a flash drive
 * formatted with `mkfs.ext2`).
 *
 * Supported: block sizes 1024/2048/4096, dynamic inode size (128/256),
 * direct + single-indirect blocks (files up to ~4 MB), filetype dir
 * entries, multi-group disks (allocator scans groups).
 */

#include "common.h"
#include "fs.h"
#include "disk.h"
#include "string.h"
#include "serial.h"

/* ---- superblock fields (offsets) ---- */
#define SB_INODES_COUNT      0
#define SB_BLOCKS_COUNT      4
#define SB_FREE_BLOCKS       12
#define SB_FREE_INODES       16
#define SB_FIRST_DATA_BLOCK  20
#define SB_LOG_BLOCK_SIZE    24
#define SB_BLOCKS_PER_GROUP  32
#define SB_INODES_PER_GROUP  40
#define SB_MAGIC             56
#define SB_FIRST_INO         84
#define SB_INODE_SIZE        88
#define SB_FEATURE_INCOMPAT  96
#define SB_FEATURE_RO_COMPAT 100

#define EXT2_MAGIC           0xEF53
#define EXT2_FEATURE_INCOMPAT_FILETYPE 0x0002
#define EXT2_FEATURE_RO_COMPAT_SPARSE  0x0001
#define EXT2_FEATURE_RO_COMPAT_LARGE   0x0002

/* ---- group descriptor ---- */
#define GD_BLOCK_BITMAP 0
#define GD_INODE_BITMAP 4
#define GD_INODE_TABLE  8
#define GD_FREE_BLOCKS  12
#define GD_FREE_INODES  14
#define GD_USED_DIRS    16

/* ---- inode fields ---- */
#define IN_MODE    0
#define IN_SIZE    4
#define IN_LINKS   26
#define IN_BLOCKS  28
#define IN_BLOCK   40

#define MODE_FILE  0x8000
#define MODE_DIR   0x4000

/* ---- directory entry ---- */
#define DE_INODE    0
#define DE_RECLEN   4
#define DE_NAMELEN  6
#define DE_TYPE     7

#define DT_FILE 1
#define DT_DIR  2

#define EXT2_FIRST_INO 11   /* first usable inode (unless sb says otherwise) */
#define ROOT_INO       2
#define MAX_DEPTH      32

static int   e_ok = 0;
static u32   e_bs = 1024;
static u32   e_bpg, e_ipg, e_first_ino, e_inode_size, e_groups, e_total_blocks;
static u8   *e_gd = NULL;             /* group descriptors (heap) */
static u8   *e_scratch = NULL;        /* one-block scratch buffer */
static u8   *e_sb = NULL;             /* superblock (kept intact for sb_save) */
static u32   e_base = 0;              /* filesystem start (LBA), for partitions */

void ext2_set_base(u32 lba)
{
    e_base = lba;
}

/* ---- low level helpers ---- */

static u16 r16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u32 r32(const u8 *p) { return (u32)(p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24)); }
static void w16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void w32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static int rd_block(u32 blk, void *buf)
{
    return disk_read_sectors(e_base + blk * (e_bs / 512), e_bs / 512, buf);
}

static int wr_block(u32 blk, const void *buf)
{
    return disk_write_sectors(e_base + blk * (e_bs / 512), e_bs / 512, buf);
}

static u32 sb_get(u32 off) { return r32(e_sb + off); }
static void sb_set(u32 off, u32 v) { w32(e_sb + off, v); }

static u32 group_of_blk(u32 blk) { return blk / e_bpg; }
static u32 group_of_ino(u32 ino) { return (ino - 1) / e_ipg; }

static u8 *gd_entry(u32 g)
{
    return e_gd + g * 32;
}

static void gd_save(u32 g)
{
    /* reload the GD table from disk, patch entry g, write it back */
    u32 first_blk = e_bs == 1024 ? 2 : 1;
    u32 blocks = (e_groups * 32 + e_bs - 1) / e_bs;
    u32 total = e_groups * 32;
    u8 *tmp = (u8 *)kmalloc(blocks * e_bs);
    if (!tmp) return;
    for (u32 i = 0; i < blocks; i++) {
        rd_block(first_blk + i, e_scratch);
        u32 n = total - i * e_bs;
        if (n > e_bs) n = e_bs;
        memcpy(tmp + i * e_bs, e_scratch, n);
    }
    memcpy(tmp + g * 32, gd_entry(g), 32);
    for (u32 i = 0; i < blocks; i++)
        wr_block(first_blk + i, tmp + i * e_bs);
    kfree(tmp);
}

static void sb_save(void)
{
    disk_write_sectors(e_base + 2, 2, e_sb);
}

/* ---- inode I/O ---- */

static u32 inode_block(u32 ino, u32 *off)
{
    u32 g = group_of_ino(ino);
    u32 table = r32(gd_entry(g) + GD_INODE_TABLE);
    u32 idx = ino - 1 - g * e_ipg;
    *off = (idx * e_inode_size) % e_bs;
    return table + (idx * e_inode_size) / e_bs;
}

static int inode_load(u32 ino, u8 *out)
{
    u32 off;
    u32 blk = inode_block(ino, &off);
    if (rd_block(blk, e_scratch) < 0) return -1;
    memcpy(out, e_scratch + off, e_inode_size);
    return 0;
}

static int inode_save(u32 ino, const u8 *in)
{
    u32 off;
    u32 blk = inode_block(ino, &off);
    if (rd_block(blk, e_scratch) < 0) return -1;
    memcpy(e_scratch + off, in, e_inode_size);
    return wr_block(blk, e_scratch);
}

/* ---- bitmaps ---- */

static int bitmap_set(u32 group, u32 gd_off, u32 idx, int set)
{
    u32 blk = r32(gd_entry(group) + gd_off);
    if (rd_block(blk, e_scratch) < 0) return -1;
    u32 byte = idx / 8, bit = idx % 8;
    if (set) e_scratch[byte] |= (1 << bit);
    else     e_scratch[byte] &= ~(1 << bit);
    return wr_block(blk, e_scratch);
}

static int bitmap_alloc(u32 gd_off, u32 max_idx, u32 *out)
{
    for (u32 g = 0; g < e_groups; g++) {
        u32 blk = r32(gd_entry(g) + gd_off);
        if (rd_block(blk, e_scratch) < 0) continue;
        for (u32 i = 0; i < max_idx; i++) {
            if (!(e_scratch[i / 8] & (1 << (i % 8)))) {
                e_scratch[i / 8] |= (1 << (i % 8));
                if (wr_block(blk, e_scratch) < 0) return -1;
                *out = g * max_idx + i;
                return (int)g;
            }
        }
    }
    return -1;
}

static u32 alloc_inode(void)
{
    u32 ino;
    int g = bitmap_alloc(GD_INODE_BITMAP, e_ipg, &ino);
    if (g < 0) return 0;
    u32 ino_num = ino + 1;
    w16(gd_entry(g) + GD_FREE_INODES, r16(gd_entry(g) + GD_FREE_INODES) - 1);
    sb_set(SB_FREE_INODES, sb_get(SB_FREE_INODES) - 1);
    sb_save();
    gd_save(g);
    return ino_num;
}

static void free_inode(u32 ino)
{
    u32 g = group_of_ino(ino);
    u32 idx = ino - 1 - g * e_ipg;
    if (bitmap_set(g, GD_INODE_BITMAP, idx, 0) < 0) return;
    w16(gd_entry(g) + GD_FREE_INODES, r16(gd_entry(g) + GD_FREE_INODES) + 1);
    sb_set(SB_FREE_INODES, sb_get(SB_FREE_INODES) + 1);
    sb_save();
    gd_save(g);
}

static u32 alloc_block(void)
{
    u32 blk;
    int g = bitmap_alloc(GD_BLOCK_BITMAP, e_bpg, &blk);
    if (g < 0) return 0;
    w16(gd_entry(g) + GD_FREE_BLOCKS, r16(gd_entry(g) + GD_FREE_BLOCKS) - 1);
    sb_set(SB_FREE_BLOCKS, sb_get(SB_FREE_BLOCKS) - 1);
    sb_save();
    gd_save(g);
    return blk;
}

static void free_block(u32 blk)
{
    u32 g = group_of_blk(blk);
    u32 idx = blk % e_bpg;
    if (bitmap_set(g, GD_BLOCK_BITMAP, idx, 0) < 0) return;
    w16(gd_entry(g) + GD_FREE_BLOCKS, r16(gd_entry(g) + GD_FREE_BLOCKS) + 1);
    sb_set(SB_FREE_BLOCKS, sb_get(SB_FREE_BLOCKS) + 1);
    sb_save();
    gd_save(g);
}

/* free every data block of an inode (incl. the indirect block) */
static void inode_free_blocks(const u8 *inode)
{
    u32 ind_entries = e_bs / 4;
    for (u32 i = 0; i < 12; i++) {
        u32 b = r32(inode + IN_BLOCK + i * 4);
        if (b) free_block(b);
    }
    u32 ib = r32(inode + IN_BLOCK + 12 * 4);
    if (ib) {
        rd_block(ib, e_scratch);
        for (u32 i = 0; i < ind_entries; i++) {
            u32 b = r32(e_scratch + i * 4);
            if (b) free_block(b);
        }
        free_block(ib);
    }
}

/* ---- file content ---- */

static int file_read_at(const u8 *inode, u32 off, char *out, u32 size)
{
    u32 end = off + size;
    u32 pos = off;
    u32 written = 0;
    u32 ind_entries = e_bs / 4;
    u32 scratch2[1024];   /* 4K stack buffer for the indirect block */

    while (pos < end) {
        u32 idx = pos / e_bs;
        u32 b = 0;
        if (idx < 12) {
            b = r32(inode + IN_BLOCK + idx * 4);
        } else if (idx < 12 + ind_entries) {
            u32 ib = r32(inode + IN_BLOCK + 12 * 4);
            if (ib) {
                rd_block(ib, (u8 *)scratch2);
                b = scratch2[idx - 12];
            }
        }
        if (!b) {
            /* sparse hole: zero fill */
            u32 cnt = end - pos;
            if (cnt > e_bs - (pos % e_bs)) cnt = e_bs - (pos % e_bs);
            memset(out + written, 0, cnt);
            written += cnt;
            pos += cnt;
            continue;
        }
        rd_block(b, e_scratch);
        u32 src = pos % e_bs;
        u32 cnt = end - pos;
        if (cnt > e_bs - src) cnt = e_bs - src;
        memcpy(out + written, e_scratch + src, cnt);
        written += cnt;
        pos += cnt;
    }
    return (int)written;
}

/* ensure the file has a block for file-block index idx (inode modified) */
static u32 file_ensure_block(u8 *inode, u32 idx)
{
    u32 ind_entries = e_bs / 4;

    if (idx < 12) {
        u32 b = r32(inode + IN_BLOCK + idx * 4);
        if (b) return b;
        b = alloc_block();
        if (!b) return 0;
        w32(inode + IN_BLOCK + idx * 4, b);
        return b;
    }
    if (idx < 12 + ind_entries) {
        u32 ib = r32(inode + IN_BLOCK + 12 * 4);
        if (!ib) {
            ib = alloc_block();
            if (!ib) return 0;
            w32(inode + IN_BLOCK + 12 * 4, ib);
            u8 *tmp = (u8 *)kmalloc(e_bs);
            if (tmp) {
                memset(tmp, 0, e_bs);
                wr_block(ib, tmp);
                kfree(tmp);
            }
        }
        rd_block(ib, e_scratch);
        u32 b = r32(e_scratch + (idx - 12) * 4);
        if (!b) {
            b = alloc_block();
            if (!b) return 0;
            w32(e_scratch + (idx - 12) * 4, b);
            wr_block(ib, e_scratch);
        }
        return b;
    }
    return 0;
}

/* truncate file to exactly `size` bytes: free blocks beyond, update inode */
static void file_truncate(u8 *inode, u32 size)
{
    u32 ind_entries = e_bs / 4;
    u32 need = (size + e_bs - 1) / e_bs;

    for (u32 idx = need; idx < 12; idx++) {
        u32 b = r32(inode + IN_BLOCK + idx * 4);
        if (b) { free_block(b); w32(inode + IN_BLOCK + idx * 4, 0); }
    }

    u32 ib = r32(inode + IN_BLOCK + 12 * 4);
    if (ib) {
        rd_block(ib, e_scratch);
        u32 from = need > 12 ? need - 12 : 0;
        for (u32 idx = from; idx < ind_entries; idx++) {
            u32 b = r32(e_scratch + idx * 4);
            if (b) { free_block(b); w32(e_scratch + idx * 4, 0); }
        }
        if (need <= 12) {
            free_block(ib);
            w32(inode + IN_BLOCK + 12 * 4, 0);
        } else {
            wr_block(ib, e_scratch);
        }
    }
}

/* ---- directory operations ---- */

/* add an entry to dir inode (name already validated, unique) */
static int dir_add(u32 dir_ino, const char *name, u32 ino, u8 type)
{
    u8 inode[256];
    if (inode_load(dir_ino, inode) < 0) return -1;

    u32 size = r32(inode + IN_SIZE);
    u32 nblk = (size + e_bs - 1) / e_bs;
    if (nblk > 12) return -1;

    u32 need = 8 + strlen(name);
    need = (need + 3) & ~3;

    for (u32 bi = 0; bi <= nblk; bi++) {
        if (bi >= 12) return -1;
        u32 b = 0;
        if (bi < nblk)
            b = r32(inode + IN_BLOCK + bi * 4);
        if (!b) {
            b = alloc_block();
            if (!b) return -1;
            w32(inode + IN_BLOCK + bi * 4, b);
            memset(e_scratch, 0, e_bs);
            wr_block(b, e_scratch);
            nblk = bi + 1;
            size = nblk * e_bs;
        }
        rd_block(b, e_scratch);
        u32 off = 0;
        while (off + 8 <= e_bs) {
            u8 *de = e_scratch + off;
            u16 reclen = r16(de + DE_RECLEN);
            if (reclen == 0) break;
            if (r32(de + DE_INODE) == 0 && reclen >= need) {
                /* free slot */
                w32(de + DE_INODE, ino);
                w16(de + DE_RECLEN, reclen);
                de[DE_NAMELEN] = (u8)strlen(name);
                de[DE_TYPE] = type;
                memcpy(de + 8, name, strlen(name));
                wr_block(b, e_scratch);
                w32(inode + IN_SIZE, size);
                inode_save(dir_ino, inode);
                return 0;
            }
            /* can we split this entry? */
            u32 hdr = 8 + de[DE_NAMELEN];
            hdr = (hdr + 3) & ~3;
            if (reclen >= hdr + need && r32(de + DE_INODE) != 0) {
                u16 orig = reclen;
                u16 new_ = (u16)hdr;
                w16(de + DE_RECLEN, new_);
                u8 *nxt = de + new_;
                w32(nxt + DE_INODE, ino);
                w16(nxt + DE_RECLEN, (u16)(orig - new_));
                nxt[DE_NAMELEN] = (u8)strlen(name);
                nxt[DE_TYPE] = type;
                memcpy(nxt + 8, name, strlen(name));
                wr_block(b, e_scratch);
                w32(inode + IN_SIZE, size);
                inode_save(dir_ino, inode);
                return 0;
            }
            if (reclen < 8) break;
            off += reclen;
        }
    }
    return -1;
}

/* remove entry by name (absorb into the previous entry / mark free) */
static int dir_remove(u32 dir_ino, const char *name)
{
    u8 inode[256];
    if (inode_load(dir_ino, inode) < 0) return -1;

    u32 size = r32(inode + IN_SIZE);
    u32 nblk = (size + e_bs - 1) / e_bs;
    for (u32 bi = 0; bi < nblk && bi < 12; bi++) {
        u32 b = r32(inode + IN_BLOCK + bi * 4);
        if (!b) continue;
        rd_block(b, e_scratch);
        u32 off = 0;
        u32 prev_off = 0;
        while (off + 8 <= e_bs) {
            u8 *de = e_scratch + off;
            u16 reclen = r16(de + DE_RECLEN);
            if (reclen < 8) break;
            u32 ino = r32(de + DE_INODE);
            if (ino) {
                u8 nl = de[DE_NAMELEN];
                if (nl == strlen(name) && memcmp(de + 8, name, nl) == 0) {
                    /* merge with the following entries */
                    u32 next_off = off + reclen;
                    u32 absorbed = reclen;
                    while (next_off + 8 <= e_bs) {
                        u8 *nxt = e_scratch + next_off;
                        u16 nr = r16(nxt + DE_RECLEN);
                        if (nr < 8) break;
                        absorbed += nr;
                        next_off += nr;
                    }
                    if (prev_off == off) {
                        /* first entry in the block: mark free */
                        w32(de + DE_INODE, 0);
                        if (next_off + 8 <= e_bs) {
                            u8 *nxt = e_scratch + next_off;
                            u16 nr = r16(nxt + DE_RECLEN);
                            if (nr >= 8)
                                w16(de + DE_RECLEN, (u16)(reclen + nr));
                        }
                    } else {
                        u8 *pde = e_scratch + prev_off;
                        w16(pde + DE_RECLEN, (u16)(r16(pde + DE_RECLEN) + absorbed));
                    }
                    wr_block(b, e_scratch);
                    return 0;
                }
            }
            prev_off = off;
            off += reclen;
        }
    }
    return -1;
}

/* ---- the in-memory tree (rebuilt from disk at mount) ---- */

static fs_entry_t entries[FS_MAX_ENTRIES];
static int used = 0;

static i32 e_alloc(void)
{
    if (used >= FS_MAX_ENTRIES) return -1;
    memset(&entries[used], 0, sizeof(fs_entry_t));
    entries[used].parent = -1;
    entries[used].first_child = -1;
    entries[used].next_sib = -1;
    return used++;
}

static int e_find(i32 parent, const char *name)
{
    for (i32 i = 0; i < used; i++) {
        if (entries[i].parent == parent && strcmp(entries[i].name, name) == 0)
            return i;
    }
    return -1;
}

static int walk_dir(i32 parent_idx, u32 dir_ino, int depth)
{
    if (depth > MAX_DEPTH) return -1;
    u8 inode[256];
    if (inode_load(dir_ino, inode) < 0) return -1;

    u32 size = r32(inode + IN_SIZE);
    u32 nblk = (size + e_bs - 1) / e_bs;
    if (nblk > 12) nblk = 12;

    struct pending {
        u32 ino;
        char name[FS_MAX_NAME];
    };
    struct pending pend[64];
    int pend_n = 0;

    /* phase 1: scan the directory. no nested reads here: recursion would
       clobber the shared e_scratch buffer */
    for (u32 bi = 0; bi < nblk; bi++) {
        u32 b = r32(inode + IN_BLOCK + bi * 4);
        if (!b) continue;
        rd_block(b, e_scratch);
        u32 off = 0;
        while (off + 8 <= e_bs) {
            u8 *de = e_scratch + off;
            u16 reclen = r16(de + DE_RECLEN);
            if (reclen < 8) break;
            u32 ino = r32(de + DE_INODE);
            if (ino && de[DE_NAMELEN]) {
                u8 nl = de[DE_NAMELEN];
                if (nl >= FS_MAX_NAME || pend_n >= 64) { off += reclen; continue; }
                if (nl == 1 && de[8] == '.') { off += reclen; continue; }
                if (nl == 2 && de[8] == '.' && de[9] == '.') { off += reclen; continue; }
                memcpy(pend[pend_n].name, de + 8, nl);
                pend[pend_n].name[nl] = 0;
                pend[pend_n].ino = ino;
                pend_n++;
            }
            off += reclen;
        }
    }

    /* phase 2: build children (recursion only after the scan finished) */
    i32 first_child = -1;
    for (int p = 0; p < pend_n; p++) {
        u8 child[256];
        if (inode_load(pend[p].ino, child) < 0) continue;
        int is_dir = (r16(child + IN_MODE) & MODE_DIR) != 0;

        i32 idx = e_alloc();
        if (idx < 0) return -1;
        strcpy(entries[idx].name, pend[p].name);
        entries[idx].is_dir = is_dir;
        entries[idx].parent = parent_idx;
        entries[idx].inode = pend[p].ino;
        entries[idx].size = r32(child + IN_SIZE);
        entries[idx].next_sib = first_child;
        first_child = idx;

        if (is_dir) {
            if (walk_dir(idx, pend[p].ino, depth + 1) < 0) return -1;
        }
    }
    if (first_child >= 0)
        entries[parent_idx].first_child = first_child;
    return 0;
}

int ext2_mount(void)
{
    if (!disk_init()) return 0;

    e_scratch = (u8 *)kmalloc(4096);
    if (!e_scratch) return 0;
    e_sb = (u8 *)kmalloc(1024);
    if (!e_sb) return 0;

    /* superblock is at byte offset 1024 = sector 2 */
    if (disk_read_sectors(e_base + 2, 2, e_scratch) < 0) return 0;
    if (r16(e_scratch + SB_MAGIC) != EXT2_MAGIC) return 0;
    memcpy(e_sb, e_scratch, 1024);

    e_bs = 1024 << sb_get(SB_LOG_BLOCK_SIZE);
    if (e_bs < 1024 || e_bs > 4096) return 0;
    e_bpg = sb_get(SB_BLOCKS_PER_GROUP);
    e_ipg = sb_get(SB_INODES_PER_GROUP);
    if (!e_bpg || !e_ipg) return 0;
    e_first_ino = sb_get(SB_FIRST_INO);
    if (!e_first_ino) e_first_ino = EXT2_FIRST_INO;
    e_inode_size = r16(e_scratch + SB_INODE_SIZE);
    if (e_inode_size < 128) e_inode_size = 128;
    e_total_blocks = sb_get(SB_BLOCKS_COUNT);
    e_groups = (e_total_blocks + e_bpg - 1) / e_bpg;

    u32 incompat = sb_get(SB_FEATURE_INCOMPAT);
    u32 ro = sb_get(SB_FEATURE_RO_COMPAT);
    if (incompat & ~EXT2_FEATURE_INCOMPAT_FILETYPE) return 0;
    if (ro & ~(EXT2_FEATURE_RO_COMPAT_SPARSE | EXT2_FEATURE_RO_COMPAT_LARGE)) return 0;

    e_gd = (u8 *)kmalloc(e_groups * 32);
    if (!e_gd) return 0;
    u32 first_blk = e_bs == 1024 ? 2 : 1;
    u32 gd_blocks = (e_groups * 32 + e_bs - 1) / e_bs;
    u32 gd_total = e_groups * 32;
    for (u32 i = 0; i < gd_blocks; i++) {
        if (rd_block(first_blk + i, e_scratch) < 0) return 0;
        u32 n = gd_total - i * e_bs;
        if (n > e_bs) n = e_bs;
        memcpy(e_gd + i * e_bs, e_scratch, n);
    }

    /* build the in-memory tree from the on-disk root (inode 2) */
    used = 0;
    i32 root = e_alloc();
    if (root != 0) return 0;
    strcpy(entries[0].name, "/");
    entries[0].is_dir = 1;
    entries[0].parent = -1;
    entries[0].first_child = -1;
    entries[0].next_sib = -1;
    entries[0].inode = ROOT_INO;

    if (walk_dir(0, ROOT_INO, 0) < 0) return 0;

    e_ok = 1;
    return 1;
}

int ext2_active(void) { return e_ok; }

static int e_mk_common(i32 parent, const char *name, u8 is_dir)
{
    if (parent < 0 || parent >= used) return -1;
    if (!entries[parent].is_dir) return -1;
    if (!name[0] || strlen(name) >= FS_MAX_NAME) return -1;
    if (strchr(name, '/') >= 0) return -1;
    if (e_find(parent, name) >= 0) return -1;

    u32 ino = alloc_inode();
    if (!ino) return -1;

    u8 inode[256];
    memset(inode, 0, 256);
    if (is_dir) {
        w16(inode + IN_MODE, MODE_DIR | 0x1FF);
        w16(inode + IN_LINKS, 2);
    } else {
        w16(inode + IN_MODE, MODE_FILE | 0x1FF);
        w16(inode + IN_LINKS, 1);
    }
    inode_save(ino, inode);

    if (is_dir) {
        /* empty dir: one block with "." and ".." */
        u32 blk = alloc_block();
        if (!blk) { free_inode(ino); return -1; }
        w32(inode + IN_BLOCK, blk);
        w32(inode + IN_SIZE, e_bs);
        w32(inode + IN_BLOCKS, 2);   /* 512-byte units */
        memset(e_scratch, 0, e_bs);
        u8 *dot = e_scratch;
        w32(dot + DE_INODE, ino);
        w16(dot + DE_RECLEN, 12);
        dot[DE_NAMELEN] = 1;
        dot[DE_TYPE] = DT_DIR;
        dot[8] = '.';
        u8 *dotdot = e_scratch + 12;
        w32(dotdot + DE_INODE, 2);
        w16(dotdot + DE_RECLEN, (u16)(e_bs - 12));
        dotdot[DE_NAMELEN] = 2;
        dotdot[DE_TYPE] = DT_DIR;
        dotdot[8] = '.';
        dotdot[9] = '.';
        wr_block(blk, e_scratch);
        inode_save(ino, inode);
    }

    u32 pino = entries[parent].inode;
    if (dir_add(pino, name, ino, is_dir ? DT_DIR : DT_FILE) < 0) {
        free_inode(ino);
        return -1;
    }
    if (is_dir) {
        u32 g = group_of_ino(pino);
        u16 d = r16(gd_entry(g) + GD_USED_DIRS);
        w16(gd_entry(g) + GD_USED_DIRS, d + 1);
        gd_save(g);
    }

    i32 idx = e_alloc();
    if (idx < 0) return -1;
    strcpy(entries[idx].name, name);
    entries[idx].is_dir = is_dir;
    entries[idx].parent = parent;
    entries[idx].inode = ino;
    entries[idx].size = is_dir ? e_bs : 0;
    entries[idx].next_sib = entries[parent].first_child;
    entries[parent].first_child = idx;
    return idx;
}

int ext2_create(i32 parent, const char *name, u8 is_dir)
{
    return e_mk_common(parent, name, is_dir);
}

int ext2_delete(i32 entry)
{
    if (entry <= 0 || entry >= used) return -1;
    fs_entry_t *e = &entries[entry];
    if (e->is_dir && e->first_child >= 0) return -1;

    u32 pino = entries[e->parent].inode;
    if (dir_remove(pino, e->name) < 0) return -1;

    u8 inode[256];
    if (inode_load(e->inode, inode) == 0)
        inode_free_blocks(inode);
    free_inode(e->inode);
    if (e->is_dir) {
        u32 g = group_of_ino(pino);
        u16 d = r16(gd_entry(g) + GD_USED_DIRS);
        if (d) w16(gd_entry(g) + GD_USED_DIRS, d - 1);
        gd_save(g);
    }

    i32 p = e->parent;
    if (p >= 0) {
        if (entries[p].first_child == entry)
            entries[p].first_child = e->next_sib;
        else {
            i32 s = entries[p].first_child;
            while (s >= 0 && entries[s].next_sib != entry)
                s = entries[s].next_sib;
            if (s >= 0) entries[s].next_sib = e->next_sib;
        }
    }
    memset(e, 0, sizeof(fs_entry_t));
    e->parent = -1;
    e->first_child = -1;
    e->next_sib = -1;
    return 0;
}

int ext2_write(i32 entry, const char *data, u32 size)
{
    if (entry < 0 || entry >= used) return -1;
    fs_entry_t *e = &entries[entry];
    if (e->is_dir) return -1;

    u8 inode[256];
    if (inode_load(e->inode, inode) < 0) return -1;

    file_truncate(inode, size);

    u32 pos = 0;
    while (pos < size) {
        u32 idx = pos / e_bs;
        u32 b = file_ensure_block(inode, idx);
        if (!b) { inode_save(e->inode, inode); return -1; }
        rd_block(b, e_scratch);
        u32 src = pos % e_bs;
        u32 cnt = size - pos;
        if (cnt > e_bs - src) cnt = e_bs - src;
        memcpy(e_scratch + src, data + pos, cnt);
        wr_block(b, e_scratch);
        pos += cnt;
    }

    /* update inode metadata */
    u32 blk512 = 0;
    for (u32 i = 0; i < 12; i++)
        if (r32(inode + IN_BLOCK + i * 4)) blk512 += e_bs / 512;
    u32 ib = r32(inode + IN_BLOCK + 12 * 4);
    if (ib) blk512 += e_bs / 512 + (size > 12 * e_bs ? e_bs / 512 : 0);
    w32(inode + IN_SIZE, size);
    w32(inode + IN_BLOCKS, blk512);
    inode_save(e->inode, inode);

    e->size = size;
    return 0;
}

int ext2_read(i32 entry, char *out, u32 size)
{
    if (entry < 0 || entry >= used) return -1;
    fs_entry_t *e = &entries[entry];
    if (e->is_dir) return -1;
    u32 n = size < e->size ? size : e->size;
    if (!n) return 0;
    u8 inode[256];
    if (inode_load(e->inode, inode) < 0) return -1;
    return file_read_at(inode, 0, out, n);
}

int ext2_rename(i32 entry, const char *new_name)
{
    if (entry <= 0 || entry >= used) return -1;
    if (!new_name[0] || strlen(new_name) >= FS_MAX_NAME) return -1;
    if (strchr(new_name, '/') >= 0) return -1;
    fs_entry_t *e = &entries[entry];
    if (e_find(e->parent, new_name) >= 0) return -1;

    u32 pino = entries[e->parent].inode;
    u32 ino = e->inode;
    u8 type = e->is_dir ? DT_DIR : DT_FILE;
    if (dir_remove(pino, e->name) < 0) return -1;
    if (dir_add(pino, new_name, ino, type) < 0) return -1;
    strcpy(e->name, new_name);
    return 0;
}

i32 ext2_lookup(i32 cwd, const char *path)
{
    i32 cur = cwd;
    if (path[0] == '/')
        cur = 0;

    char buf[FS_MAX_NAME * 4];
    memset(buf, 0, sizeof(buf));

    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (*p == 0) break;
        int n = 0;
        while (*p && *p != '/' && n < (int)sizeof(buf) - 1)
            buf[n++] = *p++;
        buf[n] = 0;

        if (strcmp(buf, ".") == 0) {
            continue;
        } else if (strcmp(buf, "..") == 0) {
            if (entries[cur].parent >= 0)
                cur = entries[cur].parent;
        } else {
            i32 nx = e_find(cur, buf);
            if (nx < 0) return -1;
            cur = nx;
        }
    }
    return cur;
}

const fs_entry_t *ext2_entry(i32 entry)
{
    if (entry < 0 || entry >= used) return NULL;
    return &entries[entry];
}

u32 ext2_count(void) { return (u32)used; }
