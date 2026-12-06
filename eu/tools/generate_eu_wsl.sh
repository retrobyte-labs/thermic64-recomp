#!/usr/bin/env bash
# Windows build, Linux half: everything generated from the EU ROM. Called by
# eu/tools/build_windows_eu.ps1 inside WSL; the program itself is built on
# Windows afterwards.
#
#   bash eu/tools/generate_eu_wsl.sh <europe-rom.z64>
#
# The checkout is mirrored into the WSL home first: building under /mnt/c is
# slow, and a Python venv there is unreliable. Only RecompiledFuncs/ and
# RecompiledPatches/ are copied back into eu/.
#
# Environment: THERMIC64_WSL_WORK (default: ~/.cache/thermic64-win)
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ROM="${1:-}"
WORK="${THERMIC64_WSL_WORK:-$HOME/.cache/thermic64-win}"

if [ -z "$ROM" ] || [ ! -f "$ROM" ]; then
    echo "usage: bash eu/tools/generate_eu_wsl.sh <europe-rom.z64>" >&2
    exit 1
fi
ROM="$(realpath "$ROM")"

missing=()
for tool in cmake ninja c++ git rsync python3 clang ld.lld \
        mips-linux-gnu-as mips-linux-gnu-ld mips-linux-gnu-objcopy; do
    command -v "$tool" > /dev/null || missing+=("$tool")
done
python3 -c "import venv, ensurepip" 2> /dev/null || missing+=("python3-venv")
if [ "${#missing[@]}" -gt 0 ]; then
    echo "Missing in WSL: ${missing[*]}" >&2
    echo "Install:" >&2
    echo "  sudo apt update && sudo apt install -y build-essential cmake ninja-build git rsync \\" >&2
    echo "      binutils-mips-linux-gnu python3 python3-venv python3-pip clang lld" >&2
    exit 1
fi

echo "=== mirroring the checkout to $WORK ==="
mkdir -p "$WORK"
# Excluded paths survive in the mirror too (recompiler build, splat venv).
rsync -a --delete \
    --exclude='.git' \
    --exclude='/eu/work/' \
    --exclude='/eu/build*/' \
    --exclude='/eu/dist/' \
    --exclude='/eu/RecompiledFuncs/' \
    --exclude='/eu/RecompiledPatches/' \
    --exclude='/build*/' \
    --exclude='/lib/N64ModernRuntime/N64Recomp/build*/' \
    "$REPO/" "$WORK/"

cd "$WORK"
echo "=== recompilers ==="
bash tools/wsl_build_recompiler.sh
echo "=== EU ELF (splat disassembly) ==="
bash eu/tools/build_eu_elf.sh "$ROM"
echo "=== EU recompile ==="
bash eu/tools/recompile_eu.sh
echo "=== EU C patches ==="
python3 eu/tools/build_patches_eu.py

echo "=== copying the generated code back ==="
for dir in RecompiledFuncs RecompiledPatches; do
    # --checksum keeps unchanged files untouched, so Ninja does not rebuild them.
    rsync -r --delete --checksum "$WORK/eu/$dir/" "$REPO/eu/$dir/"
done
echo "done"
