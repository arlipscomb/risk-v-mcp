#!/bin/sh
# Compile, link and wrap the C user programs in user/ into code files.
#
# usage: tools/build_user.sh OUTDIR [RVCFWRAP]
#
# Writes OUTDIR/sh.rvcf (the shell). Uses the RISC-V cross compiler named by
# $CROSS (default riscv64-elf-), or clang with ld.lld if there is none. Exits 3
# if no toolchain is found, 4 if the code would need relocations that a code
# file cannot describe (see below).
#
# A code file is linked at address 0 and the loader adds the load address to
# the words listed in its relocation table. A C compiler makes such words for
# static data that holds an address: a table of strings or of functions, a
# switch compiled to a jump table. rvcfwrap is not told about them, so the
# program would crash. This script looks for them in the object files and
# refuses to go on. Code that uses only local variables, string literals in
# expressions and calls is fine.
set -eu

OUT=${1:?usage: build_user.sh OUTDIR [RVCFWRAP]}
WRAP=${2:-build/rvcfwrap}
CROSS=${CROSS:-riscv64-elf-}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LDSCRIPT=${LDSCRIPT:-$ROOT/tools/user.ld}
ARCH="-march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax"
COMMON="-ffreestanding -fno-pic -fno-jump-tables -fno-builtin -fno-asynchronous-unwind-tables -fno-stack-protector -Os -Wall -Wextra -Werror -I$ROOT/src -I$ROOT/user"
SRCS="sh ulib shline rt"

if command -v "${CROSS}gcc" >/dev/null 2>&1; then
    # GCC also turns a switch (or a chain of ?:) that picks a string into a table
    # of pointers; -fno-jump-tables does not stop that, this does.
    cc() { "${CROSS}gcc" $ARCH $COMMON -fno-tree-switch-conversion "$@"; }
    link() { "${CROSS}gcc" $ARCH -nostdlib -static -Wl,--no-relax -Wl,-e,_start -T "$LDSCRIPT" "$@"; }
    if command -v "${CROSS}readelf" >/dev/null 2>&1; then READELF="${CROSS}readelf"; else READELF=readelf; fi
elif command -v clang >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    cc() { clang --target=riscv64-unknown-elf $ARCH $COMMON "$@"; }
    link() { clang --target=riscv64-unknown-elf $ARCH -nostdlib -fuse-ld=lld -Wl,--no-relax \
                 -Wl,-e,_start -Wl,-T,"$LDSCRIPT" "$@"; }
    READELF=llvm-readelf
else
    echo "build_user: no RISC-V toolchain (${CROSS}gcc, or clang with ld.lld)" >&2
    exit 3
fi

mkdir -p "$OUT/obj"
OBJS="$OUT/obj/start.o"
cc -c -o "$OUT/obj/start.o" "$ROOT/user/start.S"
for s in $SRCS; do
    cc -c -o "$OUT/obj/$s.o" "$ROOT/user/$s.c"
    OBJS="$OBJS $OUT/obj/$s.o"
done

# Absolute address relocations in the object files (debug sections excepted).
bad=$(for o in $OBJS; do
    "$READELF" -r "$o" | awk -v f="$o" '
        /^Relocation section/ { sect = $3; next }
        sect ~ /debug|eh_frame/ { next }
        $3 == "R_RISCV_64" || $3 == "R_RISCV_32" || $3 == "R_RISCV_HI20" ||
        $3 == "R_RISCV_LO12_I" || $3 == "R_RISCV_LO12_S" {
            print f ": " sect ": " $3 " " $5
        }'
done)
if [ -n "$bad" ]; then
    echo "build_user: this code holds addresses in static data, which a code file cannot relocate:" >&2
    echo "$bad" >&2
    echo "Use local variables or if/else chains instead of static tables of pointers." >&2
    exit 4
fi

# shellcheck disable=SC2086
link -o "$OUT/sh.elf" $OBJS
"$WRAP" -o "$OUT/sh.rvcf" "$OUT/sh.elf" --stack 16384
