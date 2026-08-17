#ifndef FS_H
#define FS_H

#include "common.h"

#define FS_MAX_ENTRIES 128
#define FS_MAX_NAME 32

typedef struct {
    char name[FS_MAX_NAME];
    u8   is_dir;
    i32  parent;      /* entry index, -1 = root */
    i32  first_child; /* dirs: first child index, -1 = empty */
    i32  next_sib;    /* next entry among siblings, -1 = last */
    u32  size;
    u32  inode;       /* ext2 inode number (disk backend) */
    char *data;       /* file content (heap, RAM backend) */
    u32  data_alloc;
} fs_entry_t;

void   fs_init(void);
void   fs_set_base(u32 lba);          /* ext2 filesystem offset (LBA), for partitions */
int    fs_on_disk(void);              /* 1 = ext2 on disk, 0 = RAM filesystem */
i32    fs_root(void);
i32    fs_find(i32 parent, const char *name);
i32    fs_create(i32 parent, const char *name, u8 is_dir);
int    fs_delete(i32 entry);
int    fs_write(i32 entry, const char *data, u32 size);
int    fs_read(i32 entry, char *out, u32 size);
int    fs_rename(i32 entry, const char *new_name);
i32    fs_lookup(const char *path);   /* absolute or relative to cwd */
u32    fs_count_entries(void);

const char *fs_entry_name(i32 entry);
int    fs_entry_is_dir(i32 entry);
i32    fs_entry_parent(i32 entry);
i32    fs_entry_first_child(i32 entry);
i32    fs_entry_next_sib(i32 entry);
u32   fs_entry_size(i32 entry);

extern i32 fs_cwd;

#endif
