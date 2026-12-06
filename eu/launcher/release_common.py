#!/usr/bin/env python3
"""Shared by the two release scripts: which parts of the libraries no release
needs, and the xz archives.

    python3 eu/launcher/release_common.py <release folder>

(the Linux release) leaves the unneeded sources out of <release folder>/source
and packs the rest into source.tar.xz, which the setup unpacks.
"""
import json, os, shutil, stat, sys, tarfile
from pathlib import Path

SOURCE_ARCHIVE = "source.tar.xz"
# Parts of the libraries that no build reads: test data, other targets'
# prebuilt libraries and the decompilation's own tools.
UNNEEDED_SOURCE = """
lib/RT64/src/contrib/dxc/lib/arm64
lib/RT64/src/contrib/dxc/bin/arm64
lib/RT64/src/contrib/dxc/lib/x64/*.dylib
lib/RT64/src/contrib/dxc/bin/x64/dxc-macos
lib/RT64/src/contrib/spirv-cross/reference
lib/RT64/src/contrib/spirv-cross/shaders*
lib/RT64/src/contrib/spirv-cross/tests-other
lib/RT64/src/contrib/hlslpp/premake
lib/RT64/src/contrib/xxHash/tests
lib/RT64/src/contrib/zstd/tests
lib/N64ModernRuntime/thirdparty/xxHash/tests
lib/Pilotwings64Decomp/tools
""".split()
UNNEEDED_SOURCE_WINDOWS = """
lib/RT64/src/contrib/dxc/lib/x64/*.so
lib/RT64/src/contrib/dxc/bin/x64/dxc-linux
lib/RT64/src/contrib/mupen64plus-win32-deps/[!S]*
lib/RT64/src/contrib/mupen64plus-win32-deps/SDL2_*
""".split()
UNNEEDED_SOURCE_LINUX = """
lib/RT64/src/contrib/dxc/lib/x64/*.lib
lib/RT64/src/contrib/dxc/bin/x64/*.exe
lib/RT64/src/contrib/dxc/bin/x64/*.dll
lib/RT64/src/contrib/mupen64plus-win32-deps
""".split()


def remove_tree(path):
    def writable(function, name, _):  # git marks its objects read-only (Windows)
        os.chmod(name, stat.S_IWRITE)
        function(name)
    if Path(path).exists():
        shutil.rmtree(path, onerror=writable)


def leave_out(base, patterns):
    for pattern in patterns:
        found = list(base.glob(pattern))
        if not found:
            print(f"note: nothing to leave out for {pattern}")
        for path in found:
            if path.is_dir() and not path.is_symlink():
                remove_tree(path)
            elif path.is_symlink() or path.exists():
                if not path.is_symlink():
                    path.chmod(0o700)
                path.unlink()


def drop_missing_repos(folder):
    """A setup makes a repository of each listed library: not of those left out."""
    stored = folder / "submodules.json"
    info = json.loads(stored.read_text(encoding="utf-8"))
    info["repos"] = [r for r in info["repos"] if (folder / "source" / r).is_dir()]
    stored.write_text(json.dumps(info, indent=2), encoding="utf-8")


def size_of(folder):
    files = [p for p in folder.rglob("*") if p.is_file() and not p.is_symlink()]
    return f"{sum(p.stat().st_size for p in files) / 2**20:.0f} MB in {len(files)} files"


def pack(archive, base, names):
    def clean(info):
        if "__pycache__" in info.name.split("/"):
            return None
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        return info

    print(f"Packing {archive.name}", flush=True)
    with tarfile.open(archive, "w:xz", preset=6) as tar:
        for name in names:
            tar.add(base / name, arcname=name, filter=clean)
    print(f"{archive.name}: {archive.stat().st_size / 2**20:.0f} MB", flush=True)


def main(argv):
    folder = Path(argv[0]).resolve()
    source = folder / "source"
    leave_out(source, UNNEEDED_SOURCE + UNNEEDED_SOURCE_LINUX)
    drop_missing_repos(folder)
    print(f"Unpacked sources: {size_of(source)}", flush=True)
    pack(folder / SOURCE_ARCHIVE, source, sorted(os.listdir(source)))
    remove_tree(source)


if __name__ == "__main__":
    main(sys.argv[1:])
