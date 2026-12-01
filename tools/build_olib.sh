#!/bin/sh
# Build the Oberon library (Kernel and the modules in oberon/lib) and any Oberon programs
# into code files, and optionally store them on a disk image.
#
# usage: tools/build_olib.sh OBC OUTDIR [PROGRAM.mod ...]
#
# Writes OUTDIR/Name.rvcf and OUTDIR/Name.sym for Kernel, Strings, Reals, Out, In, Math, Files and every
# PROGRAM. A module must be stored on the disk under its module name (that is how a program
# names the libraries it imports), so with RVFS and IMAGE set in the environment each library
# is put there as Kernel, Strings, ... and each program as BIN/NAME (upper case), all stamped.
set -eu

OBC=${1:?usage: build_olib.sh OBC OUTDIR [PROGRAM.mod ...]}
OUT=${2:?usage: build_olib.sh OBC OUTDIR [PROGRAM.mod ...]}
shift 2
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LIBS="Strings Reals Out In Math Files"

mkdir -p "$OUT"
"$OBC" --kernel "$OUT" >/dev/null
for m in $LIBS; do
    cp "$ROOT/oberon/lib/$m.mod" "$OUT/$m.mod"
    "$OBC" --compile --lib "$OUT/$m.mod" >/dev/null
done
PROGS=""
for p in "$@"; do
    name=$(basename "$p" .mod)
    cp "$p" "$OUT/$name.mod"
    "$OBC" --compile "$OUT/$name.mod" >/dev/null
    PROGS="$PROGS $name"
done
echo "built in $OUT: Kernel $LIBS$PROGS"

if [ -n "${RVFS:-}" ] && [ -n "${IMAGE:-}" ]; then
    for m in Kernel $LIBS; do
        "$RVFS" "$IMAGE" put --stamp "$OUT/$m.rvcf" "$m"
    done
    for name in $PROGS; do
        upper=$(printf '%s' "$name" | tr 'a-z' 'A-Z')
        "$RVFS" "$IMAGE" put --stamp "$OUT/$name.rvcf" "BIN/$upper"
    done
fi
