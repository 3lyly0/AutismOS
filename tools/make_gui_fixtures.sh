#!/usr/bin/env bash
# Build deterministic FAT12, FAT16 and FAT32 fixture images for GUI/QMP tests.
# Requires mtools (mformat, mmd, mcopy) and Python 3.  Uses mformat/mcopy rather
# than mkfs.fat so it works in minimal WSL/Linux environments.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${1:-$ROOT_DIR/build}"

for tool in mformat mmd mcopy python3 truncate; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "make_gui_fixtures: missing required tool: $tool" >&2
        exit 1
    fi
done

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/autismos-gui-fat.XXXXXX")"
cleanup() {
    rm -rf "$STAGE"
}
trap cleanup EXIT

mkdir -p "$STAGE/etc" "$STAGE/nested/large" "$STAGE/empty"
mkdir -p "$OUT_DIR"

# Known fixtures shared by the FAT boot check and File Manager tests.
python3 - "$STAGE" <<'PY'
import os
import sys

stage = sys.argv[1]

with open(os.path.join(stage, "etc", "hello.txt"), "wb") as f:
    f.write(b"Hello from AutismOS VFS\n")

with open(os.path.join(stage, "nested", "file.txt"), "wb") as f:
    f.write(b"nested fixture\n")

# 5000 bytes of printable ASCII text -> preview truncated at 4096 bytes.
line_unit = b"AutismOS long text preview fixture line 0123456789 abcdefghijklmnopqrstuvwxyz\n"
data = bytearray()
while len(data) < 5000:
    data.extend(line_unit)
with open(os.path.join(stage, "nested", "long.txt"), "wb") as f:
    f.write(bytes(data[:5000]))

# 300 entries in one directory -> File Manager caps listings at 256 entries.
large = os.path.join(stage, "nested", "large")
for i in range(300):
    with open(os.path.join(large, "entry%03d.txt" % i), "wb") as f:
        f.write(b"entry %03d\n" % i)

# 5000-byte binary pattern used by the RAM-disk and FAT boot checks.
with open(os.path.join(stage, "big.bin"), "wb") as f:
    f.write(bytes(((i * 37 + 11) & 0xFF) for i in range(5000)))
PY

populate_image() {
    local img="$1"
    local label="$2"
    local fat32="$3"

    mformat -i "$img" -v "$label" $fat32 ::
    mmd -i "$img" ::/etc ::/nested ::/empty ::/nested/large
    mcopy -i "$img" "$STAGE/etc/hello.txt" ::/etc/hello.txt
    mcopy -i "$img" "$STAGE/nested/file.txt" ::/nested/file.txt
    mcopy -i "$img" "$STAGE/nested/long.txt" ::/nested/long.txt
    mcopy -i "$img" "$STAGE/big.bin" ::/big.bin
    mcopy -i "$img" "$STAGE"/nested/large/*.txt ::/nested/large/
}

build_image() {
    local name="$1"
    local size="$2"
    local label="$3"
    local fat32="$4"
    local img="$OUT_DIR/$name"

    rm -f "$img"
    truncate -s "$size" "$img"
    populate_image "$img" "$label" "$fat32"
    echo "make_gui_fixtures: wrote ${img#$ROOT_DIR/} ($(wc -c < "$img") bytes)"
}

build_image fat12.img 1440K AUTISMOS12 ""
build_image fat16.img 32M AUTISMOS16 ""
build_image fat32.img 64M AUTISMOS32 "-F"
