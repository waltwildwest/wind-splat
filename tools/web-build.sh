#!/bin/sh
# SPDX-License-Identifier: MIT
# Use Emscripten 4.0.23 and the root of a Zstandard 1.5.7 source tree.
# Only the two generated player files are installed in the site.
set -eu
root=$(cd "$(dirname "$0")"/.. && pwd)
zstd=$(cd "${1:?Usage: sh tools/web-build.sh /path/to/zstd-1.5.7}" && pwd)
out=${2:-"$root/docs/showa"}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/windsplat-web.XXXXXXXX")
trap 'rm -f "$tmp/zstd.o" "$tmp/zstd.c" "$tmp/player.mjs" "$tmp/player.wasm"; rmdir "$tmp"' EXIT
test -f "$zstd/lib/zstd.h"
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$zstd/build/single_file_libs"
python3 combine.py -r ../../lib -x legacy/zstd_legacy.h -o "$tmp/zstd.c" zstd-in.c
cd "$root"
emcc -Oz -flto -DZSTD_DISABLE_ASM -DNDEBUG -c "$tmp/zstd.c" -o "$tmp/zstd.o"
em++ -std=c++17 -O3 -flto -DNDEBUG -DWINDSPLAT_INSPECT -fexceptions -ffile-prefix-map="$root"=. \
    -Iinclude -I"$zstd/lib" src/codec.cpp tools/browser.cpp "$tmp/zstd.o" \
    --no-entry -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=worker,node \
    -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=268435456 -sSTACK_SIZE=2097152 \
    -sFILESYSTEM=1 -sEXPORTED_RUNTIME_METHODS=FS,HEAPU8,UTF8ToString \
    -sDYNAMIC_EXECUTION=0 -sASSERTIONS=0 -o "$tmp/player.mjs"
chmod 644 "$tmp/player.mjs" "$tmp/player.wasm"
cp "$tmp/player.mjs" "$tmp/player.wasm" "$out/"
