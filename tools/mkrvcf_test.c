/* Writes sample code files for the rvfs test (not part of the kernel):
 *   good.rvcf  a valid program      lib.rvcf  a valid library
 *   bad.rvcf   a program with a corrupted magic number */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "codefile.h"

static uint8_t buf[8192] __attribute__((aligned(16)));

static int write_file(const char *path, int64_t n)
{
    FILE *f = fopen(path, "wb");

    if (n <= 0 || f == NULL || fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "cannot write %s\n", path);
        return 1;
    }
    return fclose(f) != 0;
}

static int64_t build(uint16_t kind)
{
    static const uint8_t code[32] = { 0x13, 0, 0, 0 };
    struct rvcf_build_segment seg = { 0, sizeof code, RVCF_SEG_R | RVCF_SEG_X, code, sizeof code };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    struct rvcf_build_spec spec = {
        .kind = kind, .entry = 0, .image_size = RVCF_PAGE,
        .segs = &seg, .seg_count = 1, .exps = &exp, .exp_count = 1,
    };
    return rvcf_build(&spec, buf, sizeof buf);
}

int main(void)
{
    int64_t n = build(RVCF_KIND_PROGRAM);

    if (write_file("good.rvcf", n)) {
        return 1;
    }
    buf[0] ^= 0xff;
    if (write_file("bad.rvcf", n)) {
        return 1;
    }
    return write_file("lib.rvcf", build(RVCF_KIND_LIBRARY));
}
