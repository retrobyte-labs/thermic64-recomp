#!/usr/bin/env bash
# Cross-compile the MIPS binutils for the Windows release on Ubuntu, from
# Ubuntu's own binutils source (the version the Linux release uses).
#
#   sudo apt install binutils-source gcc-mingw-w64-x86-64 texinfo
#   bash eu/launcher/build_mips_binutils_windows.sh <output dir>
set -euo pipefail

OUT="$(mkdir -p "$1" && cd "$1" && pwd)"
SOURCE="$(ls /usr/src/binutils/binutils-*.tar.xz | head -n1)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

tar -xf "$SOURCE" -C "$WORK"
mkdir "$WORK/build"
cd "$WORK/build"
"$WORK"/binutils-*/configure --build=x86_64-linux-gnu --host=x86_64-w64-mingw32 \
    --target=mips-linux-gnu --prefix=/mips --disable-nls --disable-werror \
    --disable-shared --disable-gdb --disable-gdbserver --disable-sim \
    --disable-gprof --disable-gprofng --without-zstd LDFLAGS=-static > configure.log
make -j"$(nproc)" MAKEINFO=true > make.log 2>&1 || { tail -50 make.log; exit 1; }
make install-strip DESTDIR="$WORK/stage" MAKEINFO=true > install.log 2>&1 || { tail -50 install.log; exit 1; }

mkdir -p "$OUT/bin" "$OUT/licenses"
for tool in as ld objcopy; do
    # The installed names carry the target prefix.
    cp "$WORK/stage/mips/bin/mips-linux-gnu-$tool.exe" "$OUT/bin/"
done
cp "$WORK"/binutils-*/COPYING3 "$OUT/licenses/binutils-GPL-3.0.txt"
dpkg-query -W -f 'binutils ${Version} (Ubuntu source package "binutils")\n' binutils-source \
    > "$OUT/licenses/binutils-source.txt"
ls -l "$OUT/bin"
