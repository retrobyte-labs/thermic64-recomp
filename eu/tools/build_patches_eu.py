"""Build the port's C patches for the European version, isolated under eu/.

Compiles the upstream patches/*.c without editing any upstream file:
  - clocks.c, framerate.c, gfx.c, interpolation.c are compiled verbatim.
  - hud.c is adapted in eu/build/patches/gen_src/ for EU's FontMessage layout
    (s16 str16[46], size 0x74) and sFontSprite.rsp_dl stride (8304 vs 7944).
  - widescreen.c is adapted in eu/build/patches/gen_src/ for EU's uvVtxRect
    (gDPFillRectangle instead of gSPTextureRectangle).

    python3 eu/tools/build_patches_eu.py
"""

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

EU_DIR = Path(__file__).resolve().parent.parent
REPO = EU_DIR.parent
PATCHES = REPO / "patches"
DECOMP = REPO / "lib" / "Pilotwings64Decomp"
OUT = EU_DIR / "build" / "patches"
GEN_SRC = OUT / "gen_src"
RECOMPILED = EU_DIR / "RecompiledPatches"
N64RECOMP = REPO / "lib" / "N64ModernRuntime" / "N64Recomp" / "build-linux" / (
    "N64Recomp.exe" if os.name == "nt" else "N64Recomp")

CFLAGS = [
    "-target", "mips", "-mips2", "-mabi=32", "-O2", "-G0",
    "-mno-abicalls", "-mno-odd-spreg", "-mno-check-zero-division",
    "-fomit-frame-pointer", "-ffast-math", "-fno-unsafe-math-optimizations",
    "-fno-builtin", "-ffreestanding", "-nostdinc",
    "-Wall", "-Wno-incompatible-library-redeclaration", "-Wno-unused-parameter",
    "-Wno-unknown-pragmas", "-Wno-unused-variable", "-Wno-missing-braces",
    "-Wno-unsupported-floating-point-opt", "-Wno-pointer-sign", "-Wno-int-conversion",
]

DEFINES = [
    "-D_LANGUAGE_C", "-D_FINALROM", "-DNDEBUG", "-DTARGET_N64", "-DVERSION_US",
    "-DBUILD_VERSION=VERSION_D", "-DRECOMP_BUILD", "-D__sgi",
]

INCLUDES = [
    EU_DIR / "patches",
    PATCHES,
    DECOMP, DECOMP / "src", DECOMP / "include", DECOMP / "include" / "kernel",
    DECOMP / "include" / "libultra", DECOMP / "include" / "libultra" / "PR",
    DECOMP / "include" / "libultra" / "compiler" / "ido",
    REPO / "lib" / "RT64" / "include",
]


def run_cmd(args, **kwargs):
    args = [str(a) for a in args]
    result = subprocess.run(args, cwd=REPO, **kwargs)
    if result.returncode != 0:
        if kwargs.get("capture_output"):
            sys.stderr.write(result.stdout or "")
            sys.stderr.write(result.stderr or "")
        sys.exit(f"failed: {' '.join(args[:5])} ...")
    return result


def rel(path: Path) -> str:
    return path.resolve().relative_to(REPO).as_posix()


def find_llvm():
    # The Windows release brings Zig, which holds a Clang and an lld with the
    # MIPS target; the LLVM builds for Windows leave it out.
    zig = os.environ.get("PW64_MIPS_ZIG")
    if zig:
        return [zig, "clang"], [zig, "ld.lld"]
    probe = (
        'for v in 21 20 19 18 17 16 15 ""; do '
        's=${v:+-$v}; '
        'c=$(command -v clang$s || true); '
        'l=$(command -v ld.lld$s || ls /usr/lib/llvm$s/bin/ld.lld 2>/dev/null || true); '
        '[ -n "$c" ] && [ -z "$CLANG" ] && CLANG=$c; '
        '[ -n "$l" ] && [ -z "$LLD" ] && LLD=$l; '
        'done; echo "$CLANG"; echo "$LLD"'
    )
    out = run_cmd(["bash", "-c", probe], capture_output=True, text=True).stdout.splitlines()
    clang, lld = (out + ["", ""])[:2]
    if not clang.strip() or not lld.strip():
        sys.exit("clang and ld.lld were not both found.")
    return [clang.strip()], [lld.strip()]


def adapt_source(src: Path) -> Path:
    """Apply verified EU-specific & split-screen adjustments in build dir (0 upstream edits)."""
    if src.name == "gfx.c":
        text = src.read_text(encoding="utf-8")
        old_inc = '#include "patches.h"'
        new_inc = '#include "patches.h"\n#include "splitscreen.h"'
        assert old_inc in text, "EU adapter: expected patches.h include in patches/gfx.c"
        text = text.replace(old_inc, new_inc, 1)

        old_clear = (
            "    s32 fullFrame = (gGfxViewX0 == 0) && (gGfxViewX1 == SCREEN_WIDTH) && (gGfxViewY0 == 0) && (gGfxViewY1 == SCREEN_HEIGHT);\n"
            "\n"
            "    gDPPipeSync(gGfxDisplayListHead++);\n"
            "    gDPSetCycleType(gGfxDisplayListHead++, G_CYC_FILL);\n"
            "    gDPSetColorImage(gGfxDisplayListHead++, G_IM_FMT_RGBA, G_IM_SIZ_16b, SCREEN_WIDTH, osVirtualToPhysical(gGfxFbCurrPtr));\n"
            "    gDPSetFillColor(gGfxDisplayListHead++, GPACK_RGBA5551(r, g, b, a) << 16 | GPACK_RGBA5551(r, g, b, a));\n"
            "    if (fullFrame) {\n"
            "        // Both measured from their own edge: 0 under RIGHT is the right edge\n"
            "        // (see gEXSetScissorWideFrame in patches.h).\n"
            "        gEXSetScissorWideFrame(gGfxDisplayListHead++);\n"
            "        gEXFillRectangle(gGfxDisplayListHead++, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT, 0, 0, 0, SCREEN_HEIGHT - 1);\n"
            "    } else {"
        )
        new_clear = (
            "    s32 fullWidth = (gGfxViewX0 == 0) && (gGfxViewX1 == SCREEN_WIDTH);\n"
            "\n"
            "    gDPPipeSync(gGfxDisplayListHead++);\n"
            "    gDPSetCycleType(gGfxDisplayListHead++, G_CYC_FILL);\n"
            "    gDPSetColorImage(gGfxDisplayListHead++, G_IM_FMT_RGBA, G_IM_SIZ_16b, SCREEN_WIDTH, osVirtualToPhysical(gGfxFbCurrPtr));\n"
            "    gDPSetFillColor(gGfxDisplayListHead++, GPACK_RGBA5551(r, g, b, a) << 16 | GPACK_RGBA5551(r, g, b, a));\n"
            "    if (fullWidth) {\n"
            "        s32 sy0 = SCREEN_HEIGHT - gGfxViewY1;\n"
            "        s32 sy1 = SCREEN_HEIGHT - gGfxViewY0;\n"
            "        gEXSetScissor(gGfxDisplayListHead++, G_SC_NON_INTERLACE, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT, 0, sy0, 0, sy1);\n"
            "        gEXFillRectangle(gGfxDisplayListHead++, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT, 0, sy0, 0, sy1 - 1);\n"
            "    } else {"
        )
        assert old_clear in text, "EU adapter: expected uvGfxClearScreen block in patches/gfx.c"
        text = text.replace(old_clear, new_clear, 1)

        out = GEN_SRC / "gfx.c"
        out.write_text(text, encoding="utf-8", newline="\n")
        return out

    if src.name == "hud.c":
        text = src.read_text(encoding="utf-8")
        old_inc = '#include "patches.h"'
        new_inc = '#include "patches.h"\n#include "splitscreen.h"'
        assert old_inc in text, "EU adapter: expected patches.h include in patches/hud.c"
        text = text.replace(old_inc, new_inc, 1)

        # 1. EU FontMessage has s16 str16[46] (size 0x74 = 116 bytes) instead of str16[44] (0x70 = 112)
        old_msg = "    s16 str16[44];\n    ParsedUVFT* font;\n} FontMessage; // size = 0x70"
        new_msg = "    s16 str16[46];\n    ParsedUVFT* font;\n} FontMessage; // size = 0x74 (EU)"
        assert old_msg in text, "EU adapter: expected FontMessage definition in patches/hud.c"
        text = text.replace(old_msg, new_msg, 1)

        # 2. EU sFontSprite.rsp_dl stride per framebuffer is 8304 (519*16) instead of 7944
        old_stride = "sFontCursor = &sFontSprite.rsp_dl[gGfxFbIndex * 7944];"
        new_stride = "sFontCursor = &sFontSprite.rsp_dl[gGfxFbIndex * 8304];"
        assert old_stride in text, "EU adapter: expected 7944 stride in patches/hud.c"
        text = text.replace(old_stride, new_stride, 1)

        # 3. Widescreen HUD scissor (safe for Vulkan/RT64 horizontalMisalignment) & split-screen clipping
        old_sc = "    gEXSetScissorWideFrame(gGfxDisplayListHead++);"
        assert text.count(old_sc) == 2, "EU adapter: expected 2 gEXSetScissorWideFrame calls in patches/hud.c"
        # First occurrence: alignBegin (HUD sprites & digits) -> ulx=1 avoids negative Vulkan scissor.x
        text = text.replace(old_sc, "    splitSetHudScissor(gSplitRenderPlayer);", 1)
        # Second occurrence: fullFrameQuad (3D/ortho fade quad) -> full width per active band
        text = text.replace(old_sc, "    if (gSplitRenderPlayer >= 0) { splitSetBandScissor(gSplitRenderPlayer); } else { gEXSetScissorWideFrame(gGfxDisplayListHead++); }", 1)

        # 4. Split-screen: compact half-height HUDs for all supported 2P vehicles
        old_hg = "RECOMP_PATCH void hudDrawHangGlider(HUDState* hud) {\n"
        new_hg = (
            "RECOMP_PATCH void hudDrawHangGlider(HUDState* hud) {\n"
            "    if (gSplitRenderPlayer >= 0) {\n"
            "        s32 yBase = (gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;\n"
            "        alignBegin(ALIGN_LEFT);\n"
            "        hudDrawSpeed(27, yBase + 22, (s32)hud->speed, 1);\n"
            "        hudDrawTimer(27, yBase + 105, hud->elapsedTime);\n"
            "        alignEnd();\n"
            "        alignBegin(ALIGN_RIGHT);\n"
            "        hudSeaLevel(235, yBase + 22, (s32)hud->altSeaLevel);\n"
            "        hudDrawRadar(215, yBase + 105, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);\n"
            "        splitDrawRadarOtherPlayer(215, yBase + 105, hud->att.x, hud->att.y, hud->att.pitch);\n"
            "        alignEnd();\n"
            "        return;\n"
            "    }\n"
        )
        assert old_hg in text, "EU adapter: expected hudDrawHangGlider in patches/hud.c"
        text = text.replace(old_hg, new_hg, 1)

        old_rb = "RECOMP_PATCH void hudDrawRocketPack(HUDState* hud) {\n"
        new_rb = (
            "RECOMP_PATCH void hudDrawRocketPack(HUDState* hud) {\n"
            "    if (gSplitRenderPlayer >= 0) {\n"
            "        s32 yBase = (gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;\n"
            "        alignBegin(ALIGN_LEFT);\n"
            "        hudDrawSpeed(27, yBase + 22, (s32)hud->speed, 0);\n"
            "        hudDrawFuel(98, yBase + 22, hud->fuel);\n"
            "        hudDrawTimer(27, yBase + 105, hud->elapsedTime);\n"
            "        alignEnd();\n"
            "        alignBegin(ALIGN_RIGHT);\n"
            "        hudSeaLevel(235, yBase + 22, (s32)hud->altSeaLevel);\n"
            "        hudDrawRadar(215, yBase + 105, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);\n"
            "        splitDrawRadarOtherPlayer(215, yBase + 105, hud->att.x, hud->att.y, hud->att.pitch);\n"
            "        alignEnd();\n"
            "        return;\n"
            "    }\n"
        )
        assert old_rb in text, "EU adapter: expected hudDrawRocketPack in patches/hud.c"
        text = text.replace(old_rb, new_rb, 1)

        old_gc = "RECOMP_PATCH void hudDrawGyrocopter(HUDState* hud) {\n"
        new_gc = (
            "RECOMP_PATCH void hudDrawGyrocopter(HUDState* hud) {\n"
            "    if (gSplitRenderPlayer >= 0) {\n"
            "        s32 yBase = (gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;\n"
            "        alignBegin(ALIGN_LEFT);\n"
            "        hudDrawSpeed(27, yBase + 22, (s32)hud->speed, 0);\n"
            "        hudDrawFuel(98, yBase + 22, hud->fuel);\n"
            "        hudDrawThrottle(27, yBase + 52, hud->power);\n"
            "        hudDrawTimer(27, yBase + 105, hud->elapsedTime);\n"
            "        alignEnd();\n"
            "        alignBegin(ALIGN_RIGHT);\n"
            "        hudSeaLevel(235, yBase + 22, (s32)hud->altSeaLevel);\n"
            "        hudDrawRadar(215, yBase + 105, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);\n"
            "        splitDrawRadarOtherPlayer(215, yBase + 105, hud->att.x, hud->att.y, hud->att.pitch);\n"
            "        alignEnd();\n"
            "        if (hud->renderFlags & HUD_RENDER_RETICLE) {\n"
            "            s32 ry = yBase + (SPLIT_HALF_H / 2) - 125 + (s32)((hud->reticleY * (f32)SPLIT_HALF_H) / (f32)SCREEN_HEIGHT);\n"
            "            hudDrawAimReticle((s32)hud->reticleX, ry, 0);\n"
            "        }\n"
            "        return;\n"
            "    }\n"
        )
        assert old_gc in text, "EU adapter: expected hudDrawGyrocopter in patches/hud.c"
        text = text.replace(old_gc, new_gc, 1)

        old_sd = "RECOMP_PATCH void hudDrawSkyDiving(HUDState* hud) {\n"
        new_sd = (
            "RECOMP_PATCH void hudDrawSkyDiving(HUDState* hud) {\n"
            "    if (gSplitRenderPlayer >= 0) {\n"
            "        if (hud->cloudFade != 0) {\n"
            "            uvGfxStatePush();\n"
            "            uvGfxSetFlags(GFX_STATE_XLU | GFX_STATE_TEXTURE_NONE);\n"
            "            fullFrameQuad(0xFF, 0xFF, 0xFF, hud->cloudFade);\n"
            "            uvGfxStatePop();\n"
            "        } else {\n"
            "            s32 yBase = (gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;\n"
            "            alignBegin(ALIGN_LEFT);\n"
            "            hudDrawTimer(27, yBase + 105, hud->elapsedTime);\n"
            "            alignEnd();\n"
            "            alignBegin(ALIGN_RIGHT);\n"
            "            hudSeaLevel(235, yBase + 22, (s32)hud->altSeaLevel);\n"
            "            hudDrawRadar(215, yBase + 105, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);\n"
            "            splitDrawRadarOtherPlayer(215, yBase + 105, hud->att.x, hud->att.y, hud->att.pitch);\n"
            "            alignEnd();\n"
            "        }\n"
            "        return;\n"
            "    }\n"
        )
        assert old_sd in text, "EU adapter: expected hudDrawSkyDiving in patches/hud.c"
        text = text.replace(old_sd, new_sd, 1)

        old_jh = "RECOMP_PATCH void hudDrawJumbleHopper(HUDState* hud) {\n"
        new_jh = (
            "RECOMP_PATCH void hudDrawJumbleHopper(HUDState* hud) {\n"
            "    if (gSplitRenderPlayer >= 0) {\n"
            "        s32 yBase = (gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;\n"
            "        alignBegin(ALIGN_LEFT);\n"
            "        hudDrawSpeed(27, yBase + 22, (s32)hud->speed, 0);\n"
            "        hudDrawTimer(27, yBase + 105, hud->elapsedTime);\n"
            "        alignEnd();\n"
            "        alignBegin(ALIGN_RIGHT);\n"
            "        hudSeaLevel(235, yBase + 22, (s32)hud->altSeaLevel);\n"
            "        hudDrawRadar(215, yBase + 105, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);\n"
            "        splitDrawRadarOtherPlayer(215, yBase + 105, hud->att.x, hud->att.y, hud->att.pitch);\n"
            "        alignEnd();\n"
            "        return;\n"
            "    }\n"
        )
        assert old_jh in text, "EU adapter: expected hudDrawJumbleHopper in patches/hud.c"
        text = text.replace(old_jh, new_jh, 1)

        old_bm = "RECOMP_PATCH void hudDrawBirdman(HUDState* hud) {\n"
        new_bm = (
            "RECOMP_PATCH void hudDrawBirdman(HUDState* hud) {\n"
            "    if (gSplitRenderPlayer >= 0) {\n"
            "        s32 yBase = (gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;\n"
            "        alignBegin(ALIGN_LEFT);\n"
            "        hudDrawSpeed(27, yBase + 22, (s32)hud->speed, 0);\n"
            "        alignEnd();\n"
            "        alignBegin(ALIGN_RIGHT);\n"
            "        hudSeaLevel(235, yBase + 22, (s32)hud->altSeaLevel);\n"
            "        alignEnd();\n"
            "        return;\n"
            "    }\n"
        )
        assert old_bm in text, "EU adapter: expected hudDrawBirdman in patches/hud.c"
        text = text.replace(old_bm, new_bm, 1)

        # Phase 5: Fullscreen Online mode also draws the remote partner's colored radar marker
        old_fs_radar = "hudDrawRadar(215, 222, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);"
        new_fs_radar = (
            "hudDrawRadar(215, 222, hud->att.x, hud->att.y, hud->att.heading, hud->att.pitch, &hud->radar);\n"
            "    if (gOnlineActive) { splitDrawRadarOtherPlayer(215, 222, hud->att.x, hud->att.y, hud->att.pitch); }"
        )
        assert old_fs_radar in text, "EU adapter: expected fullscreen hudDrawRadar in patches/hud.c"
        text = text.replace(old_fs_radar, new_fs_radar)

        out = GEN_SRC / "hud.c"
        out.write_text(text, encoding="utf-8", newline="\n")
        return out

    if src.name == "widescreen.c":
        text = src.read_text(encoding="utf-8")
        old_inc = '#include "patches.h"'
        new_inc = '#include "patches.h"\n#include "splitscreen.h"'
        assert old_inc in text, "EU adapter: expected patches.h include in patches/widescreen.c"
        text = text.replace(old_inc, new_inc, 1)

        # EU uvVtxRect emits gDPFillRectangle (opcode 0xF6) instead of gSPTextureRectangle.
        old_rect = "    gSPTextureRectangle(gGfxDisplayListHead++, x0 << 2, (SCREEN_HEIGHT - y0) << 2, x1 << 2, (SCREEN_HEIGHT - y1) << 2, 1, 0, 0, 0x20, 0x20);"
        new_rect = "    gDPFillRectangle(gGfxDisplayListHead++, x0, SCREEN_HEIGHT - y0, x1, SCREEN_HEIGHT - y1);"
        assert old_rect in text, "EU adapter: expected gSPTextureRectangle in patches/widescreen.c"
        text = text.replace(old_rect, new_rect, 1)

        # Split-screen: restore split-band wide scissor after Z-buffer clears (uvGfx_80222A98 resets scissor to full screen)
        old_z1 = "    if (!(temp_s0->unk0 & 4)) {\n        uvGfx_80222A98();\n    }"
        new_z1 = "    if (!(temp_s0->unk0 & 4)) {\n        uvGfx_80222A98();\n    }\n    if (gSplitRenderPlayer >= 0) {\n        splitSetBandScissor(gSplitRenderPlayer);\n    }"
        assert old_z1 in text, "EU adapter: expected first uvGfx_80222A98 in patches/widescreen.c"
        text = text.replace(old_z1, new_z1, 1)

        old_z2 = "        uvGfxResetState();\n        uvGfx_80222A98();"
        new_z2 = "        uvGfxResetState();\n        uvGfx_80222A98();\n        if (gSplitRenderPlayer >= 0) {\n            splitSetBandScissor(gSplitRenderPlayer);\n        }"
        assert old_z2 in text, "EU adapter: expected second uvGfx_80222A98 in patches/widescreen.c"
        text = text.replace(old_z2, new_z2, 1)

        out = GEN_SRC / "widescreen.c"
        out.write_text(text, encoding="utf-8", newline="\n")
        return out

    if src.name == "interpolation.c":
        text = src.read_text(encoding="utf-8")
        old_inc = '#include "interpolation.h"'
        new_inc = '#include "interpolation.h"\n#include "splitscreen.h"'
        assert old_inc in text, "EU adapter: expected interpolation.h include in patches/interpolation.c"
        text = text.replace(old_inc, new_inc, 1)

        # Split-screen: per-channel generation & channel id mixed into interpId so P1 & P2 transforms never cross-pair
        old_gen = "static u32 sGeneration = 1;"
        new_gen = "static u32 sGeneration[2] = { 1, 1 };\nstatic s32 sCurrentChannel = 0;"
        assert old_gen in text, "EU adapter: expected sGeneration in patches/interpolation.c"
        text = text.replace(old_gen, new_gen, 1)

        old_mix = "    h = mix(h, sGeneration);"
        new_mix = "    h = mix(h, (u32)sCurrentChannel);\n    h = mix(h, sGeneration[sCurrentChannel & 1]);"
        assert old_mix in text, "EU adapter: expected sGeneration mix in patches/interpolation.c"
        text = text.replace(old_mix, new_mix, 1)

        old_cam = "void interpCameraBegin(s32 channel, UnkStruct_80204D94* chan) {\n    Mtx4F* cur = &chan->unk110;"
        new_cam = "void interpCameraBegin(s32 channel, UnkStruct_80204D94* chan) {\n    Mtx4F* cur = &chan->unk110;\n    sCurrentChannel = channel & 1;"
        assert old_cam in text, "EU adapter: expected interpCameraBegin in patches/interpolation.c"
        text = text.replace(old_cam, new_cam, 1)

        text = text.replace("sGeneration++;", "sGeneration[channel & 1]++;")
        text = text.replace("(s32)sGeneration)", "(s32)sGeneration[channel & 1])")

        old_near = "    uvGfx_80222A98();\n    uvGfxEnableZBuffer(TRUE);"
        new_near = "    uvGfx_80222A98();\n    if (gSplitRenderPlayer >= 0) {\n        splitSetBandScissor(gSplitRenderPlayer);\n    }\n    uvGfxEnableZBuffer(TRUE);"
        assert old_near in text, "EU adapter: expected uvGfx_80222A98 in uvDobj_8021771C"
        text = text.replace(old_near, new_near, 1)

        out = GEN_SRC / "interpolation.c"
        out.write_text(text, encoding="utf-8", newline="\n")
        return out

    return src


def write_bin_as_c(binary: Path, out: Path) -> int:
    data = binary.read_bytes()
    lines = [
        "/* GENERATED by eu/tools/build_patches_eu.py from patches.bin -- do not edit. */",
        "#include <stddef.h>",
        f"const size_t pw64_patches_bin_size = {len(data)};",
        f"const unsigned char pw64_patches_bin[{max(len(data), 1)}] = {{",
    ]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in data[i:i + 16]) + ",")
    if not data:
        lines.append("    0")
    lines.append("};")
    out.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return len(data)


def patched_functions() -> list:
    text = (RECOMPILED / "recomp_overlays.inl").read_text(encoding="utf-8")
    names = []
    for block in re.findall(r"static FuncEntry section_\d+_recomp_(?:force_)?patch_funcs\[\] = \{(.*?)\};", text, re.S):
        names += re.findall(r"\.func = (\w+)", block)
    return names


def game_ignored_functions() -> set:
    text = (EU_DIR / "recomp" / "thermic64.eu.toml").read_text(encoding="utf-8")
    block = re.search(r"^ignored\s*=\s*\[(.*?)\]", text, re.S | re.M)
    return set(re.findall(r'"(\w+)"', block.group(1))) if block else set()


def game_function_addresses() -> dict:
    text = (EU_DIR / "RecompiledFuncs" / "context" / "dump.toml").read_text(encoding="utf-8")
    return {m.group(1): int(m.group(2), 16)
            for m in re.finditer(r'\{ name = "(\w+)", vram = (0x[0-9A-Fa-f]+)', text)}


def check_and_map_replacements() -> None:
    names = patched_functions()
    missing = sorted(set(names) - game_ignored_functions())
    if missing:
        sys.exit("Patched functions missing from eu/recomp/thermic64.eu.toml ignored:\n"
                 + "".join(f"  {n}\n" for n in missing))

    addresses = game_function_addresses()
    lines = ["/* GENERATED by eu/tools/build_patches_eu.py -- do not edit. */",
             "static const struct { int32_t vram; recomp_func_t* func; } pw64_patched_addresses[] = {"]
    for name in names:
        if name not in addresses:
            sys.exit(f"{name} is not in EU reference symbols")
        lines.append(f"    {{ (int32_t)0x{addresses[name]:08X}u, {name} }},")
    lines += ["    { 0, NULL },", "};"]
    (RECOMPILED / "patched_addresses.inl").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"  {len(names)} EU game function(s) replaced: {', '.join(names) if names else 'none'}")


def main() -> int:
    if not (EU_DIR / "RecompiledFuncs" / "context" / "dump.toml").is_file():
        sys.exit("EU reference symbols missing. Run eu/tools/recompile_eu.sh first.")
    if not N64RECOMP.is_file():
        sys.exit("N64Recomp is not built. Run tools/wsl_build_recompiler.sh first.")

    clang, lld = find_llvm()
    print(f"  using {' '.join(clang)} and {' '.join(lld)}")

    OUT.mkdir(parents=True, exist_ok=True)
    GEN_SRC.mkdir(parents=True, exist_ok=True)
    sources = sorted(PATCHES.glob("*.c")) + sorted((EU_DIR / "patches").glob("*.c"))
    objects = []
    for source in sources:
        actual = adapt_source(source)
        obj = OUT / (source.stem + ".o")
        print(f"  cc  {rel(actual)}")
        run_cmd([*clang, *CFLAGS, *DEFINES, *[f"-I{rel(p)}" for p in INCLUDES],
                 "-c", rel(actual), "-o", rel(obj)])
        objects.append(obj)

    elf = OUT / "patches.elf"
    print(f"  ld  {rel(elf)}")
    run_cmd([*lld, *[rel(o) for o in objects], "-nostdlib",
             "-T", rel(PATCHES / "patches.ld"), "-T", rel(PATCHES / "syms.ld"),
             "-T", rel(EU_DIR / "recomp" / "eu_syms.ld"),
             "-Map", rel(OUT / "patches.map"),
             "--unresolved-symbols=ignore-all", "--emit-relocs", "-o", rel(elf)])

    if RECOMPILED.exists():
        shutil.rmtree(RECOMPILED)
    RECOMPILED.mkdir()
    print("  N64Recomp eu/recomp/patches.eu.toml")
    # Windows does not look up a relative program path in the child's folder.
    recompiler = N64RECOMP if os.name == "nt" else rel(N64RECOMP)
    run_cmd([recompiler, rel(EU_DIR / "recomp" / "patches.eu.toml")])

    check_and_map_replacements()
    size = write_bin_as_c(RECOMPILED / "patches.bin", RECOMPILED / "patches_bin.c")
    print(f"EU patches: {len(sources)} source file(s), {size} bytes of data")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
