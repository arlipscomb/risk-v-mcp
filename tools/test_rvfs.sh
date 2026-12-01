#!/bin/sh
# End-to-end test of build/rvfs. Run by `make hosttest`.
# usage: test_rvfs.sh RVFS MKRVCF_TEST
set -u
RVFS=$1
MK=$2
RVFS=$(cd "$(dirname "$RVFS")" && pwd)/$(basename "$RVFS")
MK=$(cd "$(dirname "$MK")" && pwd)/$(basename "$MK")
DIR=$(mktemp -d "${TMPDIR:-/tmp}/rvfs_test.XXXXXX") || exit 1
trap 'rm -rf "$DIR"' EXIT
cd "$DIR" || exit 1
fails=0
IMG=disk.img

fail() { echo "FAIL: $1"; fails=$((fails + 1)); }
# expect OK / expect FAILURE of a command
must()     { desc=$1; shift; "$@" >out.txt 2>err.txt || { fail "$desc (exit $?): $(cat err.txt)"; }; }
mustfail() { desc=$1; shift; if "$@" >out.txt 2>err.txt; then fail "$desc: should have failed"; fi; }
has()      { grep -q -- "$2" "$1" || fail "$3: expected \"$2\" in: $(cat "$1")"; }

"$MK" || { echo "cannot make samples"; exit 1; }

# an image that does not exist, and one with no file system
mustfail "ls on a missing image" "$RVFS" nothing.img ls
dd if=/dev/zero of=blank.img bs=1k count=1024 2>/dev/null
mustfail "ls on an unformatted image" "$RVFS" blank.img ls
has err.txt "run format" "unformatted image message"

# format creates the image
must "format" "$RVFS" $IMG format -s 1
[ "$(wc -c < $IMG)" -eq 1048576 ] || fail "image size"
must "ls empty" "$RVFS" $IMG ls

# a valid code file, stamped
must "put good" "$RVFS" $IMG put -k code --stamp good.rvcf BIN/GOOD
must "ls" "$RVFS" $IMG ls
has out.txt "BIN/GOOD.*code.*stamped" "listing shows stamped code"
must "inspect" "$RVFS" $IMG inspect BIN/GOOD
has out.txt "program" "inspect kind"
has out.txt "stamped (the loader will accept it)" "inspect stamp"
has out.txt "exports main" "inspect export"

# round trip
must "get" "$RVFS" $IMG get BIN/GOOD got.rvcf
cmp -s good.rvcf got.rvcf || fail "get returns the stored bytes"
"$RVFS" $IMG get BIN/GOOD | cmp -s - good.rvcf || fail "get to stdout"

# kind is detected
must "put auto" "$RVFS" $IMG put good.rvcf AUTO
has out.txt "AUTO: code" "auto-detects code"
printf 'hello\n' > note.txt
must "put data" "$RVFS" $IMG put note.txt
has out.txt "stored note.txt: data" "plain file is data"
must "put text" "$RVFS" $IMG put -k text -r 80 note.txt NOTE
must "ls kinds" "$RVFS" $IMG ls
has out.txt "NOTE .*text" "text kind"
has out.txt "record 80" "record size"

# invalid code is refused and creates nothing
must "corrupt magic is not auto-detected as code" "$RVFS" $IMG put bad.rvcf PLAIN
has out.txt "PLAIN: data" "auto-detect leaves a file without the magic number as data"
must "rm plain" "$RVFS" $IMG rm PLAIN
mustfail "put corrupt" "$RVFS" $IMG put -k code bad.rvcf BIN/BAD
has err.txt "not a valid code file" "corrupt refusal message"
"$RVFS" $IMG ls | grep -q "BIN/BAD" && fail "a refused put left a file"
mustfail "stamp with no-check" "$RVFS" $IMG put --no-check --stamp bad.rvcf BIN/BAD
mustfail "stamp a data file" "$RVFS" $IMG put --stamp note.txt X
must "no-check store" "$RVFS" $IMG put --no-check -k code bad.rvcf BIN/BAD
must "ls bad" "$RVFS" $IMG ls
has out.txt "BIN/BAD.*not stamped" "unchecked file is not stamped"
mustfail "stamp a corrupt file" "$RVFS" $IMG stamp BIN/BAD
mustfail "inspect a corrupt file" "$RVFS" $IMG inspect BIN/BAD

# a refused put must not destroy the file it would have replaced
mustfail "refused replace" "$RVFS" $IMG put -k code bad.rvcf BIN/GOOD
"$RVFS" $IMG get BIN/GOOD | cmp -s - good.rvcf || fail "refused replace destroyed the old file"
"$RVFS" $IMG ls | grep "BIN/GOOD" | grep -q "stamped" || fail "refused replace cleared the stamp"
"$RVFS" $IMG ls | grep "BIN/GOOD" | grep -q "not stamped" && fail "refused replace cleared the stamp"

# replacing without --stamp leaves the file unstamped; stamp restores it
must "replace" "$RVFS" $IMG put good.rvcf BIN/GOOD
"$RVFS" $IMG ls | grep "BIN/GOOD" | grep -q "not stamped" || fail "a rewritten file keeps its stamp"
must "stamp" "$RVFS" $IMG stamp BIN/GOOD
"$RVFS" $IMG ls | grep "BIN/GOOD" | grep -q "not stamped" && fail "stamp command"

# libraries
must "put lib" "$RVFS" $IMG put --stamp lib.rvcf LIB/L
must "inspect lib" "$RVFS" $IMG inspect LIB/L
has out.txt "library" "inspect library"

# remove and missing names
must "rm" "$RVFS" $IMG rm BIN/BAD
mustfail "rm again" "$RVFS" $IMG rm BIN/BAD
mustfail "get missing" "$RVFS" $IMG get NOPE out.bin
mustfail "bad name" "$RVFS" $IMG put note.txt "bad name"

# too large, and the failure leaves the image usable
head -c 5000000 /dev/zero > huge.bin
mustfail "put huge" "$RVFS" $IMG put huge.bin
head -c 2000000 /dev/zero > big.bin
mustfail "put bigger than the disk" "$RVFS" $IMG put big.bin BIG
"$RVFS" $IMG ls | grep -q BIG && fail "a failed put left a partial file"
must "ls after failures" "$RVFS" $IMG ls

# usage errors
"$RVFS" >/dev/null 2>&1; [ $? -eq 2 ] || fail "no arguments should be a usage error"
"$RVFS" $IMG frobnicate >/dev/null 2>&1; [ $? -eq 2 ] || fail "unknown command should be a usage error"

# format again erases everything
must "reformat" "$RVFS" $IMG format
must "ls after reformat" "$RVFS" $IMG ls
"$RVFS" $IMG ls | grep -q "BIN/GOOD" && fail "format kept a file"

if [ $fails -eq 0 ]; then echo "rvfs test: all checks passed"; exit 0; fi
echo "rvfs test: $fails failure(s)"; exit 1
