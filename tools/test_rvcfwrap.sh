#!/bin/sh
# End-to-end test of rvcfwrap: assemble and link the examples, wrap them, store
# them with rvfs, and check what comes out. Skipped (exit 0) if there is no
# RISC-V toolchain. Run by `make hosttest`.
# usage: test_rvcfwrap.sh RVCFWRAP RVFS
set -u
absolute() { (cd "$(dirname "$1")" && printf '%s/%s' "$(pwd)" "$(basename "$1")"); }
WRAP=$(absolute "$1")
RVFS=$(absolute "$2")
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=$(mktemp -d "${TMPDIR:-/tmp}/rvcfwrap_test.XXXXXX") || exit 1
trap 'rm -rf "$DIR"' EXIT
cd "$DIR" || exit 1
fails=0

fail()     { echo "FAIL: $1"; fails=$((fails + 1)); }
must()     { desc=$1; shift; "$@" >out.txt 2>err.txt || fail "$desc (exit $?): $(cat err.txt)"; }
mustfail() { desc=$1; shift; if "$@" >out.txt 2>err.txt; then fail "$desc: should have failed"; fi; }
has()      { grep -q -- "$2" "$1" || fail "$3: expected \"$2\" in: $(cat "$1")"; }

sh "$ROOT/tools/build_examples.sh" ex "$WRAP" >build.txt 2>&1
status=$?
if [ $status -eq 3 ]; then
    echo "rvcfwrap test: skipped (no RISC-V toolchain)"
    exit 0
fi
[ $status -eq 0 ] || { echo "FAIL: building the examples: $(cat build.txt)"; exit 1; }

# the three files exist and the tool said what it made
has build.txt "hello.rvcf: program, .* 2 segments, 0 exports, 0 imports, 1 relocation, entry 0x0" "hello summary"
has build.txt "shout.rvcf: library, .* 1 segment, 1 export, 0 imports, 0 relocations" "shout summary"
has build.txt "useshout.rvcf: program, .* 1 import" "useshout summary"

# store them and read them back the way the kernel will
must "format" "$RVFS" disk.img format -s 1
must "put hello" "$RVFS" disk.img put --stamp ex/hello.rvcf DEMO/HELLO
must "put lib" "$RVFS" disk.img put --stamp ex/shout.rvcf LIB/SHOUT
must "put useshout" "$RVFS" disk.img put --stamp ex/useshout.rvcf DEMO/USESHOUT

must "inspect hello" "$RVFS" disk.img inspect DEMO/HELLO
has out.txt "program" "hello kind"
has out.txt "stack 4096" "hello stack"
has out.txt "1 relocation" "hello relocation"
has out.txt "r-x" "hello text permissions"
has out.txt "rw-" "hello data permissions"

must "inspect lib" "$RVFS" disk.img inspect LIB/SHOUT
has out.txt "library" "lib kind"
has out.txt "exports Shout at 0x0" "lib export"
lib_sig=$(sed -n 's/.*exports Shout .*signature \([0-9a-f]*\).*/\1/p' out.txt)

must "inspect useshout" "$RVFS" disk.img inspect DEMO/USESHOUT
has out.txt "imports LIB/SHOUT.Shout" "import"
imp_sig=$(sed -n 's/.*imports LIB\/SHOUT.Shout *signature \([0-9a-f]*\).*/\1/p' out.txt)
[ -n "$lib_sig" ] && [ "$lib_sig" = "$imp_sig" ] || fail "the import and the export should carry the same signature hash ($imp_sig vs $lib_sig)"

# things that must be refused, each with a clear message
echo "not an elf file" > junk.txt
mustfail "not an ELF" "$WRAP" -o x.rvcf junk.txt
has err.txt "not an ELF" "message for a non-ELF input"
head -c 100 ex/hello.elf > cut.elf
mustfail "truncated ELF" "$WRAP" -o x.rvcf cut.elf
mustfail "missing input" "$WRAP" -o x.rvcf nothing.elf
mustfail "no arguments" "$WRAP"
mustfail "missing symbol" "$WRAP" --library -o x.rvcf ex/shout.elf --export Shout nosuchsymbol "Shout(char)"
has err.txt "nosuchsymbol not found" "missing symbol message"
mustfail "missing entry symbol" "$WRAP" -o x.rvcf ex/hello.elf --entry nosuchsymbol
mustfail "missing slot symbol" "$WRAP" -o x.rvcf ex/hello.elf --import L N "S()" nosuchsymbol
mustfail "library with --entry" "$WRAP" --library --entry Shout -o x.rvcf ex/shout.elf
mustfail "library with --stack" "$WRAP" --library --stack 4096 -o x.rvcf ex/shout.elf
mustfail "stack too large" "$WRAP" --stack 99999999 -o x.rvcf ex/hello.elf
mustfail "export in data" "$WRAP" -o x.rvcf ex/hello.elf --export Bad msg_ptr "Bad()"
has err.txt "not a valid code file" "export in the data segment is caught by rvcf_open"
mustfail "import slot in code" "$WRAP" -o x.rvcf ex/useshout.elf --import L N "S()" _start
has err.txt "not a valid code file" "import slot in the text segment is caught by rvcf_open"
[ -e x.rvcf ] && fail "a refused build left an output file"

# linker scripts that break the rules are caught
sed 's/FLAGS(5)/FLAGS(7)/' "$ROOT/tools/user.ld" > wx.ld
LDSCRIPT=$PWD/wx.ld ONLY=hello sh "$ROOT/tools/build_examples.sh" wx "$WRAP" >wx.txt 2>&1 \
    && fail "a writable and executable segment should be refused"
has wx.txt "both writable and executable" "W+X message"
sed 's/^    \. = 0;/    . = 0x10;/' "$ROOT/tools/user.ld" > unaligned.ld
LDSCRIPT=$PWD/unaligned.ld ONLY=hello sh "$ROOT/tools/build_examples.sh" un "$WRAP" >un.txt 2>&1 \
    && fail "a segment that is not page aligned should be refused"
has un.txt "not page aligned" "alignment message"

if [ $fails -eq 0 ]; then echo "rvcfwrap test: all checks passed"; exit 0; fi
echo "rvcfwrap test: $fails failure(s)"; exit 1
