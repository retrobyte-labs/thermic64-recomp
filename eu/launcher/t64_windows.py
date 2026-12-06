"""Windows half of eu/launcher/Thermic64.

A Windows release ships its build tools (Zig as compiler and linker, CMake, Ninja,
MIPS binutils, the two recompilers, xwin) and the already patched sources packed, to keep the
download small; only Python with splat and the C++ runtime lie open in tools/.
The setup unpacks both into the data folder and removes them again after a
successful build. Only the
Microsoft C runtime and Windows SDK are not shipped: xwin downloads them from
Microsoft on the player's PC, after the player accepts the license. No WSL, no
Visual Studio, no administrator rights.
"""
import collections, ctypes, hashlib, os, re, shutil, string, subprocess, sys, zipfile
from contextlib import contextmanager
from pathlib import Path, PurePosixPath

MS_LICENSE_URL = "https://go.microsoft.com/fwlink/?LinkId=2086102"
TOOLS_ARCHIVE, SOURCE_ARCHIVE = "tools.tar.xz", "source.tar.xz"
# Lie open in the release: the launcher needs them before anything is unpacked.
OPEN_TOOLS = ("python", "redist")
# Longer data folders are mapped to a drive letter too: the library build nests
# deeply and Windows tools stop at 260 characters.
MAX_PLAIN_PATH = 40


def default_data():
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "thermic64-recomp"


def check_release(here):
    missing = [n for n in (TOOLS_ARCHIVE, SOURCE_ARCHIVE, "tools.id") if not (here / n).is_file()]
    if missing:
        raise RuntimeError(f"This folder is not a complete Windows release ({', '.join(missing)} "
                           "missing). Unpack the whole zip. To build from a checkout see eu\\WINDOWS.md.")


def unpack_tools(core, here, cache):
    ident = (here / "tools.id").read_text(encoding="utf-8").strip()
    dest = cache / f"tools-{ident}"
    if (dest / ".complete").is_file():
        return dest
    for old in cache.glob("tools-*"):  # of an earlier release
        remove_tree(old)
    remove_tree(dest)
    core.unpack(here / TOOLS_ARCHIVE, dest, 0, .02, "Unpacking the build tools (a few minutes)")
    for name in OPEN_TOOLS:
        shutil.copytree(here / "tools" / name, dest / name, ignore=shutil.ignore_patterns("__pycache__"))
    (dest / ".complete").touch()
    return dest


def clean_up(folder):
    """Free disk space. A file that is still in use must not fail a finished setup."""
    try:
        remove_tree(folder)
    except OSError as error:
        print(f"Could not remove {folder}: {error}", flush=True)


def tool_env(tools):
    """A closed environment: only the shipped tools and Windows itself, so
    nothing installed on the player's PC changes the build."""
    system = os.environ.get("SystemRoot", r"C:\Windows")
    path = [
        str(tools / name) for name in
        ("python", r"mips\bin", r"llvm\bin", r"cmake\bin", "ninja", "redist")]
    path += [rf"{system}\System32", system]
    env = {k: v for k, v in os.environ.items()
           if k.upper() not in ("PATH", "INCLUDE", "LIB", "LIBPATH", "CL", "_CL_", "LINK")
           and not k.upper().startswith(("PYTHON", "VS", "VCTOOLS", "WINDOWSSDK"))}
    env.update(PATH=os.pathsep.join(path), PYTHONUTF8="1", PYTHONNOUSERSITE="1")
    return env


def use_tools(tools):
    """Close the environment of this process too."""
    env = tool_env(tools)
    for key in [k for k in os.environ if k not in env]:
        del os.environ[key]
    os.environ.update(env)


def use_shipped_tools(here):
    tools = here / "tools"
    if tools.is_dir():
        use_tools(tools)


# ------------------------------------------------------ source downloads ----
# Without Git: GitHub offers every commit as a zip. The release records for each
# a checksum of the files in it, so only exactly those are built.
def download(url, target):
    """With the curl of Windows, which uses the system's certificates and proxy."""
    own = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "curl.exe"
    curl = str(own) if own.is_file() else "curl"
    return subprocess.run([curl, "--fail", "--location", "--silent", "--show-error", "--retry", "3",
                           "--output", str(target), url]).returncode == 0


def archive_files(archive):
    """(path below the archive's top folder, entry) for every file in it."""
    for entry in archive.infolist():
        parts = PurePosixPath(entry.filename).parts[1:]
        if entry.is_dir() or not parts:
            continue
        if any(p == ".." or ":" in p or "\\" in p for p in parts):
            raise RuntimeError(f"Unsafe file name in a downloaded archive: {entry.filename}")
        yield "/".join(parts), entry


def content_digest(archive):
    digest = hashlib.sha256()
    for name, entry in sorted(archive_files(archive), key=lambda f: f[0]):
        digest.update(name.encode() + b"\0" + hashlib.sha256(archive.read(entry)).digest())
    return digest.hexdigest()


def fetch_module(core, cache, path, pin, accepted):
    name = Path(path).name
    dest = cache / f"{name}-{pin['commit'][:12]}"
    if (dest / ".complete").is_file():
        return dest
    if not accepted:
        raise core.Fail(f"{name} must be downloaded. Allow downloads (--accept-downloads) and "
                        "run the setup again.")
    remove_tree(dest)
    dest.mkdir(parents=True)
    zipped = cache / "download.zip"
    for part in pin["archives"]:
        core.progress(0.02, f"Downloading {name}")
        if not download(part["url"], zipped):
            raise core.Fail(f"Download of {name} failed. Check the internet connection.")
        with zipfile.ZipFile(zipped) as archive:
            if content_digest(archive) != part["sha256"]:
                raise core.Fail(f"The download from {part['url']} does not have the expected "
                                "content, so it is not used.")
            for file, entry in archive_files(archive):
                target = dest / part["path"] / file
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(archive.read(entry))
        zipped.unlink()
    (dest / ".complete").touch()
    return dest


# ------------------------------------------------------------ short paths ----
@contextmanager
def short_path(folder):
    """Yield the folder under a free drive letter if its own path would break
    the build (spaces, or too long). "subst" needs no administrator rights."""
    text = str(folder)
    if not re.search(r"\s", text) and len(text) <= MAX_PLAIN_PATH:
        yield folder
        return
    used = ctypes.windll.kernel32.GetLogicalDrives()
    for letter in reversed(string.ascii_uppercase[3:]):
        if used & (1 << (ord(letter) - ord("A"))):
            continue
        if subprocess.run(["subst", f"{letter}:", text]).returncode == 0:
            break
    else:
        raise RuntimeError(f"No free drive letter to shorten the path {text}")
    try:
        yield Path(f"{letter}:\\")
    finally:
        subprocess.run(["subst", f"{letter}:", "/d"])


# ---------------------------------------------------------- Microsoft SDK ----
SDK_DIR = "msvc-sdk"


def sdk_ready(cache):
    return (cache / SDK_DIR / ".complete").is_file()


def require_consent(core, cache, info, accepted, ms_accepted):
    """Fail before the long unpacking if a download is needed but not allowed."""
    for path, pin in info["fetch"].items():
        if not accepted and not (cache / f"{Path(path).name}-{pin['commit'][:12]}" / ".complete").is_file():
            raise core.Fail(f"{Path(path).name} must be downloaded. Allow downloads "
                            "(--accept-downloads) and run the setup again.")
    if not ms_accepted and not sdk_ready(cache):
        raise core.Fail("The setup needs the Microsoft C runtime and Windows SDK. Start Thermic64 "
                        f"again and answer Yes to their license ({MS_LICENSE_URL}), or pass "
                        "--accept-ms-license.")


def windows_sdk(core, tools, cache):
    sdk = cache / SDK_DIR
    if sdk_ready(cache):
        return sdk
    core.progress(0.03, "Downloading the Microsoft SDK (several hundred MB)")
    shutil.rmtree(sdk, ignore_errors=True)
    shutil.rmtree(cache / "winsdk", ignore_errors=True)  # layout of earlier releases
    download = cache / "winsdk-download"
    cmd = [str(tools / "xwin" / "xwin.exe"), "--accept-license", "--cache-dir", str(download),
           "--include-atl", "splat",
           # Windows lets only administrators and developer mode create symbolic links,
           # and xwin's default layout cannot do without them.
           "--use-winsysroot-style", "--disable-symlinks", "--output", str(sdk)]
    code = subprocess.run(cmd).returncode
    if code:
        raise core.Fail(f"Setting up the Microsoft SDK failed (xwin, code {code}). The console "
                        "window shows the reason; common ones are no internet connection and too "
                        "little free disk space.")
    shutil.rmtree(download, ignore_errors=True)
    (sdk / ".complete").touch()
    return sdk


def sdk_variables(sdk):
    def incomplete(where):
        return RuntimeError(f"Incomplete Microsoft SDK: nothing in {where}. "
                            f"Delete {sdk} and run the setup again.")

    def version(base):
        found = sorted(p for p in base.glob("*") if p.is_dir())
        if not found:
            raise incomplete(base)
        return found[-1].name

    def lib(base):
        for arch in ("x86_64", "x64"):
            if (base / arch).is_dir():
                return base / arch
        raise incomplete(base)

    msvc = sdk / "VC" / "Tools" / "MSVC"
    crt = msvc / version(msvc)
    kits = sdk / "Windows Kits" / "10"
    release = version(kits / "Include")
    include = [crt / "include"]
    include += [kits / "Include" / release / n for n in ("ucrt", "um", "shared", "winrt")]
    libs = [lib(crt / "lib"), lib(kits / "Lib" / release / "um"), lib(kits / "Lib" / release / "ucrt")]
    return {"INCLUDE": os.pathsep.join(map(str, include)),
            "LIB": os.pathsep.join(map(str, libs))}


# ------------------------------------------------------------------ build ----
def build_jobs():
    """About 2 GB of memory per compile job."""
    if os.environ.get("THERMIC64_JOBS"):
        return int(os.environ["THERMIC64_JOBS"])

    class Memory(ctypes.Structure):
        _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [
            (n, ctypes.c_ulonglong) for n in ("total", "avail", "page", "page_avail",
                                              "virt", "virt_avail", "extended")]
    status = Memory()
    status.length = ctypes.sizeof(status)
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        return 4
    return max(1, min(os.cpu_count() or 1, int(status.total / 2**30 // 2)))


def run_step(core, log, cmd, cwd, env, value, text, until=None):
    core.progress(value, text)
    log.write(f"\n=== {text}\n{subprocess.list2cmdline(map(str, cmd))}\n")
    tail, last = collections.deque(maxlen=8), value
    p = subprocess.Popen([str(c) for c in cmd], cwd=cwd, env=env, text=True, errors="replace",
                         encoding="utf-8", stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    for line in p.stdout:
        log.write(line)
        tail.append(line.rstrip())
        m = re.match(r"\[(\d+)/(\d+)\]", line)
        if until and m and int(m[2]):
            now = value + (until - value) * int(m[1]) / int(m[2])
            if now - last >= .01:
                core.progress(now, f"Compiling {m[1]}/{m[2]}")
                last = now
    if p.wait():
        log.flush()
        raise core.Fail("\n".join(tail) + f"\n{text} failed. Full log: {log.name}", p.returncode or 1)


def build(core, data, rom, info, accepted, ms_accepted):
    """Build the game in data\\build from the verified ROM bytes."""
    check_release(core.HERE)
    cache = data / "cache"
    cache.mkdir(parents=True, exist_ok=True)
    require_consent(core, cache, info, accepted, ms_accepted)
    game, stamp = data / "build", data / "build" / "stamp.json"
    game.mkdir(parents=True, exist_ok=True)
    stamp.unlink(missing_ok=True)
    (game / "pw64.eu.z64").write_bytes(rom)

    with short_path(data) as short:
        tools = unpack_tools(core, core.HERE, short / "cache")
        saved = dict(os.environ)
        try:
            use_tools(tools)
            modules = {path: fetch_module(core, short / "cache", path, pin, accepted)
                       for path, pin in info["fetch"].items()}
            windows_sdk(core, tools, cache)
            compile_game(core, short, tools, modules, game)
        finally:
            os.environ.clear()
            os.environ.update(saved)
        # Only after success: a repeated attempt then starts without unpacking again.
        for folder in (short / "src", tools, short / "cache" / "zig"):
            clean_up(folder)


def compile_game(core, short, tools, modules, game):
    with open(short / "build.log", "w", encoding="utf-8") as log:
        src = short / "src"
        remove_tree(src)
        core.unpack(core.HERE / SOURCE_ARCHIVE, src, .04, .08, "Unpacking the sources")
        for path, cached in modules.items():
            remove_tree(src / path)
            shutil.copytree(cached, src / path)
        # RT64 preprocesses its shaders with a plain "clang". The release has clang-cl only,
        # which is the same compiler and behaves like clang with --driver-mode=gcc.
        rt64 = src / "lib" / "RT64" / "CMakeLists.txt"
        text = rt64.read_text(encoding="utf-8")
        if "COMMAND clang -x c " not in text:
            raise RuntimeError("RT64 changed its shader preprocessing; this release does not fit it.")
        rt64.write_text(text.replace("COMMAND clang -x c ", "COMMAND ${CMAKE_C_COMPILER} --driver-mode=gcc -x c "),
                        encoding="utf-8")
        recompilers = src / "lib" / "N64ModernRuntime" / "N64Recomp" / "build-linux"
        recompilers.mkdir(parents=True, exist_ok=True)
        for f in [*(tools / "recompiler").iterdir(), *(tools / "redist").iterdir()]:
            shutil.copy2(f, recompilers / f.name)

        env = tool_env(tools)
        env.update(sdk_variables(short / "cache" / SDK_DIR))
        python = tools / "python" / "python.exe"
        llvm = tools / "llvm" / "bin"
        env.update(PW64_MIPS_ZIG=str(tools / "zig" / "zig.exe"),
                   ZIG_LOCAL_CACHE_DIR=str(short / "cache" / "zig"),
                   ZIG_GLOBAL_CACHE_DIR=str(short / "cache" / "zig"))
        out = src / "eu" / "build-windows"

        run_step(core, log, [python, "eu/tools/build_eu_elf.py", short / "build" / "pw64.eu.z64"],
                 src, env, .09, "Reading your ROM")
        run_step(core, log, [python, "eu/tools/recompile_eu.py"], src, env, .28, "Recompiling the game")
        run_step(core, log, [python, "eu/tools/build_patches_eu.py"], src, env, .38, "Applying patches")
        run_step(core, log, [
            tools / "cmake" / "bin" / "cmake.exe", "-S", src / "eu", "-B", out, "-G", "Ninja",
            f"-DCMAKE_C_COMPILER={(llvm / 'clang-cl.exe').as_posix()}",
            f"-DCMAKE_CXX_COMPILER={(llvm / 'clang-cl.exe').as_posix()}",
            f"-DCMAKE_LINKER={(llvm / 'lld-link.exe').as_posix()}",
            f"-DCMAKE_AR={(llvm / 'llvm-lib.exe').as_posix()}",
            f"-DCMAKE_RC_COMPILER={(llvm / 'llvm-rc.exe').as_posix()}",
            f"-DCMAKE_MT={(llvm / 'llvm-mt.exe').as_posix()}",
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release",
            "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
            "-DPW64_WITH_RUNTIME=ON", "-DPW64_WITH_RECOMPILED=ON",
            "-DPW64_WITH_FRONTEND=ON", "-DPW64_WITH_PATCHES=ON"], src, env, .43, "Configuring")
        run_step(core, log, [tools / "cmake" / "bin" / "cmake.exe", "--build", out, "--target",
                             "Thermic64Recomp", "-j", build_jobs()], src, env, .48, "Compiling", until=.97)

        core.progress(0.98, "Installing")
        remove_tree(game / "assets")
        shutil.copytree(out / "assets", game / "assets")
        exe = out / f"{core.EXE}.exe"
        for f in [exe, *out.glob("*.dll"), *(tools / "redist").glob("*.dll")]:
            shutil.copy2(f, game / f.name)
        # Keeps settings, saves and the log next to the game, in the data folder.
        (game / "portable.txt").write_text("Settings and saves are kept in this folder.\n")


def remove_tree(folder):
    """rmtree that also removes the read-only files git leaves behind."""
    def retry(function, path, _):
        os.chmod(path, 0o700)
        function(path)
    if Path(folder).exists():
        shutil.rmtree(folder, onerror=retry)


# ------------------------------------------------------------ play, dialogs ----
def run_game(exe, args, env):
    with open(exe.parent / "thermic64.log", "w", encoding="utf-8") as log:
        return subprocess.run([str(exe), *args], cwd=exe.parent, env=env, stdout=log,
                              stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NO_WINDOW).returncode


def message(title, text, flags, timeout_ms=None):
    user32 = ctypes.windll.user32
    if timeout_ms:  # never hang where nobody can see or close the window
        return user32.MessageBoxTimeoutW(None, text, title, flags, 0, timeout_ms)
    return user32.MessageBoxW(None, text, title, flags)


def dialog(kind, text):
    """Same contract as the Linux dialogs of Thermic64."""
    if kind == "error":
        message("Thermic64", text, 0x10)
        return True
    if kind == "yesno":
        return message("Thermic64", text, 0x24) == 6
    from ctypes import wintypes

    class OpenFileName(ctypes.Structure):
        _fields_ = [("size", wintypes.DWORD), ("owner", wintypes.HWND), ("instance", wintypes.HINSTANCE),
                    ("filter", wintypes.LPCWSTR), ("custom_filter", wintypes.LPWSTR),
                    ("max_custom", wintypes.DWORD), ("filter_index", wintypes.DWORD),
                    ("file", wintypes.LPWSTR), ("max_file", wintypes.DWORD),
                    ("file_title", wintypes.LPWSTR), ("max_file_title", wintypes.DWORD),
                    ("initial_dir", wintypes.LPCWSTR), ("title", wintypes.LPCWSTR),
                    ("flags", wintypes.DWORD), ("file_offset", wintypes.WORD),
                    ("extension", wintypes.WORD), ("default_ext", wintypes.LPCWSTR),
                    ("data", wintypes.LPARAM), ("hook", ctypes.c_void_p),
                    ("template", wintypes.LPCWSTR), ("reserved1", ctypes.c_void_p),
                    ("reserved2", wintypes.DWORD), ("flags_ex", wintypes.DWORD)]
    buffer = ctypes.create_unicode_buffer(4096)
    ofn = OpenFileName()
    ofn.size = ctypes.sizeof(ofn)
    ofn.filter = "N64 ROM\0*.z64;*.n64;*.v64;*.zip\0All files\0*.*\0\0"
    ofn.file = ctypes.cast(buffer, wintypes.LPWSTR)
    ofn.max_file = len(buffer)
    ofn.title = text
    ofn.flags = 0x1000 | 0x800 | 0x8  # file and path must exist, keep the current folder
    return buffer.value if ctypes.windll.comdlg32.GetOpenFileNameW(ctypes.byref(ofn)) else ""
