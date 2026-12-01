/* RVFS implementation. See fs.h for the layout and the rules.
 *
 * On-disk integers are little-endian, the same as the CPU. Block numbers are
 * 32 bits, and block 0 (the boot block) is never part of a file, so a block
 * pointer of 0 means "no block": a hole in a file reads as zeros.
 */

#include <stddef.h>
#include <stdint.h>

#include "blk.h"
#include "fs.h"
#include "mem.h"
#include "lockcheck.h"

#define FS_MAGIC   0x52564653U /* "RVFS" */
#define FS_VERSION 1U

#define SECTORS_PER_BLOCK (FS_BLOCK_SIZE / BLK_SECTOR_SIZE)
#define SUPER_BLOCK       1U
#define BITMAP_START      2U
#define INODE_SIZE        128U
#define INODES_PER_BLOCK  (FS_BLOCK_SIZE / INODE_SIZE)
#define BITS_PER_BLOCK    (FS_BLOCK_SIZE * 8U)

struct fs_super {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t bitmap_start;
    uint32_t bitmap_blocks;
    uint32_t inode_start;
    uint32_t inode_blocks;
    uint32_t data_start; /* first block usable for file data */
};

/* A used inode has a non-empty name; a free one is all zeros. */
struct fs_inode {
    char name[48];
    uint64_t size;
    uint32_t kind;
    uint32_t flags;
    uint32_t record_size;
    uint32_t reserved;
    uint32_t direct[FS_NDIRECT];
    uint32_t indirect;
    uint32_t pad;
};

_Static_assert(sizeof(struct fs_inode) == INODE_SIZE, "inode must be 128 bytes");
_Static_assert(sizeof(struct fs_super) <= FS_BLOCK_SIZE, "superblock too large");
_Static_assert(FS_BLOCK_SIZE % BLK_SECTOR_SIZE == 0, "block is whole sectors");
_Static_assert(SECTORS_PER_BLOCK <= BLK_MAX_SECTORS, "block fits one request");

static struct fs_super super;
static int mounted;

/* Scratch blocks. meta_buf holds inodes, bitmap blocks and the superblock;
 * data_buf holds file data; ind_buf holds an indirect block. */
static uint8_t meta_buf[FS_BLOCK_SIZE] __attribute__((aligned(16)));
static uint8_t data_buf[FS_BLOCK_SIZE] __attribute__((aligned(16)));
static uint32_t ind_buf[FS_NINDIRECT] __attribute__((aligned(16)));
static uint8_t zero_buf[FS_BLOCK_SIZE] __attribute__((aligned(16))); /* never written */

static uint64_t min_u64(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

const char *fs_strerror(int err)
{
    switch (err) {
    case FS_OK:
        return "ok";
    case FS_ERR_IO:
        return "I/O error or corrupt file system";
    case FS_ERR_NOENT:
        return "no such file";
    case FS_ERR_EXIST:
        return "file already exists";
    case FS_ERR_NOSPC:
        return "no space left";
    case FS_ERR_INVAL:
        return "invalid argument";
    case FS_ERR_NOFS:
        return "no file system";
    default:
        return "unknown error";
    }
}

/* Read (write == 0) or write (write == 1) one block. Returns 0 or -1. */
static int block_io(int write, uint32_t block, void *buf)
{
    if (!mounted || block >= super.total_blocks) {
        return -1;
    }

    uint64_t sector = (uint64_t)block * SECTORS_PER_BLOCK;

    return write ? blk_write(sector, buf, SECTORS_PER_BLOCK)
                 : blk_read(sector, buf, SECTORS_PER_BLOCK);
}

/* A block pointer read from disk must be 0 (no block) or a data block. */
static int check_pointer(uint32_t block)
{
    if (block == 0 || (block >= super.data_start && block < super.total_blocks)) {
        return FS_OK;
    }
    return FS_ERR_IO;
}

/* ---- inodes ---- */

static int read_inode(uint32_t ino, struct fs_inode *out)
{
    if (block_io(0, super.inode_start + ino / INODES_PER_BLOCK, meta_buf) != 0) {
        return FS_ERR_IO;
    }
    memcpy(out, meta_buf + (ino % INODES_PER_BLOCK) * INODE_SIZE, INODE_SIZE);
    return FS_OK;
}

static int write_inode(uint32_t ino, const struct fs_inode *in)
{
    uint32_t block = super.inode_start + ino / INODES_PER_BLOCK;

    if (block_io(0, block, meta_buf) != 0) {
        return FS_ERR_IO;
    }
    memcpy(meta_buf + (ino % INODES_PER_BLOCK) * INODE_SIZE, in, INODE_SIZE);
    if (block_io(1, block, meta_buf) != 0) {
        return FS_ERR_IO;
    }
    return FS_OK;
}

/* Load the inode for a public inode number and check that it is in use. */
static int get_inode(int ino, struct fs_inode *out)
{
    if (!mounted) {
        return FS_ERR_NOFS;
    }
    if (ino < 0 || (uint32_t)ino >= super.inode_count) {
        return FS_ERR_INVAL;
    }

    int r = read_inode((uint32_t)ino, out);
    if (r != FS_OK) {
        return r;
    }
    return out->name[0] == '\0' ? FS_ERR_NOENT : FS_OK;
}

static void fill_info(const struct fs_inode *ino, struct fs_info *info)
{
    size_t i;

    for (i = 0; i < FS_NAME_MAX && ino->name[i] != '\0'; i++) {
        info->name[i] = ino->name[i];
    }
    info->name[i] = '\0';
    info->size = ino->size;
    info->kind = ino->kind;
    info->flags = ino->flags;
    info->record_size = ino->record_size;
    info->blocks = (uint32_t)((ino->size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
}

/* ---- block allocation ---- */

/* Take a free data block, zero it on disk and return its number. */
static int alloc_block(uint32_t *out)
{
    for (uint32_t b = 0; b < super.bitmap_blocks; b++) {
        if (block_io(0, super.bitmap_start + b, meta_buf) != 0) {
            return FS_ERR_IO;
        }

        for (uint32_t byte = 0; byte < FS_BLOCK_SIZE; byte++) {
            if (meta_buf[byte] == 0xff) {
                continue;
            }
            for (uint32_t bit = 0; bit < 8; bit++) {
                uint32_t block = b * BITS_PER_BLOCK + byte * 8 + bit;

                if (block >= super.total_blocks) {
                    return FS_ERR_NOSPC; /* everything before it was taken */
                }
                if ((meta_buf[byte] & (1U << bit)) != 0 ||
                    block < super.data_start) {
                    continue;
                }

                meta_buf[byte] |= (uint8_t)(1U << bit);
                if (block_io(1, super.bitmap_start + b, meta_buf) != 0 ||
                    block_io(1, block, zero_buf) != 0) {
                    return FS_ERR_IO;
                }
                *out = block;
                return FS_OK;
            }
        }
    }
    return FS_ERR_NOSPC;
}

static int free_block(uint32_t block)
{
    if (block < super.data_start || block >= super.total_blocks) {
        return FS_ERR_IO;
    }

    uint32_t bitmap_block = super.bitmap_start + block / BITS_PER_BLOCK;
    uint32_t bit = block % BITS_PER_BLOCK;

    if (block_io(0, bitmap_block, meta_buf) != 0) {
        return FS_ERR_IO;
    }
    meta_buf[bit / 8] &= (uint8_t)~(1U << (bit % 8));
    return block_io(1, bitmap_block, meta_buf) == 0 ? FS_OK : FS_ERR_IO;
}

/* The disk block that holds block n of a file, in *out (0 if there is none
 * and alloc is not set). With alloc set, missing blocks are allocated and
 * *dirty is set when the inode itself changed. */
static int bmap(struct fs_inode *ino, uint32_t n, int alloc, uint32_t *out,
                int *dirty)
{
    uint32_t block;
    int r;

    if (n < FS_NDIRECT) {
        if (ino->direct[n] == 0 && alloc) {
            r = alloc_block(&block);
            if (r != FS_OK) {
                return r;
            }
            ino->direct[n] = block;
            *dirty = 1;
        }
        *out = ino->direct[n];
        return check_pointer(*out);
    }

    n -= FS_NDIRECT;
    if (n >= FS_NINDIRECT) {
        return FS_ERR_INVAL;
    }

    if (ino->indirect == 0) {
        if (!alloc) {
            *out = 0;
            return FS_OK;
        }
        r = alloc_block(&block);
        if (r != FS_OK) {
            return r;
        }
        ino->indirect = block;
        *dirty = 1;
    }
    if (check_pointer(ino->indirect) != FS_OK ||
        block_io(0, ino->indirect, ind_buf) != 0) {
        return FS_ERR_IO;
    }

    if (ind_buf[n] == 0 && alloc) {
        r = alloc_block(&block);
        if (r != FS_OK) {
            return r;
        }
        ind_buf[n] = block;
        if (block_io(1, ino->indirect, ind_buf) != 0) {
            return FS_ERR_IO;
        }
    }
    *out = ind_buf[n];
    return check_pointer(*out);
}

/* ---- format and mount ---- */

int fs_format(uint32_t inode_count)
{
    uint64_t sectors = blk_sector_count();

    if (sectors == 0 || blk_read_only()) {
        return FS_ERR_IO;
    }
    if (inode_count == 0 || inode_count > 65536) {
        return FS_ERR_INVAL;
    }

    uint64_t total = sectors / SECTORS_PER_BLOCK;
    if (total > 0xffffffffULL) {
        total = 0xffffffffULL;
    }

    struct fs_super s;
    memset(&s, 0, sizeof s);
    s.magic = FS_MAGIC;
    s.version = FS_VERSION;
    s.block_size = FS_BLOCK_SIZE;
    s.total_blocks = (uint32_t)total;
    s.bitmap_start = BITMAP_START;
    s.bitmap_blocks = (s.total_blocks + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK;
    s.inode_start = s.bitmap_start + s.bitmap_blocks;
    s.inode_blocks = (inode_count + INODES_PER_BLOCK - 1) / INODES_PER_BLOCK;
    s.inode_count = s.inode_blocks * INODES_PER_BLOCK;
    s.data_start = s.inode_start + s.inode_blocks;
    if ((uint64_t)s.data_start + 8 > s.total_blocks) {
        return FS_ERR_NOSPC; /* disk too small to be useful */
    }

    super = s;
    mounted = 1; /* block_io needs the layout; undone if anything fails */

    /* Bitmap: everything before data_start (boot block, superblock, bitmap,
     * inode table) is in use. */
    for (uint32_t b = 0; b < s.bitmap_blocks; b++) {
        memset(meta_buf, 0, FS_BLOCK_SIZE);
        for (uint32_t bit = 0; bit < BITS_PER_BLOCK; bit++) {
            if ((uint64_t)b * BITS_PER_BLOCK + bit < s.data_start) {
                meta_buf[bit / 8] |= (uint8_t)(1U << (bit % 8));
            }
        }
        if (block_io(1, s.bitmap_start + b, meta_buf) != 0) {
            mounted = 0;
            return FS_ERR_IO;
        }
    }

    for (uint32_t b = 0; b < s.inode_blocks; b++) {
        if (block_io(1, s.inode_start + b, zero_buf) != 0) {
            mounted = 0;
            return FS_ERR_IO;
        }
    }

    /* The superblock goes last: an interrupted format leaves a disk that
     * mounting rejects. */
    memset(meta_buf, 0, FS_BLOCK_SIZE);
    memcpy(meta_buf, &s, sizeof s);
    if (block_io(1, SUPER_BLOCK, meta_buf) != 0) {
        mounted = 0;
        return FS_ERR_IO;
    }
    return FS_OK;
}

int fs_mount(void)
{
    uint64_t sectors = blk_sector_count();

    mounted = 0;
    if (sectors == 0) {
        return FS_ERR_IO;
    }
    if (blk_read((uint64_t)SUPER_BLOCK * SECTORS_PER_BLOCK, meta_buf,
                 SECTORS_PER_BLOCK) != 0) {
        return FS_ERR_IO;
    }

    struct fs_super s;
    memcpy(&s, meta_buf, sizeof s);

    if (s.magic != FS_MAGIC || s.version != FS_VERSION ||
        s.block_size != FS_BLOCK_SIZE) {
        return FS_ERR_NOFS;
    }

    /* The layout must be exactly what fs_format would have produced. */
    if (s.total_blocks > sectors / SECTORS_PER_BLOCK ||
        s.bitmap_start != BITMAP_START ||
        s.bitmap_blocks != (s.total_blocks + BITS_PER_BLOCK - 1) / BITS_PER_BLOCK ||
        s.inode_start != s.bitmap_start + s.bitmap_blocks ||
        s.inode_blocks == 0 ||
        s.inode_count != s.inode_blocks * INODES_PER_BLOCK ||
        s.data_start != s.inode_start + s.inode_blocks ||
        s.data_start >= s.total_blocks) {
        return FS_ERR_NOFS;
    }

    super = s;
    mounted = 1;
    return FS_OK;
}

/* ---- names and directory ---- */

static int valid_name(const char *name)
{
    size_t n;

    for (n = 0; name[n] != '\0'; n++) {
        unsigned char c = (unsigned char)name[n];

        if (n >= FS_NAME_MAX || c < 0x21 || c > 0x7e) {
            return 0;
        }
    }
    return n > 0;
}

static int name_equals(const char *stored, const char *name)
{
    for (size_t i = 0; i < sizeof(((struct fs_inode *)0)->name); i++) {
        if (stored[i] != name[i]) {
            return 0;
        }
        if (name[i] == '\0') {
            return 1;
        }
    }
    return 0;
}

/* Find name among the inodes. Returns its number or FS_ERR_NOENT, and
 * reports the first free inode slot (or -1) in *free_slot if given. */
static int scan(const char *name, int *free_slot)
{
    struct fs_inode ino;

    if (free_slot != NULL) {
        *free_slot = -1;
    }
    for (uint32_t i = 0; i < super.inode_count; i++) {
        if (read_inode(i, &ino) != FS_OK) {
            return FS_ERR_IO;
        }
        if (ino.name[0] == '\0') {
            if (free_slot != NULL && *free_slot < 0) {
                *free_slot = (int)i;
            }
            continue;
        }
        if (name_equals(ino.name, name)) {
            return (int)i;
        }
    }
    return FS_ERR_NOENT;
}

int fs_lookup(const char *name)
{
    LOCK_CHECK();
    if (!mounted) {
        return FS_ERR_NOFS;
    }
    if (name == NULL || !valid_name(name)) {
        return FS_ERR_INVAL;
    }
    return scan(name, NULL);
}

int fs_create(const char *name, uint32_t kind, uint32_t record_size)
{
    LOCK_CHECK();
    if (!mounted) {
        return FS_ERR_NOFS;
    }
    if (name == NULL || !valid_name(name) || kind > FS_KIND_CODE) {
        return FS_ERR_INVAL;
    }

    int slot;
    int found = scan(name, &slot);

    if (found >= 0) {
        return FS_ERR_EXIST;
    }
    if (found != FS_ERR_NOENT) {
        return found;
    }
    if (slot < 0) {
        return FS_ERR_NOSPC;
    }

    struct fs_inode ino;
    memset(&ino, 0, sizeof ino);
    for (size_t i = 0; name[i] != '\0'; i++) {
        ino.name[i] = name[i];
    }
    ino.kind = kind;
    ino.record_size = record_size;

    int r = write_inode((uint32_t)slot, &ino);
    return r == FS_OK ? slot : r;
}

int fs_remove(const char *name)
{
    LOCK_CHECK();
    int ino_num = fs_lookup(name);
    if (ino_num < 0) {
        return ino_num;
    }

    struct fs_inode ino;
    int r = get_inode(ino_num, &ino);
    if (r != FS_OK) {
        return r;
    }

    /* Clear the inode first so the name disappears even if freeing the
     * blocks fails halfway; the worst case is leaked blocks. */
    struct fs_inode empty;
    memset(&empty, 0, sizeof empty);
    r = write_inode((uint32_t)ino_num, &empty);
    if (r != FS_OK) {
        return r;
    }

    int result = FS_OK;

    for (uint32_t i = 0; i < FS_NDIRECT; i++) {
        if (ino.direct[i] != 0 && free_block(ino.direct[i]) != FS_OK) {
            result = FS_ERR_IO;
        }
    }
    if (ino.indirect != 0) {
        if (check_pointer(ino.indirect) != FS_OK ||
            block_io(0, ino.indirect, ind_buf) != 0) {
            return FS_ERR_IO;
        }
        for (uint32_t i = 0; i < FS_NINDIRECT; i++) {
            if (ind_buf[i] != 0 && free_block(ind_buf[i]) != FS_OK) {
                result = FS_ERR_IO;
            }
        }
        if (free_block(ino.indirect) != FS_OK) {
            result = FS_ERR_IO;
        }
    }
    return result;
}

int fs_stat(int ino, struct fs_info *info)
{
    struct fs_inode node;
    int r = get_inode(ino, &node);

    if (r != FS_OK) {
        return r;
    }
    fill_info(&node, info);
    return FS_OK;
}

int fs_list(fs_list_fn fn, void *ctx)
{
    if (!mounted) {
        return FS_ERR_NOFS;
    }

    for (uint32_t i = 0; i < super.inode_count; i++) {
        struct fs_inode node;
        struct fs_info info;

        if (read_inode(i, &node) != FS_OK) {
            return FS_ERR_IO;
        }
        if (node.name[0] == '\0') {
            continue;
        }
        fill_info(&node, &info);
        fn(ctx, (int)i, &info);
    }
    return FS_OK;
}

/* ---- file data ---- */

int64_t fs_read(int ino_num, uint64_t offset, void *buf, uint64_t len)
{
    LOCK_CHECK();
    struct fs_inode ino;
    int r = get_inode(ino_num, &ino);

    if (r != FS_OK) {
        return r;
    }
    if (offset >= ino.size) {
        return 0;
    }
    len = min_u64(len, ino.size - offset);

    uint8_t *out = buf;
    uint64_t done = 0;

    while (done < len) {
        uint64_t pos = offset + done;
        uint32_t within = (uint32_t)(pos % FS_BLOCK_SIZE);
        uint32_t chunk = (uint32_t)min_u64(FS_BLOCK_SIZE - within, len - done);
        uint32_t block;
        int dirty = 0;

        r = bmap(&ino, (uint32_t)(pos / FS_BLOCK_SIZE), 0, &block, &dirty);
        if (r != FS_OK) {
            return done > 0 ? (int64_t)done : r;
        }

        if (block == 0) {
            memset(out + done, 0, chunk); /* hole */
        } else {
            if (block_io(0, block, data_buf) != 0) {
                return done > 0 ? (int64_t)done : FS_ERR_IO;
            }
            memcpy(out + done, data_buf + within, chunk);
        }
        done += chunk;
    }
    return (int64_t)done;
}

int64_t fs_write(int ino_num, uint64_t offset, const void *buf, uint64_t len)
{
    LOCK_CHECK();
    struct fs_inode ino;
    int r = get_inode(ino_num, &ino);

    if (r != FS_OK) {
        return r;
    }
    if (offset > FS_MAX_FILE_SIZE || len > FS_MAX_FILE_SIZE - offset) {
        return FS_ERR_INVAL;
    }

    const uint8_t *in = buf;
    uint64_t done = 0;
    int dirty = 0;
    int err = FS_OK;

    while (done < len) {
        uint64_t pos = offset + done;
        uint32_t within = (uint32_t)(pos % FS_BLOCK_SIZE);
        uint32_t chunk = (uint32_t)min_u64(FS_BLOCK_SIZE - within, len - done);
        uint32_t block;

        err = bmap(&ino, (uint32_t)(pos / FS_BLOCK_SIZE), 1, &block, &dirty);
        if (err != FS_OK) {
            break;
        }

        if (chunk == FS_BLOCK_SIZE) {
            memcpy(data_buf, in + done, chunk);
        } else {
            if (block_io(0, block, data_buf) != 0) {
                err = FS_ERR_IO;
                break;
            }
            memcpy(data_buf + within, in + done, chunk);
        }
        if (block_io(1, block, data_buf) != 0) {
            err = FS_ERR_IO;
            break;
        }
        done += chunk;
    }

    if (done > 0) {
        if (offset + done > ino.size) {
            ino.size = offset + done;
        }
        ino.flags &= ~(FS_FLAG_STAMPED | FS_FLAG_COMPILER); /* the data changed */
        dirty = 1;
    }
    if (dirty) {
        int w = write_inode((uint32_t)ino_num, &ino);
        if (w != FS_OK && err == FS_OK) {
            err = w;
        }
    }

    if (done == 0 && err != FS_OK) {
        return err;
    }
    return (int64_t)done;
}

/* ---- attributes ---- */

int fs_set_attrs(int ino_num, uint32_t kind, uint32_t record_size)
{
    struct fs_inode ino;
    int r = get_inode(ino_num, &ino);

    if (r != FS_OK) {
        return r;
    }
    if (kind > FS_KIND_CODE) {
        return FS_ERR_INVAL;
    }
    if (kind != ino.kind) {
        ino.flags &= ~(FS_FLAG_STAMPED | FS_FLAG_COMPILER);
    }
    ino.kind = kind;
    ino.record_size = record_size;
    return write_inode((uint32_t)ino_num, &ino);
}

int fs_stamp(int ino_num)
{
    LOCK_CHECK();
    struct fs_inode ino;
    int r = get_inode(ino_num, &ino);

    if (r != FS_OK) {
        return r;
    }
    if (ino.kind != FS_KIND_CODE) {
        return FS_ERR_INVAL;
    }
    ino.flags |= FS_FLAG_STAMPED;
    return write_inode((uint32_t)ino_num, &ino);
}

int fs_set_compiler(int ino_num)
{
    struct fs_inode ino;
    int r = get_inode(ino_num, &ino);

    if (r != FS_OK) {
        return r;
    }
    if (ino.kind != FS_KIND_CODE || (ino.flags & FS_FLAG_STAMPED) == 0) {
        return FS_ERR_INVAL;
    }
    ino.flags |= FS_FLAG_COMPILER;
    return write_inode((uint32_t)ino_num, &ino);
}

/* ---- space accounting ---- */

uint32_t fs_total_blocks(void)
{
    return mounted ? super.total_blocks : 0;
}

uint32_t fs_free_blocks(void)
{
    uint32_t free_count = 0;

    if (!mounted) {
        return 0;
    }
    for (uint32_t b = 0; b < super.bitmap_blocks; b++) {
        if (block_io(0, super.bitmap_start + b, meta_buf) != 0) {
            return 0;
        }
        for (uint32_t bit = 0; bit < BITS_PER_BLOCK; bit++) {
            uint32_t block = b * BITS_PER_BLOCK + bit;

            if (block >= super.total_blocks) {
                break;
            }
            if ((meta_buf[bit / 8] & (1U << (bit % 8))) == 0) {
                free_count++;
            }
        }
    }
    return free_count;
}
