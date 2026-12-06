# Thermic64: Recompiled — Europe (PAL) build

Isolated European (`NPWP`, rev 0) build extension for the US base port in this repository.
All EU configuration, symbols, scripts, and build logic live exclusively under `eu/` so US-base updates can be pulled without merge conflicts.

## Target ROM

- **European version of the game** (`NPWP`, Revision 0, 8 MiB)
- Big-endian (`.z64`) SHA-1: `fa4e0a1941eea83e09ca00197569e2464d70ecb0`
- Big-endian (`.z64`) XXH3-64: `0xE4448DEC4A0BA0FF`
- `.z64`, `.v64`, `.n64`, or single-ROM `.zip` inputs are converted automatically.

## Building on Linux / WSL2 (Ubuntu 24.04 for SteamOS glibc <= 2.41)

```bash
# Full EU build (Milestone 1 ELF via splat -> Milestone 2 N64Recomp/RSPRecomp -> Milestone 3 patches -> executable)
bash eu/tools/build_linux_eu.sh ~/roms/pw64.eu.z64

# Run
./eu/build-linux/Thermic64Recomp

# Package SteamOS AppImage (checks glibc <= 2.41)
bash eu/tools/make_appimage_eu.sh 0.1.1-eu
```

### Building step-by-step

1. `bash eu/tools/build_eu_elf.sh ~/roms/pw64.eu.z64` — splits and reassembles a byte-identical `eu/thermic64.eu.elf`.
2. `bash eu/tools/recompile_eu.sh` — runs `N64Recomp` and `RSPRecomp`.
3. `python3 eu/tools/build_patches_eu.py` — compiles and recompiles all 23 C patches (adapting `hud.c` and `widescreen.c` for EU without modifying upstream `patches/`).
4. `bash eu/tools/build_linux_eu.sh` — incremental rebuild (pass `--no-patches` to build without C patches).

The US build (`bash tools/build_linux.sh`) remains completely unchanged. Never commit ROMs or generated files (all ignored by `eu/.gitignore`).
