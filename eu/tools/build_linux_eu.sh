#!/usr/bin/env bash
# Build the Linux port for the European version, completely isolated under eu/.
#
#   bash eu/tools/build_linux_eu.sh [--no-patches] [/path/to/europe-rom.z64]
#
# Environment:
#   PW64_BUILD_DIR      build dir relative to repo root (default: eu/build-linux)
#   THERMIC64_JOBS           parallelism (default: nproc)
#   PW64_CC, PW64_CXX   compiler override (default: newest Clang)
set -euo pipefail

EU_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$EU_DIR/.." && pwd)"
cd "$REPO"

WITH_PATCHES=ON
ROM_ARG=""
for arg in "$@"; do
    case "$arg" in
        --no-patches) WITH_PATCHES=OFF ;;
        *) ROM_ARG="$arg" ;;
    esac
done

BUILD_DIR="${PW64_BUILD_DIR:-$EU_DIR/build-linux}"
JOBS="${THERMIC64_JOBS:-$(nproc)}"

if [ -n "${PW64_CC:-}" ] && [ -n "${PW64_CXX:-}" ]; then
    CC="$PW64_CC"
    CXX="$PW64_CXX"
elif command -v clang > /dev/null && command -v clang++ > /dev/null; then
    CC=clang
    CXX=clang++
else
    CC=""
    for candidate in $(ls /usr/bin/clang-[0-9]* 2> /dev/null | sort -V -r); do
        version="${candidate##*/clang-}"
        case "$version" in *[!0-9]*) continue ;; esac
        if [ -x "/usr/bin/clang++-$version" ]; then
            CC="$candidate"
            CXX="/usr/bin/clang++-$version"
            break
        fi
    done
    [ -n "$CC" ] || { echo "No Clang found." >&2; exit 1; }
fi
echo "compiler: $CC / $CXX (EU, patches=$WITH_PATCHES)"

echo "=== submodule patches ==="
python3 tools/patch_all.py

if [ -n "$ROM_ARG" ]; then
    echo
    echo "=== recompilers ==="
    bash tools/wsl_build_recompiler.sh
    echo
    echo "=== EU ELF (splat disassembly) ==="
    bash eu/tools/build_eu_elf.sh "$ROM_ARG"
    echo
    echo "=== EU recompile ==="
    bash eu/tools/recompile_eu.sh
    if [ "$WITH_PATCHES" = "ON" ] && [ -f "$EU_DIR/tools/build_patches_eu.py" ]; then
        echo
        echo "=== EU C patches ==="
        python3 eu/tools/build_patches_eu.py
    fi
elif [ ! -f "$EU_DIR/RecompiledFuncs/funcs.h" ]; then
    echo "First EU build: pass your EU dump:" >&2
    echo "  bash eu/tools/build_linux_eu.sh ~/roms/pw64.eu.z64" >&2
    exit 1
fi

echo
echo "=== configure (EU) ==="
# With a compiler cache (the launcher sets CCACHE_DIR), an update only compiles
# the files whose content changed, whatever their dates are.
LAUNCHER=()
if [ -n "${CCACHE_DIR:-}" ] && command -v ccache > /dev/null; then
    LAUNCHER=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

cmake -S "$EU_DIR" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" "${LAUNCHER[@]}" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DPW64_WITH_RUNTIME=ON -DPW64_WITH_RECOMPILED=ON -DPW64_WITH_FRONTEND=ON \
    -DPW64_WITH_PATCHES="$WITH_PATCHES"

echo
echo "=== build (EU) ==="
cmake --build "$BUILD_DIR" --target Thermic64Recomp -j "$JOBS"
if [ ${#LAUNCHER[@]} -gt 0 ]; then
    echo "=== compiler cache ==="
    ccache -s | head -n 12 || true
fi

echo
echo "Built EU: $BUILD_DIR/Thermic64Recomp"
