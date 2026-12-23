#!/bin/sh
# The index root counts an index buffer in 512-byte blocks when a cluster is
# larger, as Windows writes it. The older value (0xf4) must stay usable.
set -eu

frontend=$1
workdir=$(mktemp -d "${TMPDIR:-/tmp}/ntfslib-blocks.XXXXXX")
trap 'rm -r -- "$workdir"' EXIT HUP INT TERM
image=$workdir/image

# Prints the block count of the root folder's index root and its offset.
root_blocks() {
    cluster=$(($1 * $2))
    record=$(($(od -An -tu8 -j48 -N8 "$image" | tr -d ' ') * cluster + 5 * 1024))
    hex=$(od -An -v -tx1 -j"$record" -N1024 "$image" | tr -d ' \n')
    before=${hex%%300000000100000000100000*}
    test "$before" != "$hex" || { echo "no index root" >&2; exit 1; }
    offset=$((record + ${#before} / 2 + 12))
    blocks=$(od -An -tu1 -j"$offset" -N1 "$image" | tr -d ' ')
}

work() {
    "$frontend" --create-dir "$image" "/$1" >/dev/null || fail "no folder can be created"
    index=100
    while test "$index" -lt 160; do
        "$frontend" --create-file "$image" "/$1/a-file-with-a-rather-long-name-$index" >/dev/null || fail "no file can be created"
        index=$((index + 1))
    done
    "$frontend" --check "$image" | grep -q 'errors=0$' || fail "the volume is damaged"
}

for shape in "512 1 8" "512 8 1" "512 16 8" "512 128 8" "4096 1 1" "4096 2 8" "4096 16 8"; do
    set -- $shape
    shape_name="sector $1, $2 sectors per cluster"
    fail() { echo "index_block_count: $shape_name: $*" >&2; exit 1; }
    truncate -s 0 "$image"
    truncate -s 64M "$image"
    "$frontend" --format "$image" $((67108864 / $1)) 0 "$2" BLOCKS "$1" >/dev/null
    root_blocks "$1" "$2"
    test "$blocks" -eq "$3" || fail "the count is $blocks, not $3"
    work new
    if test $(($1 * $2)) -gt 4096; then
        printf '\364' | dd of="$image" bs=1 seek="$offset" conv=notrunc 2>/dev/null
        work old
    fi
done
