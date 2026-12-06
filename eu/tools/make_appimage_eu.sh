#!/usr/bin/env bash
# Package the EU Linux build as an AppImage for SteamOS (glibc <= 2.41).
#
#   bash eu/tools/make_appimage_eu.sh [version]
#
# Output: eu/dist/Thermic64Recompiled-<version>-x86_64.AppImage
set -euo pipefail

EU_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$EU_DIR/.." && pwd)"
BUILD="${PW64_BUILD_DIR:-$EU_DIR/build-linux}"
EXE=Thermic64Recomp
VERSION="${1:-0.1.1-eu}"
MAX_GLIBC="${MAX_GLIBC:-2.41}"
TOOL="${APPIMAGETOOL:-$HOME/tools/appimagetool-x86_64.AppImage}"
URL="https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"

die() { echo "Error: $*" >&2; exit 1; }

[ -x "$BUILD/$EXE" ] || die "$BUILD/$EXE missing. Run bash eu/tools/build_linux_eu.sh <eu-rom> first."
[ -f "$BUILD/assets/recomp.rcss" ] || die "$BUILD/assets is incomplete."
[ -f "$REPO/assets/icons/Logo.svg" ] || die "assets/icons/Logo.svg missing."
for c in objdump readelf strip ldd file wget; do
    command -v "$c" > /dev/null || die "'$c' missing (sudo apt install binutils file wget)"
done

if [ ! -f "$TOOL" ]; then
    echo "=== downloading appimagetool ==="
    mkdir -p "$(dirname "$TOOL")"
    wget -O "$TOOL.part" "$URL"
    mv "$TOOL.part" "$TOOL"
fi
chmod +x "$TOOL"

APPDIR="$EU_DIR/dist/appimage/AppDir"
OUT="$EU_DIR/dist/Thermic64Recompiled-$VERSION-x86_64.AppImage"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$APPDIR/usr/share/doc/$EXE"

echo "=== staging files ==="
cp "$BUILD/$EXE" "$APPDIR/usr/bin/$EXE"
strip --strip-debug "$APPDIR/usr/bin/$EXE"
cp -r "$BUILD/assets" "$APPDIR/usr/bin/assets"
for doc in LICENSE THIRD_PARTY_NOTICES.md; do
    [ -f "$REPO/$doc" ] && cp "$REPO/$doc" "$APPDIR/usr/share/doc/$EXE/"
done

deps="$(ldd "$BUILD/$EXE")"
if grep -q "not found" <<< "$deps"; then
    grep "not found" <<< "$deps" >&2
    die "Missing shared libraries."
fi
while read -r lib; do
    case "$lib" in
        "$REPO"/*) echo "  bundling: $lib"; cp -L "$lib" "$APPDIR/usr/lib/" ;;
    esac
done < <(awk '$2 == "=>" { print $3 }' <<< "$deps")

echo "=== checking glibc <= $MAX_GLIBC ==="
shopt -s nullglob
need="$(for f in "$APPDIR/usr/bin/$EXE" "$APPDIR"/usr/lib/*; do objdump -T "$f"; done \
        | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sed 's/GLIBC_//' | sort -Vu | tail -n1)"
echo "required: glibc $need, max allowed: $MAX_GLIBC"
if [ "$(printf '%s\n%s\n' "$need" "$MAX_GLIBC" | sort -V | tail -n1)" != "$MAX_GLIBC" ]; then
    die "Build requires glibc $need > $MAX_GLIBC. Build on Ubuntu 24.04."
fi

cat > "$APPDIR/AppRun" << 'EOF'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
LOG_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/Thermic64Recomp"
mkdir -p "$LOG_DIR"
if [ ! -t 1 ] && [ ! -t 2 ]; then
    {
        echo "=== Thermic64: Recompiled start: $(date -Is) ==="
        echo "SteamDeck=${SteamDeck:-} DISPLAY=${DISPLAY:-} WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-} SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-}"
        echo "args: $*"
    } > "$LOG_DIR/thermic64.log"
    exec "$HERE/usr/bin/Thermic64Recomp" "$@" >> "$LOG_DIR/thermic64.log" 2>&1
fi
exec "$HERE/usr/bin/Thermic64Recomp" "$@"
EOF
chmod +x "$APPDIR/AppRun"

cat > "$APPDIR/$EXE.desktop" << EOF
[Desktop Entry]
Type=Application
Name=Thermic64: Recompiled
Exec=$EXE
Icon=$EXE
Categories=Game;
Terminal=false
EOF
cp "$REPO/assets/icons/Logo.svg" "$APPDIR/$EXE.svg"

found="$(find "$APPDIR" -type f \( -iname '*.z64' -o -iname '*.n64' -o -iname '*.v64' \
         -o -iname '*.eep' -o -iname '*.sra' -o -iname '*.fla' -o -iname '*.mpk' \))"
[ -z "$found" ] || die "Game data found in AppDir: $found"

echo "=== creating AppImage ==="
chmod -R a+rX "$APPDIR"
rm -f "$OUT" "${OUT}.sha256"
ARCH=x86_64 "$TOOL" --appimage-extract-and-run "$APPDIR" "$OUT"
(cd "$(dirname "$OUT")" && sha256sum "$(basename "$OUT")" > "${OUT}.sha256")

echo
echo "System libraries expected at runtime:"
readelf -d "$APPDIR/usr/bin/$EXE" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/  \1/p'
echo
echo "Done: $OUT"
