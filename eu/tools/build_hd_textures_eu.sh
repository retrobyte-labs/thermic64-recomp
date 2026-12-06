#!/usr/bin/env bash
# Build and run the local European-version 4x HD Texture Pack generator.
#
#   bash eu/tools/build_hd_textures_eu.sh /path/to/pw64.eu.z64 [output.rtz] [extra flags...]
#
# Never commits any ROM data or generated .rtz textures; outputs to eu/dist/ by default.
set -euo pipefail

EU_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$EU_DIR/.." && pwd)"

if [ $# -lt 1 ]; then
    echo "Usage: bash eu/tools/build_hd_textures_eu.sh <eu-rom.z64|.v64|.n64> [output.rtz] [--scale 4]" >&2
    exit 1
fi

ROM_PATH="$1"
shift

OUT_RTZ="$EU_DIR/dist/Thermic64_HD_EU.rtz"
if [ $# -ge 1 ] && [[ "$1" != --* ]]; then
    OUT_RTZ="$1"
    shift
fi

TOOL_DIR="$EU_DIR/build/hd_pack_tool"
TOOL_BIN="$TOOL_DIR/pw64_hd_pack_gen"
mkdir -p "$TOOL_DIR" "$(dirname "$OUT_RTZ")"

CXX="${PW64_CXX:-}"
if [ -z "$CXX" ]; then
    if command -v clang++ >/dev/null 2>&1; then
        CXX=clang++
    else
        CXX=g++
    fi
fi

CC="${PW64_CC:-}"
if [ -z "$CC" ]; then
    if command -v clang >/dev/null 2>&1; then
        CC=clang
    else
        CC=gcc
    fi
fi

SRC="$EU_DIR/tools/pw64_hd_pack_gen.cpp"
MINIZ_DIR="$REPO/lib/N64ModernRuntime/thirdparty/miniz"
MINIZ_C="$MINIZ_DIR/miniz.c"
MINIZ_ZIP_C="$MINIZ_DIR/miniz_zip.c"
MINIZ_TDEF_C="$MINIZ_DIR/miniz_tdef.c"
MINIZ_TINF_C="$MINIZ_DIR/miniz_tinfl.c"

if [ ! -x "$TOOL_BIN" ] || [ "$SRC" -nt "$TOOL_BIN" ]; then
    echo "=== building pw64_hd_pack_gen ($CXX) ==="
    printf '#ifndef MINIZ_EXPORT\n#define MINIZ_EXPORT\n#endif\n' > "$TOOL_DIR/miniz_export.h"
    "$CC" -O3 -I"$TOOL_DIR" -I"$MINIZ_DIR" -c "$MINIZ_C"      -o "$TOOL_DIR/miniz.o"
    "$CC" -O3 -I"$TOOL_DIR" -I"$MINIZ_DIR" -c "$MINIZ_ZIP_C"  -o "$TOOL_DIR/miniz_zip.o"
    "$CC" -O3 -I"$TOOL_DIR" -I"$MINIZ_DIR" -c "$MINIZ_TDEF_C" -o "$TOOL_DIR/miniz_tdef.o"
    "$CC" -O3 -I"$TOOL_DIR" -I"$MINIZ_DIR" -c "$MINIZ_TINF_C" -o "$TOOL_DIR/miniz_tinfl.o"
    "$CXX" -std=c++20 -O3 -pthread \
        -I"$TOOL_DIR" \
        -I"$REPO/lib/RT64/src" \
        -I"$REPO/lib/RT64/src/contrib" \
        -I"$REPO/lib/RT64/src/contrib/stb" \
        -I"$MINIZ_DIR" \
        "$SRC" \
        "$TOOL_DIR/miniz.o" "$TOOL_DIR/miniz_zip.o" "$TOOL_DIR/miniz_tdef.o" "$TOOL_DIR/miniz_tinfl.o" \
        -o "$TOOL_BIN"
fi

echo "=== generating HD texture pack ==="
"$TOOL_BIN" "$ROM_PATH" "$OUT_RTZ" "$@"
(cd "$(dirname "$OUT_RTZ")" && sha256sum "$(basename "$OUT_RTZ")" > "${OUT_RTZ}.sha256")
echo "SHA-256: $(cat "${OUT_RTZ}.sha256")"
