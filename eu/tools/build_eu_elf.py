#!/usr/bin/env python3
"""Milestone 1 (EU): Build thermic64.eu.elf from pure splat disassembly.

Does not touch lib/Pilotwings64Decomp or any US files. Accepts a .z64, .v64,
.n64 or single-ROM .zip of the European version, converts to big-endian .z64
if needed, verifies SHA-1, runs splat, assembles with GNU binutils
(mips-linux-gnu-as/ld), and verifies that objcopy -O binary reproduces the EU
ROM byte-for-byte. In Python so that Windows needs no shell.

    python3 eu/tools/build_eu_elf.py <europe-rom.z64|.v64|.n64|.zip>
"""
import concurrent.futures, hashlib, os, re, shutil, subprocess, sys, zipfile
from pathlib import Path

# abspath, not resolve(): on Windows resolve() would undo a drive letter that
# was mapped to shorten the path.
EU_DIR = Path(os.path.abspath(__file__)).parent.parent
REPO = EU_DIR.parent
DECOMP = REPO / "lib" / "Pilotwings64Decomp"
WORK = EU_DIR / "work"
EU_SHA1 = "fa4e0a1941eea83e09ca00197569e2464d70ecb0"


def run(cmd, cwd=None):
    subprocess.run([str(c) for c in cmd], cwd=cwd, check=True)


def verified_rom(path):
    """The dump as a big-endian image."""
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as zf:
            entries = [n for n in zf.namelist() if n.lower().endswith((".z64", ".n64", ".v64"))]
            if len(entries) != 1:
                sys.exit(f"ZIP holds {len(entries)} ROMs; expected exactly 1.")
            raw = zf.read(entries[0])
    else:
        raw = path.read_bytes()
    head = raw[:4]
    if head == b"\x80\x37\x12\x40":
        data = raw
    elif head == b"\x37\x80\x40\x12":
        print("byte-swapped (.v64) image: converting to big-endian .z64")
        b = bytearray(raw)
        b[0::2], b[1::2] = raw[1::2], raw[0::2]
        data = bytes(b)
    elif head == b"\x40\x12\x37\x80":
        print("little-endian (.n64) image: converting to big-endian .z64")
        b = bytearray(raw)
        for i in range(0, len(raw), 4):
            b[i:i + 4] = raw[i:i + 4][::-1]
        data = bytes(b)
    else:
        sys.exit("Not an N64 ROM: unrecognised header magic.")
    got = hashlib.sha1(data).hexdigest()
    if got != EU_SHA1:
        sys.exit(f"This is not the European version.\n  got:      {got}\n  required: {EU_SHA1}")
    print(f"EU dump verified: {got}")
    return data


def has_splat(python):
    return subprocess.run([str(python), "-c", "import splat"], capture_output=True).returncode == 0


def splat_python():
    """The decompilation's environment if it is there, else this Python, else our own."""
    for venv in (DECOMP / ".venv",):
        python = venv / "bin" / "python3"
        if os.access(python, os.X_OK) and has_splat(python):
            return python
    if has_splat(sys.executable):
        return Path(sys.executable)
    python = WORK / ".venv" / "bin" / "python3"
    if not os.access(python, os.X_OK):
        print("=== creating Python venv for splat ===")
        run([sys.executable, "-m", "venv", WORK / ".venv"])
    if not has_splat(python):
        run([python, "-m", "pip", "install", "-q", "-r", DECOMP / "requirements.txt"])
    return python


def assemble():
    """Assemble every generated .s and wrap every .bin into .o matching splat's linker script."""
    include = DECOMP / "include"
    script = (WORK / "build" / "thermic64.eu.ld").read_text(encoding="utf-8")
    objects = sorted(set(re.findall(r"(build/[^\s\(\)]+\.o)", script)))
    print(f"Linker script references {len(objects)} object files")

    def build(obj_rel):
        obj = WORK / obj_rel
        obj.parent.mkdir(parents=True, exist_ok=True)
        src_rel = obj_rel[len("build/"):-2]  # without build/ and .o: the source in work/
        source = WORK / src_rel
        if not source.exists():
            for ext in (".s", ".bin"):
                if (WORK / (src_rel + ext)).exists():
                    source = WORK / (src_rel + ext)
                    break
        if not source.exists():
            raise FileNotFoundError(f"Missing source for {obj_rel}: {source}")
        if source.suffix == ".s":
            cmd = ["mips-linux-gnu-as", "-EB", "-mtune=vr4300", "-march=vr4300", "-mabi=32",
                   "-I", str(include), "-I", str(source.parent), str(source), "-o", str(obj)]
        elif source.suffix == ".bin":
            cmd = ["mips-linux-gnu-ld", "-r", "-b", "binary", str(source), "-o", str(obj)]
        else:
            raise RuntimeError(f"Unexpected source type: {source}")
        r = subprocess.run(cmd, cwd=WORK, capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"Failed building {obj_rel}:\n{r.stderr}\n{r.stdout}")

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        for done in concurrent.futures.as_completed([pool.submit(build, o) for o in objects]):
            done.result()
    print("All objects assembled cleanly.")


def main(argv):
    sys.stdout.reconfigure(line_buffering=True)  # in step with the output of the tools
    if len(argv) != 1 or not Path(argv[0]).is_file():
        sys.exit("usage: python3 eu/tools/build_eu_elf.py <europe-rom.z64>")
    for tool in ("mips-linux-gnu-as", "mips-linux-gnu-ld", "mips-linux-gnu-objcopy"):
        if not shutil.which(tool):
            sys.exit(f"Missing '{tool}'. Install: sudo apt install binutils-mips-linux-gnu")
    (WORK / "config").mkdir(parents=True, exist_ok=True)

    rom = verified_rom(Path(argv[0]))
    (WORK / "baserom.eu.z64").write_bytes(rom)
    (EU_DIR / "thermic64.eu.z64").write_bytes(rom)
    python = splat_python()

    for name in ("asm", "bin", "build"):
        shutil.rmtree(WORK / name, ignore_errors=True)
    (WORK / "build").mkdir()
    for name in ("thermic64.eu.yaml", "symbol_addrs.txt"):
        shutil.copyfile(EU_DIR / "config" / name, WORK / "config" / name)

    print("=== running splat split on EU ROM ===")
    run([python, "-m", "splat", "split", "config/thermic64.eu.yaml"], cwd=WORK)
    print("=== assembling EU disassembly ===")
    assemble()

    print("=== linking thermic64.eu.elf ===")
    run(["mips-linux-gnu-ld",
         "-T", "build/thermic64.eu.ld",
         "-T", (DECOMP / "config" / "us" / "sym" / "hardware_regs.ld").as_posix(),
         "-T", (DECOMP / "config" / "us" / "sym" / "pif_syms.ld").as_posix(),
         "-T", "build/undefined_funcs_auto.txt",
         "-T", "build/undefined_syms_auto.txt",
         "--no-check-sections",
         "-Map", "build/thermic64.eu.map",
         "-o", "build/thermic64.eu.elf"], cwd=WORK)

    print("=== verifying byte-for-byte match ===")
    rebuilt = WORK / "build" / "thermic64.eu.rebuilt.z64"
    run(["mips-linux-gnu-objcopy", "-O", "binary", "build/thermic64.eu.elf",
         "build/thermic64.eu.rebuilt.z64"], cwd=WORK)
    data = rebuilt.read_bytes()
    if hashlib.sha1(data).hexdigest() != EU_SHA1:
        print("ERROR: Rebuilt EU ROM does NOT match original!", file=sys.stderr)
        print(f"  rebuilt:  {hashlib.sha1(data).hexdigest()} ({len(data)} bytes)\n"
              f"  expected: {EU_SHA1} ({len(rom)} bytes)", file=sys.stderr)
        differences = (i for i, (a, b) in enumerate(zip(rom, data)) if a != b)
        for _, i in zip(range(20), differences):
            print(f"  at 0x{i:X}: {rom[i]:02X} became {data[i]:02X}", file=sys.stderr)
        return 3

    shutil.copyfile(WORK / "build" / "thermic64.eu.elf", EU_DIR / "thermic64.eu.elf")
    print(f"=== OK: wrote eu/thermic64.eu.elf (rebuilt binary is byte-identical: {EU_SHA1}) ===")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
