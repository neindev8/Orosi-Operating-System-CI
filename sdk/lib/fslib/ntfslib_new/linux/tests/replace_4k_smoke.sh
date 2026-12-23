#!/bin/sh
# Replace a file by rename in a folder with several index buffers, on
# 4096-byte sectors with clusters larger than an index buffer.
set -eu

frontend=$1
workdir=$(mktemp -d "${TMPDIR:-/tmp}/ntfslib-replace4k.XXXXXX")
trap 'rm -r -- "$workdir"' EXIT HUP INT TERM

image=$workdir/image
printf OLD >"$workdir/old"
printf NEW >"$workdir/new"

for per_cluster in 1 2 16; do
    fail() { echo "replace_4k: $per_cluster sectors per cluster: $*" >&2; exit 1; }
    truncate -s 0 "$image"
    truncate -s 128M "$image"
    "$frontend" --format "$image" 32768 0 "$per_cluster" REPLACE4K 4096 >/dev/null
    "$frontend" --create-dir "$image" /app >/dev/null
    index=100
    while test "$index" -lt 250; do
        "$frontend" --create-file "$image" "/app/a-file-with-a-rather-long-name-$index.dat" >/dev/null
        index=$((index + 1))
    done
    for index in 100 137 175 212 249; do
        target=/app/a-file-with-a-rather-long-name-$index.dat
        "$frontend" --write "$image" "$target" 0 "$workdir/old" >/dev/null
        "$frontend" --create-file "$image" /new.tmp >/dev/null
        "$frontend" --write "$image" /new.tmp 0 "$workdir/new" >/dev/null
        "$frontend" --replace "$image" /new.tmp "$target" >/dev/null || fail "$index is not replaced"
        test "$("$frontend" --cat "$image" "$target")" = NEW || fail "$index has the old content"
    done
    "$frontend" --check "$image" >"$workdir/check" || true
    grep -q 'errors=0$' "$workdir/check" || { cat "$workdir/check" >&2; fail "the volume is damaged"; }
    test "$("$frontend" --list "$image" /app | grep -c a-file-with)" -eq 150 || fail "files are missing"
done
