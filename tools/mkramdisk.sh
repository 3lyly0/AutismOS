#!/usr/bin/env bash
# Deterministic USTAR ramdisk fixture builder for AutismOS.
# Produces build/initrd.tar from the tracked fixture files under tools/ramdisk.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC_DIR="$ROOT_DIR/tools/ramdisk"
OUT_DIR="$ROOT_DIR/build"
OUT_TAR="$OUT_DIR/initrd.tar"

for f in "$SRC_DIR/hello.txt" "$SRC_DIR/etc/version" \
         "$SRC_DIR/nested/file.txt" "$SRC_DIR/big.bin"; do
    if [ ! -f "$f" ]; then
        echo "mkramdisk: missing fixture file: $f" >&2
        exit 1
    fi
done
if ! command -v tar >/dev/null 2>&1; then
    echo "mkramdisk: GNU tar not found" >&2
    exit 1
fi

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/autismos-ramdisk.XXXXXX")"
cleanup() {
    rm -rf "$STAGE"
}
trap cleanup EXIT

mkdir -p "$STAGE/etc" "$STAGE/nested" "$STAGE/empty"
# Text fixtures are canonicalized to LF in the ramdisk so CRLF checkouts of the
# tracking tree (for example on Windows) do not change the VFS fixture bytes.
normalize_text() {
    sed 's/\r$//' "$1" > "$2"
}
normalize_text "$SRC_DIR/hello.txt" "$STAGE/hello.txt"
normalize_text "$SRC_DIR/etc/version" "$STAGE/etc/version"
normalize_text "$SRC_DIR/nested/file.txt" "$STAGE/nested/file.txt"
cp "$SRC_DIR/big.bin" "$STAGE/big.bin"

# Normalize permissions regardless of the source filesystem (e.g. WSL drvfs).
find "$STAGE" -type d -exec chmod 0755 {} +
find "$STAGE" -type f -exec chmod 0644 {} +

mkdir -p "$OUT_DIR"
rm -f "$OUT_TAR"
LC_ALL=C tar --format=ustar --sort=name \
    --owner=0 --group=0 --numeric-owner \
    --mtime='@1577836800' \
    -cf "$OUT_TAR" -C "$STAGE" \
    hello.txt etc nested empty big.bin

echo "mkramdisk: wrote ${OUT_TAR#$ROOT_DIR/} ($(wc -c < "$OUT_TAR") bytes)"
