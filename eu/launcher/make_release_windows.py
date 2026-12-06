"""Assemble the Windows release of the EU launcher variant (a zip).

    python eu\\launcher\\make_release_windows.py <version> --binutils <dir>
        --xwin <xwin.exe> --zig <Zig dir> --ninja <ninja.exe>

Runs on Windows with LLVM, CMake, Ninja and the Visual Studio C++ tools (the
GitHub windows runner has all of them). The zip holds the program, the sources
(without RecompFrontend, with this port's patches applied) and the build tools,
both packed with xz except for Python. Zig is the only compiler. Git is needed to
assemble the release but not shipped. What the Windows build never reads is left out
(see UNNEEDED_* here and in release_common.py). No ROM, no game code, no Windows
SDK. Output in eu/dist/release/.
"""
import argparse, hashlib, json, os, shutil, subprocess, sys, urllib.request, zipfile
from pathlib import Path

EU = Path(__file__).resolve().parents[1]
REPO = EU.parent
OUT = EU / "dist" / "release"
WORK = EU / "dist" / "windows-work"
PYTHON_VERSION = "3.12.8"
PYTHON_URL = f"https://api.nuget.org/v3-flatcontainer/python/{PYTHON_VERSION}/python.{PYTHON_VERSION}.nupkg"
sys.path.insert(0, str(EU / "launcher"))
import release_common, t64_windows
from release_common import UNNEEDED_SOURCE, UNNEEDED_SOURCE_WINDOWS, leave_out, size_of

# Parts of the tools that the setup never runs: Zig's C and C++ libraries (it
# compiles against the Microsoft ones and free-standing MIPS code), CTest, CPack,
# pip and GitPython (there is no git in the release).
UNNEEDED_TOOLS = """
zig/lib/libc
zig/lib/libcxx
zig/lib/libcxxabi
zig/lib/libunwind
zig/lib/tsan
zig/lib/docs
cmake/bin/ctest.exe
cmake/bin/cpack.exe
cmake/share/vim
cmake/share/emacs
cmake/share/bash-completion
python/Lib/site-packages/pip
python/Lib/site-packages/pip-*
python/Lib/site-packages/git
python/Lib/site-packages/gitdb*
python/Lib/site-packages/[Gg]it[Pp]ython-*
python/Lib/site-packages/smmap*
python/Lib/ensurepip
python/Lib/pydoc_data
python/Lib/venv
python/include
python/libs
python/Scripts
""".split()


def pack(folder):
    """Put the sources and all tools but Python into two xz archives."""
    tools, source = folder / "tools", folder / "source"
    print(f"Unpacked: tools {size_of(tools)}, sources {size_of(source)}", flush=True)
    packed = sorted(p.name for p in tools.iterdir() if p.name not in t64_windows.OPEN_TOOLS)
    release_common.pack(folder / t64_windows.TOOLS_ARCHIVE, tools, packed)
    release_common.pack(folder / t64_windows.SOURCE_ARCHIVE, source, sorted(os.listdir(source)))
    with open(folder / t64_windows.TOOLS_ARCHIVE, "rb") as f:
        (folder / "tools.id").write_text(hashlib.file_digest(f, "sha256").hexdigest()[:12])
    for path in [tools / n for n in packed] + [source]:
        t64_windows.remove_tree(path)


def run(*cmd, **kwargs):
    cmd = [str(c) for c in cmd]
    print("+", subprocess.list2cmdline(cmd), flush=True)
    subprocess.run(cmd, check=True, **kwargs)


def copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def python_with_splat(dest):
    package = WORK / "python.nupkg"
    if not package.is_file():
        urllib.request.urlretrieve(PYTHON_URL, package)
    shutil.rmtree(WORK / "nupkg", ignore_errors=True)
    with zipfile.ZipFile(package) as z:
        z.extractall(WORK / "nupkg")
    shutil.copytree(WORK / "nupkg" / "tools", dest)
    python = dest / "python.exe"
    run(python, "-m", "ensurepip")
    run(python, "-m", "pip", "install", "--no-warn-script-location", "-q",
        "-r", REPO / "lib" / "Pilotwings64Decomp" / "requirements.txt")
    run(python, "-c", "import splat, ipl3checksum, mapfile_parser, git")
    shutil.copy2(python, dest / "python3.exe")  # the shell scripts say python3


def llvm(source, dest):
    """Only the resource compiler and the manifest tool; Zig has no manifest tool."""
    for name in ("llvm-rc", "llvm-mt"):
        copy(source / "bin" / f"{name}.exe", dest / "bin" / f"{name}.exe")
    for dll in (source / "bin").glob("*.dll"):
        if dll.name.lower().startswith(("msvc", "vcruntime", "concrt", "libxml", "zlib", "zstd")):
            copy(dll, dest / "bin" / dll.name)


def zig_compiler(dest):
    """clang-cl, lld-link and llvm-lib that run Zig's copies of those tools."""
    stub = WORK / "zig_stub.exe"
    run("clang-cl", "/nologo", "/O2", "/MT", EU / "launcher" / "zig_stub.c",
        f"/Fo{WORK / 'zig_stub.obj'}", f"/Fe{stub}")
    for tool in ("clang-cl", "lld-link", "llvm-lib"):
        copy(stub, dest / "bin" / f"{tool}.exe")


def zig(source, dest):
    """The compiler and linker, for the game and for the MIPS C patches."""
    copy(source / "zig.exe", dest / "zig.exe")
    shutil.copytree(source / "lib", dest / "lib")
    copy(source / "LICENSE", dest / "LICENSE")


def check_zig(dest):
    test = WORK / "mips.c"
    test.write_text("int f(int a) { return a * 3; }\n")
    run(dest / "zig.exe", "clang", "-target", "mips", "-mips2", "-mabi=32", "-mno-abicalls",
        "-ffreestanding", "-nostdinc", "-c", test, "-o", WORK / "mips.o")
    run(dest / "zig.exe", "ld.lld", WORK / "mips.o", "-nostdlib", "-e", "f", "-o", WORK / "mips.elf")


def msvc_redist(dest):
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    root = Path(subprocess.run([str(vswhere), "-latest", "-property", "installationPath"],
                               check=True, capture_output=True, text=True).stdout.strip())
    folders = sorted(root.glob("VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"))
    if not folders:
        sys.exit("Visual C++ redistributable DLLs not found.")
    for dll in folders[-1].glob("*.dll"):
        copy(dll, dest / dll.name)


def recompilers(dest):
    run(sys.executable, REPO / "tools" / "patch_all.py")
    source = REPO / "lib" / "N64ModernRuntime" / "N64Recomp"
    build = WORK / "recompiler"
    run("cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_C_COMPILER=clang-cl", "-DCMAKE_CXX_COMPILER=clang-cl",
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
        # Linux gives a thread 8 MB of stack, Windows 1 MB; see tools/wsl_build_recompiler.sh.
        "-DCMAKE_EXE_LINKER_FLAGS=/STACK:67108864")
    run("cmake", "--build", build, "--target", "N64RecompCLI", "RSPRecomp")
    for name in ("N64Recomp.exe", "RSPRecomp.exe"):
        copy(next(build.rglob(name)), dest / name)


def patch_sources(source, repos):
    """Apply this port's library patches now; they need "git apply", which players do not get."""
    for rel in repos:  # a repository of its own, or git would apply nothing inside this checkout
        run("git", "init", "-q", cwd=source / rel)
    run(sys.executable, source / "tools" / "patch_all.py")
    for rel in repos:
        t64_windows.remove_tree(source / rel / ".git")
    for cache in list(source.rglob("__pycache__")):
        t64_windows.remove_tree(cache)


def source_archives(url, commit, path=""):
    """What the setup downloads instead of cloning: a zip for the commit and for
    each of its submodules, with a checksum of the files."""
    base = url.rstrip("/").removesuffix(".git")
    found = [{"path": path, "url": f"{base}/archive/{commit}.zip"}]
    zipped = WORK / "module.zip"
    if not t64_windows.download(found[0]["url"], zipped):
        sys.exit(f"Download failed: {found[0]['url']}")
    with zipfile.ZipFile(zipped) as archive:
        files = dict(t64_windows.archive_files(archive))
        if any((e.external_attr >> 16) & 0o170000 == 0o120000 for e in files.values()):
            sys.exit(f"{base} holds symbolic links; the setup cannot unpack them.")
        found[0]["sha256"] = t64_windows.content_digest(archive)
        modules = archive.read(files[".gitmodules"]) if ".gitmodules" in files else None
    zipped.unlink()
    if modules is None:
        return found
    # The commits of the submodules are only in the tree.
    repo = WORK / "module-tree"
    t64_windows.remove_tree(repo)
    run("git", "init", "-q", repo)
    run("git", "-C", repo, "fetch", "-q", "--depth", "1", "--filter=blob:none", url, commit)
    tree = subprocess.run(["git", "-C", str(repo), "ls-tree", "-r", "FETCH_HEAD"],
                          check=True, capture_output=True, text=True).stdout
    (repo / "modules").write_bytes(modules)
    listed = subprocess.run(["git", "config", "-f", str(repo / "modules"), "--get-regexp",
                             r"^submodule\..*\.(path|url)$"], check=True, capture_output=True,
                            text=True).stdout
    values = dict(line.split(" ", 1) for line in listed.splitlines())
    urls = {values[k]: values[k[:-4] + "url"] for k in values if k.endswith(".path")}
    commits = [(line.split("\t", 1)[1], line.split()[2]) for line in tree.splitlines()
               if line.startswith("160000")]
    for sub, pinned in commits:
        if not urls[sub].startswith("https://"):
            sys.exit(f"Submodule address not supported: {urls[sub]}")
        found += source_archives(urls[sub], pinned, f"{path}/{sub}".strip("/"))
    return found


def check_tools(tools):
    """Every tool must start with only the release and Windows on PATH."""
    env = t64_windows.tool_env(tools)
    for program in (r"python\python3.exe", r"llvm\bin\clang-cl.exe",
                    r"llvm\bin\lld-link.exe", r"llvm\bin\llvm-rc.exe", r"llvm\bin\llvm-lib.exe",
                    r"llvm\bin\llvm-mt.exe", r"cmake\bin\cmake.exe", r"ninja\ninja.exe",
                    r"mips\bin\mips-linux-gnu-as.exe", r"xwin\xwin.exe", r"zig\zig.exe"):
        flag = {"llvm-rc.exe": "/?", "llvm-mt.exe": "/?", "zig.exe": "version",
                "llvm-lib.exe": "/?"}.get(program.rsplit("\\", 1)[1], "--version")
        result = subprocess.run([str(tools / program), flag], env=env, capture_output=True, text=True,
                                errors="replace")
        output = (result.stdout + result.stderr).strip()
        print(f"{program}: {result.returncode} {output.splitlines()[0] if output else ''}")
        if result.returncode or not output:
            sys.exit(f"{program} does not run from the release folder.")
    run(tools / "python" / "python.exe", "-c", "import splat, ipl3checksum, mapfile_parser", env=env)
    check_zig(tools / "zig")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("version")
    parser.add_argument("--binutils", type=Path, required=True)
    parser.add_argument("--git", help="unused; the workflow on main still passes it")
    parser.add_argument("--xwin", type=Path, required=True)
    parser.add_argument("--zig", type=Path, required=True)
    parser.add_argument("--ninja", type=Path, required=True,
                        help="ninja.exe itself; one found on PATH may be a package manager's shim")
    args = parser.parse_args()

    name = f"thermic64-recomp-{args.version}-windows-x64"
    folder = OUT / name
    shutil.rmtree(folder, ignore_errors=True)
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)

    # The sources first: tools/patch_all.py below changes the checkout.
    run(sys.executable, EU / "launcher" / "Thermic64", "--make-folder", folder)
    leave_out(folder / "source", UNNEEDED_SOURCE + UNNEEDED_SOURCE_WINDOWS)
    release_common.drop_missing_repos(folder)
    info = json.loads((folder / "submodules.json").read_text(encoding="utf-8"))
    patch_sources(folder / "source", info["repos"])
    for pin in info["fetch"].values():
        pin["archives"] = source_archives(pin["url"], pin["commit"])
    (folder / "submodules.json").write_text(json.dumps(info, indent=2), encoding="utf-8")
    tools = folder / "tools"
    licenses = folder / "licenses"
    program_files = Path(os.environ["ProgramFiles"])

    python_with_splat(tools / "python")
    llvm(program_files / "LLVM", tools / "llvm")
    zig(args.zig, tools / "zig")
    zig_compiler(tools / "llvm")
    cmake = program_files / "CMake"
    shutil.copytree(cmake / "bin", tools / "cmake" / "bin", ignore=shutil.ignore_patterns("cmake-gui.exe", "Qt*"))
    shutil.copytree(cmake / "share", tools / "cmake" / "share", ignore=shutil.ignore_patterns("doc", "man"))
    copy(args.ninja, tools / "ninja" / "ninja.exe")
    shutil.copytree(args.binutils / "bin", tools / "mips" / "bin")
    shutil.copytree(args.binutils / "licenses", licenses, dirs_exist_ok=True)
    copy(args.xwin, tools / "xwin" / "xwin.exe")
    msvc_redist(tools / "redist")
    recompilers(tools / "recompiler")

    leave_out(tools, UNNEEDED_TOOLS)
    check_tools(tools)

    run("clang-cl", "/nologo", "/O2", "/MT", "/DUNICODE", "/D_UNICODE", EU / "launcher" / "win_stub.c",
        f"/Fo{WORK / 'win_stub.obj'}", f"/Fe{folder / 'Thermic64.exe'}",
        "/link", "/SUBSYSTEM:WINDOWS", "user32.lib")

    copy(REPO / "LICENSE", folder / "LICENSE")
    copy(REPO / "THIRD_PARTY_NOTICES.md", folder / "THIRD_PARTY_NOTICES.md")
    copy(EU / "launcher" / "WINDOWS-TOOLS.txt", licenses / "WINDOWS-TOOLS.txt")
    for text, source in (("Python.txt", tools / "python" / "LICENSE.txt"),
                         ("Zig.txt", tools / "zig" / "LICENSE"),
                         ("N64Recomp.txt", REPO / "lib" / "N64ModernRuntime" / "N64Recomp" / "LICENSE")):
        if source.is_file():
            copy(source, licenses / text)

    forbidden = [p for p in folder.rglob("*") if p.suffix.lower() in (".z64", ".n64", ".v64")
                 or (p.name.lower().startswith("pilotwings") and p.suffix.lower() == ".elf")]
    if forbidden:
        sys.exit(f"ROM or ELF files in the release folder: {forbidden}")
    if any((folder / "source" / "lib" / "RecompFrontend").glob("*")):
        sys.exit("RecompFrontend must not be shipped.")

    links = [p for p in folder.rglob("*") if p.is_symlink()]
    if links:  # the setup copies the folder, which fails for players without administrator rights
        sys.exit(f"Symbolic links in the release folder: {links}")

    pack(folder)
    archive = OUT / f"{name}.zip"
    archive.unlink(missing_ok=True)
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for path in sorted(folder.rglob("*")):
            if path.is_file() and "__pycache__" not in path.parts:
                z.write(path, path.relative_to(folder).as_posix(),
                        compress_type=zipfile.ZIP_STORED if path.suffix == ".xz" else None)
    size = archive.stat().st_size
    print(f"{archive} ({size / 2**20:.0f} MB)")
    if size >= 2 * 2**30:
        sys.exit("Too large for a GitHub release asset.")


if __name__ == "__main__":
    main()
