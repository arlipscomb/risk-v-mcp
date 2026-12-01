/* Boot-time self-test of the file system. Mounts the disk (formatting it
 * first if it has no file system), keeps a boot counter on disk so that
 * persistence across runs is visible, and exercises create, read, write,
 * the indirect block, the compiler stamp, listing and removal. */

#include <stddef.h>
#include <stdint.h>

#include "console.h"
#include "fs.h"
#include "mem.h"
#include "panic.h"
#include "pmm.h"

#define BIG_SIZE 60000UL /* 15 blocks, so the indirect block is used */

static void fail(const char *what, int64_t err)
{
    con_fail("%s: %s", what, fs_strerror((int)err));
}

static void remove_if_present(const char *name)
{
    if (fs_lookup(name) >= 0) {
        fs_remove(name);
    }
}

static uint8_t pattern(uint64_t i)
{
    return (uint8_t)(i * 31 + 7);
}

/* A counter kept in a file, to show that data survives a reboot. Returns
 * the new count, or -1 on failure. */
static int boot_count_test(void)
{
    uint32_t count = 0;
    int ino = fs_lookup("BOOTCOUNT");

    if (ino == FS_ERR_NOENT) {
        ino = fs_create("BOOTCOUNT", FS_KIND_DATA, 4);
        if (ino < 0) {
            fail("create BOOTCOUNT", ino);
            return -1;
        }
    } else if (ino < 0) {
        fail("look up BOOTCOUNT", ino);
        return -1;
    } else if (fs_read(ino, 0, &count, sizeof count) != (int64_t)sizeof count) {
        count = 0;
    }

    count++;
    int64_t w = fs_write(ino, 0, &count, sizeof count);
    if (w != (int64_t)sizeof count) {
        fail("write BOOTCOUNT", w);
        return -1;
    }

    con_kv("boot count", "%u (kept on disk)", count);
    return (int)count;
}

static void small_file_test(void)
{
    static const char text[] = "Hello from RVFS!\n";
    char back[sizeof text];

    int ino = fs_create("TEST/SMALL", FS_KIND_TEXT, 0);
    if (ino < 0) {
        fail("create TEST/SMALL", ino);
        return;
    }

    int64_t w = fs_write(ino, 0, text, sizeof text - 1);
    if (w != (int64_t)(sizeof text - 1)) {
        fail("write TEST/SMALL", w);
        return;
    }

    memset(back, 0, sizeof back);
    int64_t n = fs_read(ino, 0, back, sizeof back - 1);
    if (n == (int64_t)(sizeof text - 1) && memcmp(back, text, sizeof text) == 0) {
        con_ok("TEST/SMALL: write and read back");
    } else {
        con_fail("TEST/SMALL: data does not match");
    }
}

/* Write 60000 bytes in 1000-byte pieces and read them back in 1500-byte
 * pieces, so neither crosses block boundaries in the same places. */
static void big_file_test(uint8_t *buf)
{
    int ino = fs_create("TEST/BIG", FS_KIND_DATA, 0);
    if (ino < 0) {
        fail("create TEST/BIG", ino);
        return;
    }

    for (uint64_t off = 0; off < BIG_SIZE;) {
        uint64_t chunk = BIG_SIZE - off < 1000 ? BIG_SIZE - off : 1000;

        for (uint64_t i = 0; i < chunk; i++) {
            buf[i] = pattern(off + i);
        }
        int64_t w = fs_write(ino, off, buf, chunk);
        if (w != (int64_t)chunk) {
            fail("write TEST/BIG", w);
            return;
        }
        off += chunk;
    }

    struct fs_info info;
    if (fs_stat(ino, &info) != FS_OK || info.size != BIG_SIZE) {
        con_fail("TEST/BIG: wrong size");
        return;
    }

    for (uint64_t off = 0; off < BIG_SIZE;) {
        uint64_t chunk = BIG_SIZE - off < 1500 ? BIG_SIZE - off : 1500;
        int64_t n = fs_read(ino, off, buf, chunk);

        if (n != (int64_t)chunk) {
            fail("read TEST/BIG", n);
            return;
        }
        for (uint64_t i = 0; i < chunk; i++) {
            if (buf[i] != pattern(off + i)) {
                con_fail("TEST/BIG: data differs at byte %lu", off + i);
                return;
            }
        }
        off += chunk;
    }
    con_ok("TEST/BIG: %lu bytes in %u blocks (uses the indirect block), read back",
           BIG_SIZE, info.blocks);
}

/* A code file is stamped by fs_stamp and loses the stamp when its data is
 * written; only code files can be stamped at all. */
static void stamp_test(void)
{
    struct fs_info info;
    int code = fs_create("TEST/CODE", FS_KIND_CODE, 0);
    int text = fs_lookup("TEST/SMALL");

    if (code < 0 || text < 0) {
        con_fail("stamp test could not set up its files");
        return;
    }
    if (fs_write(code, 0, "code", 4) != 4 || fs_stamp(code) != FS_OK ||
        fs_stat(code, &info) != FS_OK) {
        con_fail("could not stamp TEST/CODE");
        return;
    }
    if ((info.flags & FS_FLAG_STAMPED) != 0) {
        con_ok("stamp set on a code file");
    } else {
        con_fail("stamp missing after fs_stamp");
    }

    if (fs_write(code, 0, "edit", 4) != 4 || fs_stat(code, &info) != FS_OK) {
        con_fail("could not rewrite TEST/CODE");
        return;
    }
    if ((info.flags & FS_FLAG_STAMPED) == 0) {
        con_ok("writing to the file cleared the stamp");
    } else {
        con_fail("stamp survived a write");
    }

    if (fs_stamp(text) == FS_ERR_INVAL) {
        con_ok("stamping a text file is refused");
    } else {
        con_fail("stamping a text file was not refused");
    }
}

static void print_file(void *ctx, int ino, const struct fs_info *info)
{
    static const char *const kinds[] = { "data", "text", "code" };

    (void)ctx;
    (void)ino;
    kprintf("    %-16s %8lu bytes  %s%s\n", info->name, info->size,
            info->kind <= FS_KIND_CODE ? kinds[info->kind] : "?",
            (info->flags & FS_FLAG_STAMPED) != 0 ? "  stamped" : "");
}

void fs_selftest(void)
{
    con_section("file system");

    int r = fs_mount();
    if (r == FS_ERR_NOFS) {
        con_warn("no file system on the disk, formatting it");
        r = fs_format(64);
        if (r != FS_OK) {
            fail("format", r);
            return;
        }
    } else if (r != FS_OK) {
        fail("mount", r);
        return;
    } else {
        con_ok("found an existing file system");
    }

    con_kv("size", "%u blocks of %u bytes, %u free", fs_total_blocks(),
           FS_BLOCK_SIZE, fs_free_blocks());

    int count = boot_count_test();

    /* Leftovers from an interrupted earlier run would skew the leak check. */
    remove_if_present("TEST/SMALL");
    remove_if_present("TEST/BIG");
    remove_if_present("TEST/CODE");
    uint32_t free_before = fs_free_blocks();

    uint8_t *buf = pmm_alloc();
    if (buf == NULL) {
        panic("fs_selftest: out of memory");
    }

    small_file_test();
    big_file_test(buf);
    stamp_test();

    kprintf("  files:\n");
    fs_list(print_file, NULL);

    remove_if_present("TEST/SMALL");
    remove_if_present("TEST/BIG");
    remove_if_present("TEST/CODE");
    if (fs_free_blocks() == free_before) {
        con_ok("all blocks returned after removing the test files");
    } else {
        con_fail("block leak after removing the test files");
    }
    pmm_free(buf);

    /* Mount again from what is actually on the disk. */
    uint32_t again = 0;
    if (fs_mount() == FS_OK) {
        int ino = fs_lookup("BOOTCOUNT");

        if (ino >= 0 && fs_read(ino, 0, &again, sizeof again) == (int64_t)sizeof again &&
            count > 0 && again == (uint32_t)count) {
            con_ok("remount: BOOTCOUNT is still %u", again);
            return;
        }
    }
    con_fail("remount: BOOTCOUNT did not survive");
}
