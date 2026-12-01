#!/bin/sh
# Assemble, link and wrap the programs in examples/ into code files.
#
# usage: tools/build_examples.sh OUTDIR [RVCFWRAP]
#
# Uses the RISC-V cross compiler named by $CROSS (default riscv64-elf-), or
# clang with ld.lld if there is no such compiler. Writes OUTDIR/hello.rvcf,
# OUTDIR/shout.rvcf and OUTDIR/useshout.rvcf. Exits 3 if no toolchain is found.
#
# For testing: LDSCRIPT=file uses another linker script, and ONLY=name builds
# just that example (hello, shout or useshout).
set -eu

OUT=${1:?usage: build_examples.sh OUTDIR [RVCFWRAP]}
WRAP=${2:-build/rvcfwrap}
CROSS=${CROSS:-riscv64-elf-}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LDSCRIPT=${LDSCRIPT:-$ROOT/tools/user.ld}
ONLY=${ONLY:-}
ARCH="-march=rv64imac_zicsr_zifencei -mabi=lp64 -mno-relax"

if command -v "${CROSS}gcc" >/dev/null 2>&1; then
    # link NAME ENTRYSYMBOL: assemble examples/NAME.S, link with user.ld
    link() {
        "${CROSS}gcc" $ARCH -nostdlib -static -ffreestanding -Wl,--no-relax \
            -Wl,-e,"$2" -T "$LDSCRIPT" -o "$OUT/$1.elf" "$ROOT/examples/$1.S"
    }
elif command -v clang >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    link() {
        clang --target=riscv64-unknown-elf $ARCH -nostdlib -ffreestanding -fuse-ld=lld \
            -Wl,--no-relax -Wl,-e,"$2" -Wl,-T,"$LDSCRIPT" \
            -o "$OUT/$1.elf" "$ROOT/examples/$1.S"
    }
else
    echo "build_examples: no RISC-V toolchain (${CROSS}gcc, or clang with ld.lld)" >&2
    exit 3
fi

mkdir -p "$OUT"

want() { [ -z "$ONLY" ] || [ "$ONLY" = "$1" ]; }

if want hello; then
    link hello _start
    "$WRAP" -o "$OUT/hello.rvcf" "$OUT/hello.elf" --stack 4096
fi

if want shout; then
    link shout Shout
    "$WRAP" --library -o "$OUT/shout.rvcf" "$OUT/shout.elf" --export Shout Shout "Shout(char)"
fi

if want useshout; then
    link useshout _start
    "$WRAP" -o "$OUT/useshout.rvcf" "$OUT/useshout.elf" \
        --import LIB/SHOUT Shout "Shout(char)" shout_slot
fi
