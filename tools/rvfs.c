/* rvfs: manage an RVFS disk image from the host.
 *
 * This links the kernel's own file system code (src/fs.c) and code file reader
 * (src/codefile.c); only the block driver is replaced, by one that reads and
 * writes an ordinary file. So an image made here is read by the kernel exactly
 * as it reads its own, and a code file is checked here by the same rvcf_open
 * the loader uses.
 *
 * Build with `make rvfs`; run as build/rvfs. Usage text is in usage().
 *
 * The compiler stamp: --stamp (and the stamp command) mark a code file as
 * produced by a trusted compiler, which is the only thing the loader accepts.
 * The host tool plays that trusted role. It stamps only code files that pass
 * rvcf_open, so it cannot be used to stamp garbage by accident. */

#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "blk.h"
#include "codefile.h"
#include "fs.h"

/* ---- the block driver, backed by a file ---- */

static FILE *image;
static uint64_t image_sectors;
static int image_ro;

int blk_init(void) { return image != NULL ? 0 : -1; }
uint64_t blk_sector_count(void) { return image_sectors; }
int blk_read_only(void) { return image_ro; }

int blk_read(uint64_t sector, void *buf, uint32_t count)
{
    if (image == NULL || count == 0 || count > BLK_MAX_SECTORS ||
        sector + count > image_sectors) {
        return -1;
    }
    if (fseeko(image, (off_t)(sector * BLK_SECTOR_SIZE), SEEK_SET) != 0) {
        return -1;
    }
    return fread(buf, BLK_SECTOR_SIZE, count, image) == count ? 0 : -1;
}

int blk_write(uint64_t sector, const void *buf, uint32_t count)
{
    if (image == NULL || image_ro || count == 0 || count > BLK_MAX_SECTORS ||
        sector + count > image_sectors) {
        return -1;
    }
    if (fseeko(image, (off_t)(sector * BLK_SECTOR_SIZE), SEEK_SET) != 0) {
        return -1;
    }
    return fwrite(buf, BLK_SECTOR_SIZE, count, image) == count ? 0 : -1;
}

/* ---- helpers ---- */

static int die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static int die(const char *fmt, ...)
{
    va_list ap;

    fputs("rvfs: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 1;
}

static void usage(void)
{
    fputs(
"usage: rvfs IMAGE COMMAND [ARGS]\n"
"\n"
"commands:\n"
"  format [-s MIB] [-n INODES]   create the file system (and the image file, MIB\n"
"                                MiB, default 4, if it does not exist); erases\n"
"                                all files; default 64 inodes\n"
"  ls                            list the files\n"
"  put [options] FILE [NAME]     store a host file; NAME defaults to FILE's base\n"
"                                name; replaces an existing file of that name\n"
"      -k code|text|data         kind; default: code if FILE is a code file,\n"
"                                else data\n"
"      -r N                      record size (default 0, a byte stream)\n"
"      --stamp                   mark a code file as compiler output\n"
"      --compiler                also give it the compiler attribute, so a job run\n"
"                                from it may stamp other files; needs --stamp\n"
"      --no-check                store a code file without validating it (for\n"
"                                testing the loader's refusals); not with --stamp\n"
"  get NAME [OUT]                copy a file out (to stdout if no OUT)\n"
"  rm NAME                       delete a file\n"
"  stamp NAME                    stamp a code file already on the image\n"
"  compiler NAME                 give a stamped code file the compiler attribute\n"
"  inspect NAME                  describe a code file on the image\n"
"\n"
"A stamped file loses its stamp, and the compiler attribute, whenever it is\n"
"rewritten, so put without --stamp over a stamped file leaves it unstamped.\n"
"Names the kernel's boot self-tests create and delete (BIN/TSTHELLO, BIN/RELOC,\n"
"BIN/BIND, LIB/PUTC, LIB/TWICE, ...) should not be used for your own files.\n",
        stderr);
}

static const char *kind_name(uint32_t kind)
{
    switch (kind) {
    case FS_KIND_DATA: return "data";
    case FS_KIND_TEXT: return "text";
    case FS_KIND_CODE: return "code";
    default: return "?";
    }
}

static int open_image(const char *path, int writable)
{
    struct stat st;

    if (stat(path, &st) != 0) {
        return die("%s: %s", path, strerror(errno));
    }
    image = fopen(path, writable ? "r+b" : "rb");
    if (image == NULL) {
        return die("%s: %s", path, strerror(errno));
    }
    image_ro = !writable;
    image_sectors = (uint64_t)st.st_size / BLK_SECTOR_SIZE;
    return 0;
}

static int mount_image(void)
{
    int r = fs_mount();

    if (r != FS_OK) {
        return die("the image has no usable file system (%s); run format",
                   fs_strerror(r));
    }
    return 0;
}

/* Read a whole host file into memory; the caller frees it. */
static uint8_t *slurp(const char *path, uint64_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data = NULL;
    long n;

    if (f == NULL) {
        die("%s: %s", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        die("%s: cannot get the size", path);
        fclose(f);
        return NULL;
    }
    /* 16-byte aligned, as rvcf_open needs 8. malloc gives that. */
    data = malloc(n > 0 ? (size_t)n : 1);
    if (data == NULL || fread(data, 1, (size_t)n, f) != (size_t)n) {
        die("%s: cannot read it", path);
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (uint64_t)n;
    return data;
}

/* Read a file from the image into memory; the caller frees it. */
static uint8_t *fetch(const char *name, int *ino_out, struct fs_info *info, int *err)
{
    int ino = fs_lookup(name);
    uint8_t *data;
    int r;

    *err = 1;
    if (ino < 0) {
        die("%s: %s", name, fs_strerror(ino));
        return NULL;
    }
    r = fs_stat(ino, info);
    if (r != FS_OK) {
        die("%s: %s", name, fs_strerror(r));
        return NULL;
    }
    data = malloc(info->size > 0 ? (size_t)info->size : 1);
    if (data == NULL) {
        die("out of memory");
        return NULL;
    }
    int64_t got = fs_read(ino, 0, data, info->size);
    if (got < 0 || (uint64_t)got != info->size) {
        die("%s: cannot read it from the image", name);
        free(data);
        return NULL;
    }
    *ino_out = ino;
    *err = 0;
    return data;
}

static int looks_like_code(const uint8_t *data, uint64_t size)
{
    uint32_t magic;

    if (size < sizeof magic) {
        return 0;
    }
    memcpy(&magic, data, sizeof magic);
    return magic == RVCF_MAGIC;
}

/* ---- commands ---- */

static int cmd_format(int argc, char **argv, const char *path)
{
    uint64_t mib = 4;
    uint32_t inodes = 64;
    struct stat st;

    for (int i = 0; i < argc; i++) {
        char *end;

        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            mib = strtoull(argv[++i], &end, 10);
            if (*end != '\0' || mib == 0 || mib > 4096) {
                return die("bad size (1 to 4096 MiB)");
            }
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            unsigned long v = strtoul(argv[++i], &end, 10);
            if (*end != '\0' || v == 0 || v > 65536) {
                return die("bad inode count (1 to 65536)");
            }
            inodes = (uint32_t)v;
        } else {
            return die("format: unexpected argument %s", argv[i]);
        }
    }

    if (stat(path, &st) != 0) {
        FILE *f = fopen(path, "wb");
        char zero[BLK_SECTOR_SIZE];

        if (f == NULL) {
            return die("%s: %s", path, strerror(errno));
        }
        memset(zero, 0, sizeof zero);
        for (uint64_t s = 0; s < mib * 1024 * 1024 / BLK_SECTOR_SIZE; s++) {
            if (fwrite(zero, sizeof zero, 1, f) != 1) {
                fclose(f);
                return die("%s: write failed", path);
            }
        }
        fclose(f);
    }
    if (open_image(path, 1) != 0) {
        return 1;
    }
    int r = fs_format(inodes);
    if (r != FS_OK) {
        return die("format failed: %s", fs_strerror(r));
    }
    r = fs_mount();
    if (r != FS_OK) {
        return die("the new file system will not mount: %s", fs_strerror(r));
    }
    printf("formatted %s: %u blocks of %u bytes, %u free\n", path, fs_total_blocks(),
           FS_BLOCK_SIZE, fs_free_blocks());
    return 0;
}

static void list_one(void *ctx, int ino, const struct fs_info *info)
{
    (void)ctx;
    (void)ino;
    printf("%-*s  %-4s  %8lu  %s", (int)FS_NAME_MAX, info->name, kind_name(info->kind),
           (unsigned long)info->size,
           info->kind != FS_KIND_CODE ? ""
           : (info->flags & FS_FLAG_COMPILER) ? "stamped, compiler"
           : (info->flags & FS_FLAG_STAMPED) ? "stamped" : "not stamped");
    if (info->record_size != 0) {
        printf("  record %u", info->record_size);
    }
    putchar('\n');
}

static int cmd_ls(void)
{
    int r = fs_list(list_one, NULL);

    if (r < 0) {
        return die("cannot list: %s", fs_strerror(r));
    }
    printf("%u of %u blocks free\n", fs_free_blocks(), fs_total_blocks());
    return 0;
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');

    return slash != NULL ? slash + 1 : path;
}

static int cmd_put(int argc, char **argv)
{
    const char *file = NULL, *name = NULL;
    int kind = -1, stamp = 0, check = 1, compiler = 0;
    uint32_t record = 0;

    for (int i = 0; i < argc; i++) {
        char *end;

        if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
            i++;
            kind = strcmp(argv[i], "code") == 0 ? FS_KIND_CODE
                 : strcmp(argv[i], "text") == 0 ? FS_KIND_TEXT
                 : strcmp(argv[i], "data") == 0 ? FS_KIND_DATA : -2;
            if (kind == -2) {
                return die("kind must be code, text or data");
            }
        } else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            unsigned long v = strtoul(argv[++i], &end, 10);
            if (*end != '\0' || v > 0xffffffffUL) {
                return die("bad record size");
            }
            record = (uint32_t)v;
        } else if (strcmp(argv[i], "--stamp") == 0) {
            stamp = 1;
        } else if (strcmp(argv[i], "--compiler") == 0) {
            compiler = 1;
        } else if (strcmp(argv[i], "--no-check") == 0) {
            check = 0;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            return die("put: unknown option %s", argv[i]);
        } else if (file == NULL) {
            file = argv[i];
        } else if (name == NULL) {
            name = argv[i];
        } else {
            return die("put: too many arguments");
        }
    }
    if (file == NULL) {
        return die("put: which file?");
    }
    if (name == NULL) {
        name = base_name(file);
    }
    if (stamp && !check) {
        return die("--stamp and --no-check cannot be used together");
    }
    if (compiler && !stamp) {
        return die("--compiler needs --stamp");
    }

    uint64_t size;
    uint8_t *data = slurp(file, &size);
    if (data == NULL) {
        return 1;
    }
    if (kind < 0) {
        kind = looks_like_code(data, size) ? FS_KIND_CODE : FS_KIND_DATA;
    }
    if (stamp && kind != FS_KIND_CODE) {
        free(data);
        return die("--stamp applies only to code files");
    }
    if (size > FS_MAX_FILE_SIZE) {
        free(data);
        return die("%s is %lu bytes; the largest file is %lu", file, (unsigned long)size,
                   (unsigned long)FS_MAX_FILE_SIZE);
    }
    if (kind == FS_KIND_CODE && check) {
        struct rvcf_file f;
        const char *why = rvcf_open(data, size, &f);

        if (why != NULL) {
            free(data);
            return die("%s is not a valid code file: %s", file, why);
        }
    }

    /* Replace any existing file of that name, but only after everything that
     * could reject the input has passed, so a bad put never destroys one. */
    if (fs_lookup(name) >= 0) {
        int r = fs_remove(name);
        if (r != FS_OK) {
            free(data);
            return die("cannot replace %s: %s", name, fs_strerror(r));
        }
    }
    int ino = fs_create(name, (uint32_t)kind, record);
    if (ino < 0) {
        free(data);
        return die("%s: %s", name, fs_strerror(ino));
    }
    int64_t wrote = size > 0 ? fs_write(ino, 0, data, size) : 0;
    free(data);
    if (wrote < 0 || (uint64_t)wrote != size) {
        fs_remove(name); /* do not leave half a file behind */
        return die("%s: the image is full or the write failed", name);
    }
    if (stamp) {
        int r = fs_stamp(ino);
        if (r != FS_OK) {
            return die("%s: cannot stamp: %s", name, fs_strerror(r));
        }
        if (compiler) {
            r = fs_set_compiler(ino);
            if (r != FS_OK) {
                return die("%s: cannot set the compiler attribute: %s", name, fs_strerror(r));
            }
        }
    }
    printf("stored %s: %s, %lu bytes%s%s\n", name, kind_name((uint32_t)kind),
           (unsigned long)size, stamp ? ", stamped" : "", compiler ? ", compiler" : "");
    return 0;
}

static int cmd_get(int argc, char **argv)
{
    struct fs_info info;
    int ino, err;

    if (argc < 1 || argc > 2) {
        return die("get: NAME [OUT]");
    }
    uint8_t *data = fetch(argv[0], &ino, &info, &err);
    if (data == NULL) {
        return 1;
    }
    FILE *out = argc == 2 ? fopen(argv[1], "wb") : stdout;
    if (out == NULL) {
        free(data);
        return die("%s: %s", argv[1], strerror(errno));
    }
    int ok = fwrite(data, 1, (size_t)info.size, out) == info.size;
    if (argc == 2) {
        ok = fclose(out) == 0 && ok;
    }
    free(data);
    return ok ? 0 : die("write failed");
}

static int cmd_rm(int argc, char **argv)
{
    if (argc != 1) {
        return die("rm: NAME");
    }
    int r = fs_remove(argv[0]);

    return r == FS_OK ? 0 : die("%s: %s", argv[0], fs_strerror(r));
}

static int cmd_stamp(int argc, char **argv)
{
    struct fs_info info;
    struct rvcf_file f;
    int ino, err;

    if (argc != 1) {
        return die("stamp: NAME");
    }
    uint8_t *data = fetch(argv[0], &ino, &info, &err);
    if (data == NULL) {
        return 1;
    }
    const char *why = info.kind != FS_KIND_CODE ? "not a code file"
                                                : rvcf_open(data, info.size, &f);
    free(data);
    if (why != NULL) {
        return die("%s will not be stamped: %s", argv[0], why);
    }
    int r = fs_stamp(ino);

    return r == FS_OK ? (printf("stamped %s\n", argv[0]), 0)
                      : die("%s: %s", argv[0], fs_strerror(r));
}

static int cmd_compiler(int argc, char **argv)
{
    int ino;

    if (argc != 1) {
        return die("compiler: NAME");
    }
    ino = fs_lookup(argv[0]);
    if (ino < 0) {
        return die("%s: %s", argv[0], fs_strerror(ino));
    }
    int r = fs_set_compiler(ino);

    return r == FS_OK ? (printf("%s now has the compiler attribute\n", argv[0]), 0)
                      : die("%s: only a stamped code file can be a compiler (%s)", argv[0],
                            fs_strerror(r));
}

static int cmd_inspect(int argc, char **argv)
{
    struct fs_info info;
    struct rvcf_file f;
    int ino, err;

    if (argc != 1) {
        return die("inspect: NAME");
    }
    uint8_t *data = fetch(argv[0], &ino, &info, &err);
    if (data == NULL) {
        return 1;
    }
    if (info.kind != FS_KIND_CODE) {
        free(data);
        return die("%s is not a code file", argv[0]);
    }
    const char *why = rvcf_open(data, info.size, &f);
    if (why != NULL) {
        free(data);
        return die("%s is not a valid code file: %s", argv[0], why);
    }
    const struct rvcf_header *h = f.hdr;

    printf("%s: %s, %lu bytes, %s\n", argv[0],
           h->kind == RVCF_KIND_PROGRAM ? "program" : "library", (unsigned long)info.size,
           (info.flags & FS_FLAG_STAMPED) ? "stamped (the loader will accept it)"
                                          : "NOT stamped (the loader will refuse it)");
    if ((info.flags & FS_FLAG_COMPILER) != 0) {
        printf("  compiler: jobs started from it may stamp other files\n");
    }
    if (h->kind == RVCF_KIND_PROGRAM) {
        printf("  entry 0x%lx, stack %u bytes\n", (unsigned long)h->entry,
               h->stack_size != 0 ? h->stack_size : RVCF_PAGE);
    }
    printf("  image %u bytes, %u relocation(s)\n", h->image_size, h->rel_count);
    for (uint32_t i = 0; i < h->seg_count; i++) {
        const struct rvcf_segment *s = &f.segs[i];

        printf("  segment %u: at 0x%05x, %u bytes (%u stored), %c%c%c\n", i, s->vaddr, s->memsz,
               s->filesz, "-r"[(s->flags & RVCF_SEG_R) != 0], "-w"[(s->flags & RVCF_SEG_W) != 0],
               "-x"[(s->flags & RVCF_SEG_X) != 0]);
    }
    for (uint32_t i = 0; i < h->exp_count; i++) {
        printf("  exports %s at 0x%x  signature %016lx\n", rvcf_name(&f, f.exps[i].name_off),
               f.exps[i].offset, (unsigned long)f.exps[i].sig_hash);
    }
    for (uint32_t i = 0; i < h->imp_count; i++) {
        printf("  imports %s.%s  signature %016lx  slot 0x%x\n", rvcf_name(&f, f.imps[i].lib_off),
               rvcf_name(&f, f.imps[i].name_off), (unsigned long)f.imps[i].sig_hash,
               f.imps[i].slot);
    }
    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 2;
    }
    const char *path = argv[1], *cmd = argv[2];
    char **args = argv + 3;
    int nargs = argc - 3;

    if (strcmp(cmd, "format") == 0) {
        return cmd_format(nargs, args, path);
    }

    int writable = strcmp(cmd, "put") == 0 || strcmp(cmd, "rm") == 0 ||
                   strcmp(cmd, "stamp") == 0 || strcmp(cmd, "compiler") == 0;
    int known = writable || strcmp(cmd, "ls") == 0 || strcmp(cmd, "get") == 0 ||
                strcmp(cmd, "inspect") == 0;

    if (!known) {
        usage();
        return 2;
    }
    if (open_image(path, writable) != 0 || mount_image() != 0) {
        return 1;
    }
    if (strcmp(cmd, "ls") == 0) {
        return nargs == 0 ? cmd_ls() : die("ls takes no arguments");
    }
    if (strcmp(cmd, "put") == 0) {
        return cmd_put(nargs, args);
    }
    if (strcmp(cmd, "get") == 0) {
        return cmd_get(nargs, args);
    }
    if (strcmp(cmd, "rm") == 0) {
        return cmd_rm(nargs, args);
    }
    if (strcmp(cmd, "stamp") == 0) {
        return cmd_stamp(nargs, args);
    }
    if (strcmp(cmd, "compiler") == 0) {
        return cmd_compiler(nargs, args);
    }
    return cmd_inspect(nargs, args);
}
