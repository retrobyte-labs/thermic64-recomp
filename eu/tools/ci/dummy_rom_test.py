"""Run the whole setup of a release (Windows or Linux) with an empty stand-in for the ROM.

    python eu/tools/ci/dummy_rom_test.py <release folder> <work folder>

Works on a copy whose checksum is replaced. The "ROM" is only zeros, so the game
could never run; the test shows that every shipped tool runs, from a folder with
spaces, up to a linked program. On Windows it first gives up the right to create
symbolic links: CI machines have it, players normally do not.
"""
import hashlib, os, re, shutil, subprocess, sys, tarfile
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")
release, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
copy = work / "Recomp Library" / "Thermic64"
data = work / "Recomp Library" / "data"
shutil.copytree(release, copy, symlinks=True)
windows = os.name == "nt"


def drop_symlink_right():
    """Turn developer mode off and remove the privilege from this process and its children."""
    import ctypes, winreg
    from ctypes import wintypes

    with winreg.CreateKeyEx(winreg.HKEY_LOCAL_MACHINE,
                            r"SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock", 0,
                            winreg.KEY_SET_VALUE) as key:
        winreg.SetValueEx(key, "AllowDevelopmentWithoutDevLicense", 0, winreg.REG_DWORD, 0)

    class Luid(ctypes.Structure):
        _fields_ = [("low", wintypes.DWORD), ("high", wintypes.LONG)]

    class Privileges(ctypes.Structure):
        _fields_ = [("count", wintypes.DWORD), ("luid", Luid), ("attributes", wintypes.DWORD)]

    advapi32, kernel32 = ctypes.WinDLL("advapi32"), ctypes.WinDLL("kernel32")
    kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    advapi32.OpenProcessToken.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)]
    advapi32.AdjustTokenPrivileges.argtypes = [wintypes.HANDLE, wintypes.BOOL, ctypes.c_void_p,
                                               wintypes.DWORD, ctypes.c_void_p, ctypes.c_void_p]
    token = wintypes.HANDLE()
    assert advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), 0x20 | 0x8, ctypes.byref(token))
    change = Privileges(1, Luid(), 0x4)  # SE_PRIVILEGE_REMOVED
    assert advapi32.LookupPrivilegeValueW(None, "SeCreateSymbolicLinkPrivilege", ctypes.byref(change.luid))
    assert advapi32.AdjustTokenPrivileges(token, False, ctypes.byref(change), 0, None, None)
    try:
        os.symlink(".", work / "symlink probe", target_is_directory=True)
    except OSError as error:
        assert error.winerror == 1314, error
        print("symbolic links are not allowed, as for a normal user")
    else:
        sys.exit("this test can still create symbolic links")


if windows:
    drop_symlink_right()
launcher = [str(copy / "Thermic64.exe")] if windows else [sys.executable, str(copy / "Thermic64")]

rom = bytearray(8 * 1024 * 1024)
rom[:4] = b"\x80\x37\x12\x40"
rom[0x20:0x34] = b"Pilot Wings64".ljust(20)  # splat writes the header as text
rom[0x3B:0x3F] = b"NPWP"
rom_path = work / "Recomp Library" / "dummy rom.z64"
rom_path.write_bytes(rom)
sha1 = hashlib.sha1(rom).hexdigest()
real = "fa4e0a1941eea83e09ca00197569e2464d70ecb0"


def size_of(path):
    files = [p for p in ([path] if path.is_file() else path.rglob("*")) if p.is_file()]
    return f"{sum(p.stat().st_size for p in files) / 2**20:8.0f} MB {len(files):6} files"


print("release folder:", size_of(copy))
# A release packs its sources: unpack them to change them, then pack again.
source = copy / "source"
packed = (copy / "source.tar.xz").is_file()
if packed:
    source = work / "source"
    with tarfile.open(copy / "source.tar.xz") as tar:
        tar.extractall(source, filter="data")
for path in (copy / "Thermic64", source / "eu/tools/build_eu_elf.py", source / "eu/config/thermic64.eu.yaml"):
    name = path.name
    text = path.read_bytes()
    assert real.encode() in text, name
    path.write_bytes(text.replace(real.encode(), sha1.encode()))

# Instruction patches and hooks name real instructions; zeros have none.
toml = source / "eu" / "recomp" / "thermic64.eu.toml"
text = re.sub(r"^\[\[patches\.(instruction|hook)\]\].*?(?=^\[|\Z)", "",
              toml.read_text(encoding="utf-8"), flags=re.S | re.M)
toml.write_text(text, encoding="utf-8", newline="\n")
if packed:
    with tarfile.open(copy / "source.tar.xz", "w:xz", preset=0) as tar:
        for path in sorted(source.iterdir()):
            tar.add(path, arcname=path.name)
    shutil.rmtree(source)

# Piped on purpose: Thermic64.exe has no console and passes its output on only then.
result = subprocess.run([*launcher, "--prepare", f"--game={rom_path}", "--data", str(data),
                         "--accept-downloads", *(["--accept-ms-license"] if windows else [])],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
log = data / "build.log"
if result.returncode:
    output = result.stdout.decode("utf-8", errors="replace")
    print("\n".join(output.replace("\r", "\n").splitlines()[-60:]))
    if log.is_file():
        print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-150:]))
    sys.exit(f"setup failed with {result.returncode}")
exe = data / "build" / ("Thermic64Recomp.exe" if windows else "Thermic64Recomp")
assert exe.is_file()
for path in sorted([*data.iterdir(), *(data / "cache").glob("*")] if (data / "cache").is_dir() else data.iterdir()):
    print(f"data/{path.relative_to(data).as_posix():40}", size_of(path))
if windows:  # unpacked tools and sources are removed after a successful build
    assert not (data / "src").exists() and not list((data / "cache").glob("tools-*"))
env = dict(os.environ)
if not windows:
    env["LD_LIBRARY_PATH"] = str(exe.parent / "lib")
version = subprocess.run([str(exe), "--version"], capture_output=True, text=True, cwd=exe.parent, env=env, timeout=60)
print("--version:", version.returncode, version.stdout, version.stderr)
if version.returncode < 0 or version.returncode >= (0xC0000000 if windows else 126):
    sys.exit("the built program does not start")
again = subprocess.run([*launcher, "--prepare", "--data", str(data)],
                       capture_output=True, text=True)
print(again.stdout)
assert again.returncode == 0 and "Already built" in again.stdout
print("dummy setup passed")
