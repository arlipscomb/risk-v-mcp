#ifndef FS_H
#define FS_H

#include <stddef.h>
#include <stdint.h>

/* RVFS: a small file system on top of the block driver.
 *
 * Disk layout, in 4 KiB blocks:
 *   0           boot block, never touched by the file system
 *   1           superblock
 *   2 ..        free-block bitmap, then the inode table, then data blocks
 *
 * The namespace is flat: a file is an inode that carries its own name. Names
 * may contain '/' as an ordinary character, so "PAYROLL/MASTER" is one name
 * for now, and a real directory structure can be added later without
 * changing how file data is stored.
 *
 * Each file has attributes set when it is created: a kind (data, text or
 * code) and a record size (0 for an unstructured byte stream). Code files
 * can additionally carry a compiler stamp (see fs_stamp).
 *
 * Nothing is cached: every call reads and writes the disk directly. The
 * kernel does not interleave file system calls, so the functions share
 * static buffers and are not reentrant.
 */

#define FS_BLOCK_SIZE 4096U
#define FS_NAME_MAX   47U
#define FS_NDIRECT    12U
#define FS_NINDIRECT  (FS_BLOCK_SIZE / 4U)

/* Direct blocks plus one indirect block: a little over 4 MiB. */
#define FS_MAX_FILE_SIZE ((uint64_t)(FS_NDIRECT + FS_NINDIRECT) * FS_BLOCK_SIZE)

enum fs_kind {
    FS_KIND_DATA = 0,
    FS_KIND_TEXT = 1,
    FS_KIND_CODE = 2
};

/* Set on a code file by fs_stamp, cleared by any change to the file's data
 * or kind. */
#define FS_FLAG_STAMPED 0x1U

/* Set on a stamped code file by fs_set_compiler: a job started from this file
 * may stamp other files (see SYS_STAMP). Cleared together with the stamp. */
#define FS_FLAG_COMPILER 0x2U

/* Results: 0 or a positive count on success, a negative error on failure. */
#define FS_OK         0
#define FS_ERR_IO    (-1) /* the block device failed, or on-disk data is corrupt */
#define FS_ERR_NOENT (-2) /* no such file */
#define FS_ERR_EXIST (-3) /* a file with that name already exists */
#define FS_ERR_NOSPC (-4) /* no free blocks or inodes */
#define FS_ERR_INVAL (-5) /* bad argument */
#define FS_ERR_NOFS  (-6) /* the disk has no valid file system, or it is not mounted */

struct fs_info {
    char name[FS_NAME_MAX + 1];
    uint64_t size;        /* bytes */
    uint32_t kind;        /* enum fs_kind */
    uint32_t flags;       /* FS_FLAG_* */
    uint32_t record_size; /* 0 = unstructured */
    uint32_t blocks;      /* size in blocks, rounded up */
};

typedef void (*fs_list_fn)(void *ctx, int ino, const struct fs_info *info);

/* Erase the disk and create an empty file system with room for at least
 * inode_count files, then mount it. Destroys everything on the disk except
 * the boot block. */
int fs_format(uint32_t inode_count);

/* Read and check the superblock. Returns FS_ERR_NOFS if the disk has no
 * (valid) file system. */
int fs_mount(void);

/* Inode number for a name, or FS_ERR_NOENT. */
int fs_lookup(const char *name);

/* Create an empty file. Returns its inode number. */
int fs_create(const char *name, uint32_t kind, uint32_t record_size);

/* Delete a file and free its blocks. */
int fs_remove(const char *name);

/* Read up to len bytes at offset. Returns the number read (0 at or past the
 * end of the file) or a negative error. buf must be kernel memory. */
int64_t fs_read(int ino, uint64_t offset, void *buf, uint64_t len);

/* Write len bytes at offset, growing the file as needed. Returns the number
 * written, which is less than len only if the disk fills up, or a negative
 * error. Writing clears the file's compiler stamp. */
int64_t fs_write(int ino, uint64_t offset, const void *buf, uint64_t len);

int fs_stat(int ino, struct fs_info *info);

/* Change a file's kind and record size. Changing the kind clears the stamp. */
int fs_set_attrs(int ino, uint32_t kind, uint32_t record_size);

/* Mark a code file as produced by a trusted compiler. Fails for files of any
 * other kind. The kernel must only let compiler tasks reach this call; there
 * is no such check yet because there are no system calls for files. */
int fs_stamp(int ino);

/* Give a stamped code file the compiler attribute. Fails with FS_ERR_INVAL if
 * the file is not a stamped code file. No system call reaches this: it is set
 * by the host tool (rvfs) or trusted kernel code, so a compiler is something
 * an administrator installs and not something a program can become. */
int fs_set_compiler(int ino);

/* Call fn for every file. fn may call other fs functions. */
int fs_list(fs_list_fn fn, void *ctx);

uint32_t fs_total_blocks(void);
uint32_t fs_free_blocks(void);

const char *fs_strerror(int err);

/* Boot-time test of the file system, in fs_test.c. Needs the block driver
 * to have found a disk. */
void fs_selftest(void);

#endif /* FS_H */
