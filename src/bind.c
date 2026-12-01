/* The binder. See bind.h. */

#include <stddef.h>
#include <stdint.h>

#include "bind.h"
#include "fs.h"
#include "load.h"
#include "pmm.h"
#include "loadimg.h"
#include "vm.h"

_Static_assert(BIND_LIB_BASE >= USER_STACK_TOP, "libraries must lie above the program's stack");
_Static_assert(BIND_LIB_BASE + IMAGE_MAX_LIBS * BIND_LIB_SPAN <= USER_TOP,
               "the libraries must fit in the user address space");
_Static_assert(RVCF_MAX_IMAGE % PAGE_SIZE == 0, "library slots are whole pages");

/* The library under examination, and the library it is being matched against.
 * Library files are read here one at a time and not kept. */
static uint8_t buf_module[LOAD_MAX_LIB] __attribute__((aligned(16)));
static uint8_t buf_target[LOAD_MAX_LIB] __attribute__((aligned(16)));

static char names[IMAGE_MAX_LIBS][FS_NAME_MAX + 1];
static uint8_t has_imports[IMAGE_MAX_LIBS];
static uint32_t lib_count;

static char message[160];

static int str_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static size_t str_length(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

/* Build an error message from up to four pieces, truncated to fit. */
static const char *say(const char *a, const char *b, const char *c, const char *d)
{
    const char *parts[4] = { a, b, c, d };
    size_t n = 0;

    for (int i = 0; i < 4; i++) {
        for (const char *s = parts[i]; s != NULL && *s != '\0'; s++) {
            if (n + 1 < sizeof message) {
                message[n++] = *s;
            }
        }
    }
    message[n] = '\0';
    return message;
}

static uint64_t lib_base(uint32_t index)
{
    return BIND_LIB_BASE + (uint64_t)index * BIND_LIB_SPAN;
}

static int find_lib(const char *name)
{
    for (uint32_t i = 0; i < lib_count; i++) {
        if (str_equal(names[i], name)) {
            return (int)i;
        }
    }
    return -1;
}

/* Add every library that f imports and we have not met yet. */
static const char *add_imports(const struct rvcf_file *f)
{
    for (uint32_t k = 0; k < f->hdr->imp_count; k++) {
        const char *name = rvcf_name(f, f->imps[k].lib_off);

        if (find_lib(name) >= 0) {
            continue;
        }
        if (str_length(name) > FS_NAME_MAX) {
            return "library name too long";
        }
        if (lib_count == IMAGE_MAX_LIBS) {
            return "too many libraries";
        }
        uint32_t i = lib_count++;
        size_t n = str_length(name);

        for (size_t c = 0; c <= n; c++) {
            names[i][c] = name[c];
        }
    }
    return NULL;
}

/* Fill in every import slot of module f, which is mapped at base. */
static const char *resolve(struct image *im, const struct rvcf_file *f, uint64_t base)
{
    int target_index = -1;
    struct rvcf_file target;

    for (uint32_t k = 0; k < f->hdr->imp_count; k++) {
        const struct rvcf_import *imp = &f->imps[k];
        const char *lib = rvcf_name(f, imp->lib_off);
        const char *entry = rvcf_name(f, imp->name_off);
        int li = find_lib(lib);

        if (li < 0) {
            return "internal error: library not found"; /* add_imports saw it */
        }
        if (li != target_index) {
            const char *problem = load_code_file(names[li], buf_target, sizeof buf_target,
                                                 RVCF_KIND_LIBRARY, &target);

            if (problem != NULL) {
                return say("library ", lib, ": ", problem);
            }
            target_index = li;
        }

        const struct rvcf_export *exp = rvcf_find_export(&target, entry);

        if (exp == NULL) {
            return say(lib, " has no entry ", entry, NULL);
        }
        if (exp->sig_hash != imp->sig_hash) {
            return say(lib, ".", entry,
                       ": signature mismatch (the caller was compiled against a different version)");
        }

        uint64_t pa = vm_translate(im->space, base + imp->slot);

        if (pa == 0) {
            return "internal error: import slot is not mapped";
        }
        *(uint64_t *)(uintptr_t)pa = lib_base((uint32_t)li) + exp->offset;
    }
    return NULL;
}

int bind_image(struct image *im, const struct rvcf_file *prog, const char **why)
{
    const char *unused;
    const char *problem;
    struct rvcf_file lib;

    if (why == NULL) {
        why = &unused;
    }
    lib_count = 0;

    problem = add_imports(prog);
    if (problem != NULL) {
        *why = problem;
        return -1;
    }

    /* Find and map every library, including those the libraries need. The
     * list grows as we go, so this visits each one exactly once. */
    for (uint32_t i = 0; i < lib_count; i++) {
        problem = load_code_file(names[i], buf_module, sizeof buf_module,
                                 RVCF_KIND_LIBRARY, &lib);
        if (problem != NULL) {
            *why = say("library ", names[i], ": ", problem);
            return -1;
        }
        if (image_map_file(im, &lib, lib_base(i)) != 0) {
            *why = "out of memory";
            return -1;
        }
        has_imports[i] = lib.hdr->imp_count != 0;
        problem = add_imports(&lib);
        if (problem != NULL) {
            *why = problem;
            return -1;
        }
    }

    /* Every library is in place; now point the imports at them. */
    problem = resolve(im, prog, USER_BASE);
    for (uint32_t i = 0; problem == NULL && i < lib_count; i++) {
        if (!has_imports[i]) {
            continue;
        }
        problem = load_code_file(names[i], buf_module, sizeof buf_module,
                                 RVCF_KIND_LIBRARY, &lib);
        if (problem != NULL) {
            problem = say("library ", names[i], ": ", problem);
        } else {
            problem = resolve(im, &lib, lib_base(i));
        }
    }
    if (problem != NULL) {
        *why = problem;
        return -1;
    }
    return 0;
}
