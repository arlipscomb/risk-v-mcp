#!/bin/sh
# Usage: tools/extract_blob.sh OBJECT START_SYMBOL END_SYMBOL OUTPUT
# Copies the bytes between two symbols of a relocatable object (both in .rodata, as in
# src/user_blobs.S) to a file. Uses $NM and $OBJCOPY (default: riscv64-elf-nm and objcopy).
set -e
obj=$1; start=$2; end=$3; out=$4
NM=${NM:-${CROSS:-riscv64-elf-}nm}
OBJCOPY=${OBJCOPY:-${CROSS:-riscv64-elf-}objcopy}
s=$($NM "$obj" | awk -v n="$start" '$3 == n { print $1 }')
e=$($NM "$obj" | awk -v n="$end" '$3 == n { print $1 }')
[ -n "$s" ] && [ -n "$e" ] || { echo "extract_blob: symbol not found" >&2; exit 1; }
s=$((0x$s)); e=$((0x$e))
tmp=$(mktemp)
$OBJCOPY -O binary -j .rodata "$obj" "$tmp"
dd if="$tmp" of="$out" bs=1 skip="$s" count=$((e - s)) status=none
rm -f "$tmp"
