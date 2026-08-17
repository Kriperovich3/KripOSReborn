/* KripOSReborn - filesystem layer.
 * Backends: ext2 on the ATA disk (persistent) or a RAM filesystem (fallback
 * when no disk is present). The public fs_* API is backend-agnostic.
 */

#include "common.h"
#include "fs.h"
#include "string.h"
#include "disk.h"

int  ext2_mount(void);
void ext2_set_base(u32 lba);
int  ext2_active(void);
int  ext2_create(i32 parent, const char *name, u8 is_dir);
int  ext2_delete(i32 entry);
int  ext2_write(i32 entry, const char *data, u32 size);
int  ext2_read(i32 entry, char *out, u32 size);
int  ext2_rename(i32 entry, const char *new_name);
i32  ext2_lookup(i32 cwd, const char *path);
u32  ext2_count(void);
const fs_entry_t *ext2_entry(i32 entry);

int  ext2_cwd_ok(void);

/* ================= RAM backend (fallback) ================= */

static fs_entry_t ram_entries[FS_MAX_ENTRIES];
static int ram_used = 0;

static i32 ram_alloc_entry(void)
{
    if (ram_used >= FS_MAX_ENTRIES) return -1;
    memset(&ram_entries[ram_used], 0, sizeof(fs_entry_t));
    ram_entries[ram_used].parent = -1;
    ram_entries[ram_used].first_child = -1;
    ram_entries[ram_used].next_sib = -1;
    return ram_used++;
}

static i32 ram_find(i32 parent, const char *name)
{
    if (parent < 0 || parent >= ram_used) return -1;
    for (i32 i = 0; i < ram_used; i++) {
        if (ram_entries[i].parent == parent && strcmp(ram_entries[i].name, name) == 0)
            return i;
    }
    return -1;
}

static void ram_init(void)
{
    memset(ram_entries, 0, sizeof(ram_entries));
    ram_used = 0;
    fs_entry_t *root = &ram_entries[0];
    strcpy(root->name, "/");
    root->is_dir = 1;
    root->parent = -1;
    root->first_child = -1;
    root->next_sib = -1;
    root->data = NULL;
    ram_used = 1;
    fs_cwd = 0;
}

static i32 ram_create(i32 parent, const char *name, u8 is_dir)
{
    if (parent < 0 || parent >= ram_used) return -1;
    if (!ram_entries[parent].is_dir) return -1;
    if (strlen(name) == 0 || strlen(name) >= FS_MAX_NAME) return -1;
    if (strchr(name, '/') >= 0) return -1;
    if (ram_find(parent, name) >= 0) return -1;

    i32 idx = ram_alloc_entry();
    if (idx < 0) return -1;

    fs_entry_t *e = &ram_entries[idx];
    strcpy(e->name, name);
    e->is_dir = is_dir;
    e->parent = parent;
    e->next_sib = ram_entries[parent].first_child;
    ram_entries[parent].first_child = idx;
    return idx;
}

static int ram_delete(i32 entry)
{
    if (entry <= 0 || entry >= ram_used) return -1;

    fs_entry_t *e = &ram_entries[entry];
    if (e->is_dir && e->first_child >= 0) return -1;

    if (e->data) kfree(e->data);

    i32 p = e->parent;
    if (p >= 0) {
        if (ram_entries[p].first_child == entry)
            ram_entries[p].first_child = e->next_sib;
        else {
            i32 s = ram_entries[p].first_child;
            while (s >= 0 && ram_entries[s].next_sib != entry)
                s = ram_entries[s].next_sib;
            if (s >= 0) ram_entries[s].next_sib = e->next_sib;
        }
    }

    memset(e, 0, sizeof(fs_entry_t));
    e->parent = -1;
    e->first_child = -1;
    e->next_sib = -1;
    return 0;
}

static int ram_write(i32 entry, const char *data, u32 size)
{
    if (entry < 0 || entry >= ram_used) return -1;
    fs_entry_t *e = &ram_entries[entry];
    if (e->is_dir) return -1;

    if (size > e->data_alloc) {
        char *nb = (char *)kmalloc(size ? size : 1);
        if (!nb) return -1;
        if (e->data) {
            memcpy(nb, e->data, e->size);
            kfree(e->data);
        }
        e->data = nb;
        e->data_alloc = size ? size : 1;
    }
    if (size) memcpy(e->data, data, size);
    e->size = size;
    return 0;
}

static int ram_read(i32 entry, char *out, u32 size)
{
    if (entry < 0 || entry >= ram_used) return -1;
    fs_entry_t *e = &ram_entries[entry];
    if (e->is_dir) return -1;
    u32 n = size < e->size ? size : e->size;
    if (n && e->data) memcpy(out, e->data, n);
    return (int)n;
}

static int ram_rename(i32 entry, const char *new_name)
{
    if (entry <= 0 || entry >= ram_used) return -1;
    if (strlen(new_name) == 0 || strlen(new_name) >= FS_MAX_NAME) return -1;
    if (strchr(new_name, '/') >= 0) return -1;
    fs_entry_t *e = &ram_entries[entry];
    if (ram_find(e->parent, new_name) >= 0) return -1;
    strcpy(e->name, new_name);
    return 0;
}

static i32 ram_lookup(const char *path)
{
    i32 cur = fs_cwd;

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
            if (ram_entries[cur].parent >= 0)
                cur = ram_entries[cur].parent;
        } else {
            i32 nx = ram_find(cur, buf);
            if (nx < 0) return -1;
            cur = nx;
        }
    }
    return cur;
}

static u32 ram_count(void) { return (u32)ram_used; }

static const fs_entry_t *ram_entry(i32 entry)
{
    if (entry < 0 || entry >= ram_used) return NULL;
    return &ram_entries[entry];
}

/* ================= dispatcher ================= */

i32 fs_cwd = 0;
static int fs_backend = 0;   /* 0 = RAM, 1 = ext2 */

void fs_init(void)
{
    fs_backend = 0;
    ram_init();

    /* an installed system keeps the filesystem inside a bootable MBR
       partition (flag 0x80, type 0x83) - mount it there first */
    u8 mbr[512];
    if (disk_init() &&
        disk_read_sectors(0, 1, mbr) == 0 &&
        mbr[446 + 0] == 0x80 && mbr[446 + 4] == 0x83) {
        u32 start = (u32)mbr[454] | ((u32)mbr[455] << 8) |
                    ((u32)mbr[456] << 16) | ((u32)mbr[457] << 24);
        ext2_set_base(start);
        if (ext2_mount()) {
            fs_backend = 1;
            return;
        }
    }
    /* dev image: whole-disk ext2 without a partition table */
    ext2_set_base(0);
    if (ext2_mount())
        fs_backend = 1;
}

void fs_set_base(u32 lba)
{
    ext2_set_base(lba);
}

int fs_on_disk(void) { return fs_backend == 1; }

i32 fs_root(void) { return 0; }

i32 fs_find(i32 parent, const char *name)
{
    if (fs_backend == 1)
        return (i32)ext2_lookup(parent, name);
    return ram_find(parent, name);
}

i32 fs_create(i32 parent, const char *name, u8 is_dir)
{
    if (fs_backend == 1)
        return ext2_create(parent, name, is_dir);
    return ram_create(parent, name, is_dir);
}

int fs_delete(i32 entry)
{
    if (fs_backend == 1)
        return ext2_delete(entry);
    return ram_delete(entry);
}

int fs_write(i32 entry, const char *data, u32 size)
{
    if (fs_backend == 1)
        return ext2_write(entry, data, size);
    return ram_write(entry, data, size);
}

int fs_read(i32 entry, char *out, u32 size)
{
    if (fs_backend == 1)
        return ext2_read(entry, out, size);
    return ram_read(entry, out, size);
}

int fs_rename(i32 entry, const char *new_name)
{
    if (fs_backend == 1)
        return ext2_rename(entry, new_name);
    return ram_rename(entry, new_name);
}

i32 fs_lookup(const char *path)
{
    if (fs_backend == 1)
        return ext2_lookup(fs_cwd, path);
    return ram_lookup(path);
}

u32 fs_count_entries(void)
{
    if (fs_backend == 1)
        return ext2_count();
    return ram_count();
}

const char *fs_entry_name(i32 entry)
{
    const fs_entry_t *e = fs_backend == 1 ? ext2_entry(entry) : ram_entry(entry);
    if (!e) return "?";
    return e->name;
}

int fs_entry_is_dir(i32 entry)
{
    const fs_entry_t *e = fs_backend == 1 ? ext2_entry(entry) : ram_entry(entry);
    if (!e) return 0;
    return e->is_dir;
}

i32 fs_entry_parent(i32 entry)
{
    const fs_entry_t *e = fs_backend == 1 ? ext2_entry(entry) : ram_entry(entry);
    if (!e) return -1;
    return e->parent;
}

i32 fs_entry_first_child(i32 entry)
{
    const fs_entry_t *e = fs_backend == 1 ? ext2_entry(entry) : ram_entry(entry);
    if (!e) return -1;
    return e->first_child;
}

i32 fs_entry_next_sib(i32 entry)
{
    const fs_entry_t *e = fs_backend == 1 ? ext2_entry(entry) : ram_entry(entry);
    if (!e) return -1;
    return e->next_sib;
}

u32 fs_entry_size(i32 entry)
{
    const fs_entry_t *e = fs_backend == 1 ? ext2_entry(entry) : ram_entry(entry);
    if (!e) return 0;
    return e->size;
}
