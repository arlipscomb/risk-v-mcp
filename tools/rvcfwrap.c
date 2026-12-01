/* rvcfwrap: turn a linked RV64 ELF executable into an RVCF code file.
 *
 * Link the program or library with tools/user.ld (at address 0, a text segment
 * and a data segment), then:
 *
 *   rvcfwrap -o prog.rvcf prog.elf [options]
 *
 * See usage() for the options. The tool reads the ELF program headers (one
 * code file segment per loadable segment, with .bss as the zero-filled tail),
 * looks symbols up in the ELF symbol table for exports, imports and the entry
 * point, and copies the .rvcf_reloc section into the relocation table. The
 * result is checked with the kernel's own rvcf_open before it is written, so a
 * file this tool writes is one the loader will accept (given the stamp, which
 * rvfs adds).
 *
 * Notes on what is and is not checked here:
 *  - Signatures are text you supply (for example "Put(char):char"); the tool
 *    hashes them and cannot know whether they describe the code. A real
 *    compiler derives them from the source.
 *  - Absolute addresses in data (a .quad holding a label) work only if listed
 *    in .rvcf_reloc; one that is not listed is left unrelocated and will point
 *    at the wrong place. */

#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codefile.h"

/* ---- the parts of ELF64 this tool reads ---- */

struct elf_ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf_phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

struct elf_shdr {
    uint32_t name, type;
    uint64_t flags, addr, offset, size;
    uint32_t link, info;
    uint64_t addralign, entsize;
};

struct elf_sym {
    uint32_t name;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
};

#define PT_LOAD    1
#define PF_X       1
#define PF_W       2
#define SHT_SYMTAB 2
#define EM_RISCV   243

static int die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static int die(const char *fmt, ...)
{
    va_list ap;

    fputs("rvcfwrap: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 1;
}

static void usage(void)
{
    fputs(
"usage: rvcfwrap -o OUT.rvcf IN.elf [options]\n"
"\n"
"  --library                 build a library (default: a program)\n"
"  --entry SYMBOL            program entry point (default: the ELF entry)\n"
"  --stack BYTES             stack size for a program (default: one page)\n"
"  --export NAME SYMBOL SIG  export the code at SYMBOL as NAME with the\n"
"                            signature text SIG (repeatable)\n"
"  --import LIB NAME SIG SLOTSYMBOL\n"
"                            import entry NAME of library file LIB, compiled\n"
"                            against signature SIG; the 8-byte slot at\n"
"                            SLOTSYMBOL (in .data or .bss) receives its address\n"
"                            (repeatable)\n"
"\n"
"Link with tools/user.ld. Words in .data that hold addresses must be listed in\n"
"a .rvcf_reloc section (see user.ld).\n",
        stderr);
}

/* ---- reading the ELF file ---- */

static uint8_t *elf;
static uint64_t elf_size;

static int in_file(uint64_t off, uint64_t len)
{
    return off <= elf_size && len <= elf_size - off;
}

static const struct elf_sym *symtab;
static uint64_t sym_count;
static const char *strtab;
static uint64_t strtab_size;

/* A NUL-terminated string at off in a table of size bytes equals name. */
static int table_string_is(const char *table, uint64_t size, uint64_t off, const char *name)
{
    if (off >= size) {
        return 0;
    }
    size_t room = (size_t)(size - off);

    if (strnlen(table + off, room) == room) {
        return 0; /* not terminated inside the table */
    }
    return strcmp(table + off, name) == 0;
}

/* Look up a defined symbol; returns 1 and its value, or 0. */
static int find_symbol(const char *name, uint64_t *value)
{
    for (uint64_t i = 0; i < sym_count; i++) {
        if (symtab[i].shndx != 0 && table_string_is(strtab, strtab_size, symtab[i].name, name)) {
            *value = symtab[i].value;
            return 1;
        }
    }
    return 0;
}

static uint8_t *read_all(const char *path, uint64_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long n;

    if (f == NULL) {
        die("%s: cannot open", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        die("%s: cannot get the size", path);
        fclose(f);
        return NULL;
    }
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

static int parse_u32(const char *s, uint32_t *out)
{
    char *end;
    unsigned long v = strtoul(s, &end, 0);

    if (*s == '\0' || *end != '\0' || v > 0xffffffffUL) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

int main(int argc, char **argv)
{
    const char *out_path = NULL, *in_path = NULL, *entry_symbol = NULL;
    uint16_t kind = RVCF_KIND_PROGRAM;
    uint32_t stack = 0;
    struct rvcf_build_export *exps = calloc((size_t)argc, sizeof *exps);
    struct rvcf_build_import *imps = calloc((size_t)argc, sizeof *imps);
    const char **export_syms = calloc((size_t)argc, sizeof *export_syms);
    const char **import_syms = calloc((size_t)argc, sizeof *import_syms);
    uint32_t nexp = 0, nimp = 0;
    uint16_t probe = 1;

    if (exps == NULL || imps == NULL || export_syms == NULL || import_syms == NULL) {
        return die("out of memory");
    }
    if (*(uint8_t *)&probe != 1) {
        return die("this tool needs a little-endian host");
    }

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "-o") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(a, "--library") == 0) {
            kind = RVCF_KIND_LIBRARY;
        } else if (strcmp(a, "--entry") == 0 && i + 1 < argc) {
            entry_symbol = argv[++i];
        } else if (strcmp(a, "--stack") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &stack) != 0 || stack > RVCF_MAX_STACK) {
                return die("bad --stack (0 to %u)", RVCF_MAX_STACK);
            }
        } else if (strcmp(a, "--export") == 0 && i + 3 < argc) {
            exps[nexp].name = argv[i + 1];
            export_syms[nexp] = argv[i + 2];
            exps[nexp].signature = argv[i + 3];
            nexp++;
            i += 3;
        } else if (strcmp(a, "--import") == 0 && i + 4 < argc) {
            imps[nimp].lib = argv[i + 1];
            imps[nimp].name = argv[i + 2];
            imps[nimp].signature = argv[i + 3];
            import_syms[nimp] = argv[i + 4];
            nimp++;
            i += 4;
        } else if (a[0] == '-' && a[1] != '\0') {
            usage();
            return 2;
        } else if (in_path == NULL) {
            in_path = a;
        } else {
            usage();
            return 2;
        }
    }
    if (out_path == NULL || in_path == NULL) {
        usage();
        return 2;
    }
    if (nexp > RVCF_MAX_EXPORTS || nimp > RVCF_MAX_IMPORTS) {
        return die("too many exports or imports");
    }
    if (kind == RVCF_KIND_LIBRARY && entry_symbol != NULL) {
        return die("a library has no entry point (--entry with --library)");
    }
    if (kind == RVCF_KIND_LIBRARY && stack != 0) {
        return die("a library has no stack of its own (--stack with --library)");
    }

    elf = read_all(in_path, &elf_size);
    if (elf == NULL) {
        return 1;
    }

    /* ELF header */
    struct elf_ehdr eh;

    if (elf_size < sizeof eh) {
        return die("%s is not an ELF file", in_path);
    }
    memcpy(&eh, elf, sizeof eh);
    if (memcmp(eh.ident, "\x7f" "ELF", 4) != 0) {
        return die("%s is not an ELF file", in_path);
    }
    if (eh.ident[4] != 2 || eh.ident[5] != 1) {
        return die("%s is not a 64-bit little-endian ELF file", in_path);
    }
    if (eh.machine != EM_RISCV) {
        return die("%s is not a RISC-V ELF file", in_path);
    }
    if (eh.phentsize != sizeof(struct elf_phdr) || eh.shentsize != sizeof(struct elf_shdr) ||
        !in_file(eh.phoff, (uint64_t)eh.phnum * sizeof(struct elf_phdr)) ||
        !in_file(eh.shoff, (uint64_t)eh.shnum * sizeof(struct elf_shdr))) {
        return die("%s has damaged ELF tables", in_path);
    }

    /* Symbols, and the relocation list. */
    const struct elf_shdr *sh = (const struct elf_shdr *)(elf + eh.shoff);
    const uint32_t *rel_list = NULL;
    uint64_t rel_count = 0;

    for (uint32_t i = 0; i < eh.shnum; i++) {
        if (sh[i].type == SHT_SYMTAB) {
            if (sh[i].link >= eh.shnum || !in_file(sh[i].offset, sh[i].size) ||
                !in_file(sh[sh[i].link].offset, sh[sh[i].link].size)) {
                return die("%s has a damaged symbol table", in_path);
            }
            symtab = (const struct elf_sym *)(elf + sh[i].offset);
            sym_count = sh[i].size / sizeof(struct elf_sym);
            strtab = (const char *)(elf + sh[sh[i].link].offset);
            strtab_size = sh[sh[i].link].size;
        }
    }
    if (eh.shstrndx < eh.shnum && in_file(sh[eh.shstrndx].offset, sh[eh.shstrndx].size)) {
        const char *names = (const char *)(elf + sh[eh.shstrndx].offset);
        uint64_t names_size = sh[eh.shstrndx].size;

        for (uint32_t i = 0; i < eh.shnum; i++) {
            if (table_string_is(names, names_size, sh[i].name, ".rvcf_reloc")) {
                if (!in_file(sh[i].offset, sh[i].size) || sh[i].size % 4 != 0) {
                    return die("the .rvcf_reloc section is damaged");
                }
                rel_list = (const uint32_t *)(elf + sh[i].offset);
                rel_count = sh[i].size / 4;
            }
        }
    }
    if (rel_count > RVCF_MAX_RELOCS) {
        return die("too many relocations");
    }
    if (symtab == NULL && (nexp != 0 || nimp != 0 || entry_symbol != NULL)) {
        return die("%s has no symbol table (was it stripped?)", in_path);
    }

    /* Loadable segments */
    struct rvcf_build_segment segs[RVCF_MAX_SEGMENTS];
    uint32_t nseg = 0;
    uint64_t image_end = 0, total_file = 0;
    const struct elf_phdr *ph = (const struct elf_phdr *)(elf + eh.phoff);

    for (uint32_t i = 0; i < eh.phnum; i++) {
        if (ph[i].type != PT_LOAD || ph[i].memsz == 0) {
            continue; /* not loaded, or an empty segment (a library has no data) */
        }
        if (nseg == RVCF_MAX_SEGMENTS) {
            return die("more than %u loadable segments", RVCF_MAX_SEGMENTS);
        }
        if ((ph[i].flags & PF_W) != 0 && (ph[i].flags & PF_X) != 0) {
            return die("segment %u is both writable and executable; the loader refuses that", i);
        }
        if ((ph[i].vaddr & (RVCF_PAGE - 1)) != 0) {
            return die("segment %u starts at 0x%lx, which is not page aligned (link with "
                       "tools/user.ld)", i, (unsigned long)ph[i].vaddr);
        }
        if (ph[i].vaddr + ph[i].memsz > RVCF_MAX_IMAGE) {
            return die("segment %u ends at 0x%lx, beyond the largest image (0x%x)", i,
                       (unsigned long)(ph[i].vaddr + ph[i].memsz), RVCF_MAX_IMAGE);
        }
        if (ph[i].filesz > ph[i].memsz || !in_file(ph[i].offset, ph[i].filesz)) {
            return die("segment %u has damaged sizes", i);
        }
        segs[nseg].vaddr = (uint32_t)ph[i].vaddr;
        segs[nseg].memsz = (uint32_t)ph[i].memsz;
        segs[nseg].flags = RVCF_SEG_R | ((ph[i].flags & PF_W) ? RVCF_SEG_W : 0) |
                           ((ph[i].flags & PF_X) ? RVCF_SEG_X : 0);
        segs[nseg].data = elf + ph[i].offset;
        segs[nseg].filesz = (uint32_t)ph[i].filesz;
        total_file += ph[i].filesz;
        if (ph[i].vaddr + ph[i].memsz > image_end) {
            image_end = ph[i].vaddr + ph[i].memsz;
        }
        nseg++;
    }
    if (nseg == 0) {
        return die("%s has no loadable segments", in_path);
    }

    /* Symbols to addresses */
    uint64_t entry = 0;

    if (kind == RVCF_KIND_PROGRAM) {
        entry = eh.entry;
        if (entry_symbol != NULL && !find_symbol(entry_symbol, &entry)) {
            return die("entry symbol %s not found", entry_symbol);
        }
    }
    for (uint32_t i = 0; i < nexp; i++) {
        uint64_t v;

        if (!find_symbol(export_syms[i], &v)) {
            return die("export %s: symbol %s not found", exps[i].name, export_syms[i]);
        }
        if (v > 0xffffffffULL) {
            return die("export %s: address out of range", exps[i].name);
        }
        exps[i].offset = (uint32_t)v;
    }
    for (uint32_t i = 0; i < nimp; i++) {
        uint64_t v;

        if (!find_symbol(import_syms[i], &v)) {
            return die("import %s.%s: slot symbol %s not found", imps[i].lib, imps[i].name,
                       import_syms[i]);
        }
        if (v > 0xffffffffULL) {
            return die("import %s.%s: slot address out of range", imps[i].lib, imps[i].name);
        }
        imps[i].slot = (uint32_t)v;
    }

    struct rvcf_build_spec spec = {
        .kind = kind,
        .entry = entry,
        .image_size = (uint32_t)((image_end + RVCF_PAGE - 1) & ~(uint64_t)(RVCF_PAGE - 1)),
        .stack_size = stack,
        .segs = segs, .seg_count = nseg,
        .exps = exps, .exp_count = nexp,
        .imps = imps, .imp_count = nimp,
        .rels = rel_list, .rel_count = (uint32_t)rel_count,
    };

    uint64_t cap = 65536 + total_file + 512ULL * (nexp + nimp) + 4 * rel_count;
    uint8_t *out = aligned_alloc(16, (cap + 15) & ~15ULL);

    if (out == NULL) {
        return die("out of memory");
    }
    int64_t n = rvcf_build(&spec, out, cap);

    if (n < 0) {
        return die("could not lay out the code file");
    }
    struct rvcf_file check;
    const char *why = rvcf_open(out, (uint64_t)n, &check);

    if (why != NULL) {
        return die("the result is not a valid code file: %s", why);
    }

    FILE *f = fopen(out_path, "wb");

    if (f == NULL || fwrite(out, 1, (size_t)n, f) != (size_t)n || fclose(f) != 0) {
        return die("%s: cannot write it", out_path);
    }
    printf("wrote %s: %s, %ld bytes, %u segment%s, %u export%s, %u import%s, %lu relocation%s",
           out_path, kind == RVCF_KIND_PROGRAM ? "program" : "library", (long)n, nseg,
           nseg == 1 ? "" : "s", nexp, nexp == 1 ? "" : "s", nimp, nimp == 1 ? "" : "s",
           (unsigned long)rel_count, rel_count == 1 ? "" : "s");
    if (kind == RVCF_KIND_PROGRAM) {
        printf(", entry 0x%lx", (unsigned long)entry);
    }
    putchar('\n');
    return 0;
}
