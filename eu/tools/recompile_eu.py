#!/usr/bin/env python3
"""Milestone 2 (EU): Run N64Recomp and RSPRecomp over eu/thermic64.eu.elf and
eu/thermic64.eu.z64. In Python so that Windows needs no shell.

    python3 eu/tools/recompile_eu.py
"""
import os, shutil, subprocess, sys
from pathlib import Path

EU_DIR = Path(os.path.abspath(__file__)).parent.parent  # not resolve(), see build_eu_elf.py
BIN = EU_DIR.parent / "lib" / "N64ModernRuntime" / "N64Recomp" / "build-linux"
SUFFIX = ".exe" if os.name == "nt" else ""
FUNCS = EU_DIR / "RecompiledFuncs"


def main():
    sys.stdout.reconfigure(line_buffering=True)
    recompiler, rsp = BIN / f"N64Recomp{SUFFIX}", BIN / f"RSPRecomp{SUFFIX}"
    for tool in (recompiler, rsp):
        if not os.access(tool, os.X_OK):
            sys.exit(f"{tool.stem} is not built -- run tools/wsl_build_recompiler.sh first")
    for name in ("thermic64.eu.elf", "thermic64.eu.z64"):
        if not (EU_DIR / name).is_file():
            sys.exit("EU ELF/ROM missing -- run eu/tools/build_eu_elf.sh <eu-dump> first")

    shutil.rmtree(FUNCS, ignore_errors=True)
    FUNCS.mkdir()

    def run(*cmd, cwd=EU_DIR, **kwargs):
        subprocess.run([str(c) for c in cmd], cwd=cwd, check=True, **kwargs)

    print("=== N64Recomp (EU): the game ===")
    log = FUNCS / "recompile.log"
    with open(log, "w", encoding="utf-8") as errors:
        code = subprocess.run([str(recompiler), "recomp/thermic64.eu.toml"], cwd=EU_DIR,
                              stderr=errors).returncode
    notes = [l for l in log.read_text(encoding="utf-8", errors="replace").splitlines()
             if not l.startswith("[WARN]")]
    print("\n".join(notes[-30 if code else -10:]), file=sys.stderr if code else sys.stdout)
    if code:
        return 1
    header = (FUNCS / "funcs.h").read_text(encoding="utf-8", errors="replace").splitlines()
    if not header or "#endif" not in header[-1]:
        sys.exit("eu/RecompiledFuncs/funcs.h is truncated")

    print("=== reference symbols (dump.toml, data_dump.toml) ===")
    context = FUNCS / "context"
    context.mkdir()
    run(recompiler, "../../recomp/thermic64.eu.toml", "--dump-context", cwd=context,
        stdout=subprocess.DEVNULL)

    print("=== declarations for runtime-provided libultra ===")
    run(sys.executable, "tools/gen_reimplemented_decls_eu.py")

    print("=== RSPRecomp (EU): aspMain audio microcode ===")
    run(rsp, "recomp/aspMain.eu.toml")

    declarations = (FUNCS / "funcs.h").read_text(encoding="utf-8", errors="replace").splitlines()
    print(f"\nEU files        : {len(list(FUNCS.glob('*.c')))}")
    print(f"EU declarations : {sum(';' in l for l in declarations)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
