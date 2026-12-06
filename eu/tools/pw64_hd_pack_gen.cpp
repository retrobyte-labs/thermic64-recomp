// European version — Native 4x HD Texture Pack (.rtz) Generator for RT64
//
// Reads a user-supplied dump of the European version locally, parses all
// UVTX (3D world/vehicle/terrain/sky/water) and UVBT (2D HUD/menu/portrait)
// blocks, simulates RT64's exact TMEM loading + TMEMHasher v5, decodes each
// texture to RGBA8888, upscales it 4x with edge-directed + Lanczos-3 filtering
// (wrap/mirror/clamp-aware so tiled textures have zero seams), and packages an
// RT64-compatible .rtz archive (with mod.json + rt64.json + textures/*.png).
//
// Zero ROM data or copyrighted textures are stored in the repository; the pack
// is generated strictly on the user's machine from their own ROM dump.

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// N64 GBI constants expected by RT64's TMEMHasher.
#ifndef G_IM_FMT_RGBA
#   define G_IM_FMT_RGBA 0
#   define G_IM_FMT_YUV  1
#   define G_IM_FMT_CI   2
#   define G_IM_FMT_IA   3
#   define G_IM_FMT_I    4
#endif
#ifndef G_IM_SIZ_4b
#   define G_IM_SIZ_4b   0
#   define G_IM_SIZ_8b   1
#   define G_IM_SIZ_16b  2
#   define G_IM_SIZ_32b  3
#endif
#ifndef G_TX_NOMIRROR
#   define G_TX_NOMIRROR 0x0
#   define G_TX_WRAP     0x0
#   define G_TX_MIRROR   0x1
#   define G_TX_CLAMP    0x2
#endif

#define XXH_INLINE_ALL
#include "xxHash/xxh3.h"
#include "common/rt64_load_types.h"
#include "common/rt64_tmem_hasher.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#define STB_PERLIN_IMPLEMENTATION
#include "stb_perlin.h"

#include "miniz.h"

namespace {

constexpr uint32_t kEuFiletableOff = 0xE02A0u;
constexpr uint32_t kEuFilesysOff   = 0xE12D0u;
constexpr uint32_t kTmemBytes      = 4096u;
constexpr uint32_t kTmemMask8      = 4095u;
constexpr uint32_t kTmemMask16     = 2047u;

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((uint32_t(p[0]) << 8) | uint32_t(p[1]));
}

uint32_t read_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8)  | uint32_t(p[3]);
}

bool load_rom_big_endian(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        std::fprintf(stderr, "error: cannot open ROM: %s\n", path.string().c_str());
        return false;
    }
    const std::streamsize sz = f.tellg();
    if (sz < 0x100000) {
        std::fprintf(stderr, "error: file too small to be an N64 ROM\n");
        return false;
    }
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(out.data()), sz)) {
        std::fprintf(stderr, "error: failed reading ROM\n");
        return false;
    }

    const uint32_t magic = read_be32(out.data());
    if (magic == 0x80371240u) {
        // Already big-endian .z64
    } else if (magic == 0x37804012u) {
        // Byte-swapped .v64
        for (size_t i = 0; i + 1 < out.size(); i += 2) {
            std::swap(out[i], out[i + 1]);
        }
    } else if (magic == 0x40123780u) {
        // Little-endian .n64
        for (size_t i = 0; i + 3 < out.size(); i += 4) {
            std::swap(out[i], out[i + 3]);
            std::swap(out[i + 1], out[i + 2]);
        }
    } else {
        std::fprintf(stderr, "error: unrecognized N64 ROM header magic 0x%08X\n", magic);
        return false;
    }

    // Verify the cartridge ID & region.
    if (out[0x3B] != 'N' || out[0x3C] != 'P' || out[0x3D] != 'W' || out[0x3E] != 'P') {
        std::fprintf(stderr, "error: ROM is not the European version (NPWP); found '%c%c%c%c'\n",
                     out[0x3B], out[0x3C], out[0x3D], out[0x3E]);
        return false;
    }
    return true;
}

std::vector<uint8_t> decompress_mio0(const uint8_t* data, size_t len) {
    if (len < 16 || std::memcmp(data, "MIO0", 4) != 0) {
        return {};
    }
    const uint32_t uncomp_len = read_be32(data + 4);
    uint32_t comp_off = read_be32(data + 8);
    uint32_t uncomp_off = read_be32(data + 12);

    std::vector<uint8_t> out;
    out.reserve(uncomp_len);

    size_t layout_pos = 16;
    uint8_t bit_mask = 0;
    uint8_t layout_byte = 0;

    while (out.size() < uncomp_len) {
        if (bit_mask == 0) {
            layout_byte = data[layout_pos++];
            bit_mask = 0x80;
        }
        if (layout_byte & bit_mask) {
            out.push_back(data[uncomp_off++]);
        } else {
            const uint8_t b0 = data[comp_off++];
            const uint8_t b1 = data[comp_off++];
            const uint32_t count = ((b0 >> 4) & 0xFu) + 3u;
            const uint32_t dist = (((uint32_t(b0) & 0xFu) << 8) | uint32_t(b1)) + 1u;
            for (uint32_t i = 0; i < count && out.size() < uncomp_len; ++i) {
                out.push_back(out[out.size() - dist]);
            }
        }
        bit_mask >>= 1;
    }
    return out;
}

struct IffChunk {
    char tag[5]{};
    std::vector<uint8_t> data;
};

std::vector<IffChunk> parse_iff(const std::vector<uint8_t>& rom, uint32_t addr) {
    std::vector<IffChunk> chunks;
    if (addr + 12 > rom.size()) {
        return chunks;
    }
    const uint32_t length = read_be32(rom.data() + addr + 4) + 8u;
    uint32_t off = 12;
    while (off + 8 <= length && addr + off + 8 <= rom.size()) {
        const uint8_t* p = rom.data() + addr + off;
        const uint32_t sz = read_be32(p + 4);
        if (addr + off + 8 + sz > rom.size()) {
            break;
        }
        IffChunk c;
        if (std::memcmp(p, "GZIP", 4) == 0 && sz >= 24) {
            std::memcpy(c.tag, p + 8, 4);
            c.tag[4] = '\0';
            c.data = decompress_mio0(p + 16, sz - 8);
        } else {
            std::memcpy(c.tag, p, 4);
            c.tag[4] = '\0';
            c.data.assign(p + 8, p + 8 + sz);
        }
        chunks.push_back(std::move(c));
        off += sz + 8u;
    }
    return chunks;
}

// ---------------------------------------------------------------------------
// Exact RT64 TMEM loader (matching lib/RT64/src/hle/rt64_rdp.cpp lines 379-472)
// operating on big-endian source texture buffers.
// ---------------------------------------------------------------------------
inline uint8_t read_tex_be(const uint8_t* src, size_t src_len, uint32_t addr) {
    return (addr < src_len) ? src[addr] : 0;
}

template <bool RGBA32>
void load_word_be(uint8_t* tmem, uint32_t tmem_addr, uint32_t tmem_xor,
                  const uint8_t* src, size_t src_len, uint32_t tex_addr) {
    if constexpr (RGBA32) {
        constexpr uint32_t kUpper = kTmemBytes >> 1;
        tmem[(tmem_addr + 0) ^ tmem_xor]            = read_tex_be(src, src_len, tex_addr + 0);
        tmem[(tmem_addr + 1) ^ tmem_xor]            = read_tex_be(src, src_len, tex_addr + 1);
        tmem[(tmem_addr + 2) ^ tmem_xor]            = read_tex_be(src, src_len, tex_addr + 4);
        tmem[(tmem_addr + 3) ^ tmem_xor]            = read_tex_be(src, src_len, tex_addr + 5);
        tmem[((tmem_addr + 0) ^ tmem_xor) | kUpper] = read_tex_be(src, src_len, tex_addr + 2);
        tmem[((tmem_addr + 1) ^ tmem_xor) | kUpper] = read_tex_be(src, src_len, tex_addr + 3);
        tmem[((tmem_addr + 2) ^ tmem_xor) | kUpper] = read_tex_be(src, src_len, tex_addr + 6);
        tmem[((tmem_addr + 3) ^ tmem_xor) | kUpper] = read_tex_be(src, src_len, tex_addr + 7);
    } else {
        for (uint32_t i = 0; i < 8; ++i) {
            tmem[(tmem_addr + i) ^ tmem_xor] = read_tex_be(src, src_len, tex_addr + i);
        }
    }
}

void rt64_load_block(uint8_t* tmem, const RT64::LoadTile& load_tile,
                     const RT64::LoadTexture& load_tex,
                     const uint8_t* src, size_t src_len) {
    if (load_tile.uls > load_tile.lrs || load_tile.lrs >= 0x800) {
        return;
    }
    const uint32_t bytes_offset = (uint32_t(load_tile.uls) << load_tex.siz) >> 1;
    const uint32_t bytes_per_row = (uint32_t(load_tex.width) << load_tex.siz) >> 1;
    const uint32_t tex_start = load_tex.address + bytes_offset + bytes_per_row * load_tile.ult;
    const uint32_t word_count = ((uint32_t(load_tile.lrs) - uint32_t(load_tile.uls)) >> (4u - load_tile.siz)) + 1u;
    const uint32_t tmem_start = uint32_t(load_tile.tmem) << 3;
    const uint32_t tmem_stride = uint32_t(load_tile.line) << 3;
    const bool rgba32 = (load_tile.siz == G_IM_SIZ_32b) && (load_tile.fmt == G_IM_FMT_RGBA);
    const uint32_t dxt_inc = load_tile.lrt;

    const uint32_t tmem_mask = rgba32 ? kTmemMask16 : kTmemMask8;
    const uint32_t tmem_adv  = rgba32 ? 4u : 8u;
    constexpr uint32_t kDxtSwap = 0x800u;

    uint32_t tex_addr = tex_start;
    uint32_t tmem_addr = tmem_start & tmem_mask;
    uint32_t tmem_xor = 0;
    uint32_t dxt_counter = 0;

    for (uint32_t w = 0; w < word_count; ++w) {
        if (rgba32) {
            load_word_be<true>(tmem, tmem_addr, tmem_xor, src, src_len, tex_addr);
        } else {
            load_word_be<false>(tmem, tmem_addr, tmem_xor, src, src_len, tex_addr);
        }
        dxt_counter += dxt_inc;
        while (dxt_counter >= kDxtSwap) {
            tmem_addr = (tmem_addr + tmem_stride) & tmem_mask;
            dxt_counter -= kDxtSwap;
            tmem_xor ^= 0x4u;
        }
        tex_addr += 8u;
        tmem_addr = (tmem_addr + tmem_adv) & tmem_mask;
    }
}

void compute_sample_dims(const RT64::LoadTile& tile, uint16_t& out_w, uint16_t& out_h) {
    const bool clamp_s = (tile.masks == 0) || ((tile.cms & G_TX_CLAMP) != 0);
    const bool clamp_t = (tile.maskt == 0) || ((tile.cmt & G_TX_CLAMP) != 0);
    const int32_t tile_w = clamp_s ? std::max((int32_t(tile.lrs) - int32_t(tile.uls) + 4) / 4, 1) : 0xFFFF;
    const int32_t tile_h = clamp_t ? std::max((int32_t(tile.lrt) - int32_t(tile.ult) + 4) / 4, 1) : 0xFFFF;
    const int32_t mask_w = (tile.masks > 0) ? (1 << tile.masks) : 0xFFFF;
    const int32_t mask_h = (tile.maskt > 0) ? (1 << tile.maskt) : 0xFFFF;
    out_w = static_cast<uint16_t>(std::min(tile_w, mask_w));
    out_h = static_cast<uint16_t>(std::min(tile_h, mask_h));
}

struct ImageRGBA {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> px;  // RGBA8888, size = w * h * 4

    ImageRGBA() = default;
    ImageRGBA(int width, int height) : w(width), h(height), px(size_t(width) * height * 4, 0) {}
};

// Decode a tile directly from RT64's TMEM representation (matching RT64's TextureDecode shader).
ImageRGBA decode_tmem_to_rgba(const uint8_t* tmem, const RT64::LoadTile& tile, uint16_t w, uint16_t h) {
    ImageRGBA img(w, h);
    const bool rgba32 = (tile.siz == G_IM_SIZ_32b) && (tile.fmt == G_IM_FMT_RGBA);
    const uint32_t tmem_mask = rgba32 ? kTmemMask16 : kTmemMask8;
    const uint32_t base_addr = (uint32_t(tile.tmem) << 3) & tmem_mask;
    const uint32_t stride = uint32_t(tile.line) << 3;

    auto read_byte = [&](uint32_t row_base, uint32_t x_byte, uint32_t odd_xor, uint32_t upper_or) -> uint8_t {
        const uint32_t a = ((row_base + x_byte) & tmem_mask) ^ odd_xor;
        return tmem[a | upper_or];
    };

    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t row_base = (base_addr + y * stride) & tmem_mask;
        const uint32_t odd_xor = (y & 1u) ? 4u : 0u;
        uint8_t* dst = img.px.data() + size_t(y) * w * 4;

        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = 0, g = 0, b = 0, a = 255;

            if (tile.fmt == G_IM_FMT_RGBA && tile.siz == G_IM_SIZ_16b) {
                const uint8_t hi = read_byte(row_base, x * 2,     odd_xor, 0);
                const uint8_t lo = read_byte(row_base, x * 2 + 1, odd_xor, 0);
                const uint16_t v = uint16_t((uint16_t(hi) << 8) | lo);
                const uint8_t r5 = (v >> 11) & 0x1F;
                const uint8_t g5 = (v >> 6)  & 0x1F;
                const uint8_t b5 = (v >> 1)  & 0x1F;
                r = uint8_t((r5 << 3) | (r5 >> 2));
                g = uint8_t((g5 << 3) | (g5 >> 2));
                b = uint8_t((b5 << 3) | (b5 >> 2));
                a = (v & 1) ? 255 : 0;
            } else if (rgba32) {
                r = read_byte(row_base, x * 2,     odd_xor, 0);
                g = read_byte(row_base, x * 2 + 1, odd_xor, 0);
                b = read_byte(row_base, x * 2,     odd_xor, 0x800u);
                a = read_byte(row_base, x * 2 + 1, odd_xor, 0x800u);
            } else if (tile.fmt == G_IM_FMT_IA && tile.siz == G_IM_SIZ_4b) {
                const uint8_t byte = read_byte(row_base, x >> 1, odd_xor, 0);
                const uint8_t nib = (x & 1u) ? (byte & 0x0Fu) : (byte >> 4);
                const uint8_t i3 = (nib >> 1) & 0x7u;
                const uint8_t val = uint8_t((i3 * 255u + 3u) / 7u);
                r = g = b = val;
                a = (nib & 1u) ? 255 : 0;
            } else if (tile.fmt == G_IM_FMT_IA && tile.siz == G_IM_SIZ_8b) {
                const uint8_t byte = read_byte(row_base, x, odd_xor, 0);
                const uint8_t i4 = byte >> 4;
                const uint8_t a4 = byte & 0x0Fu;
                r = g = b = uint8_t((i4 << 4) | i4);
                a = uint8_t((a4 << 4) | a4);
            } else if (tile.fmt == G_IM_FMT_IA && tile.siz == G_IM_SIZ_16b) {
                const uint8_t i8 = read_byte(row_base, x * 2,     odd_xor, 0);
                const uint8_t a8 = read_byte(row_base, x * 2 + 1, odd_xor, 0);
                r = g = b = i8;
                a = a8;
            } else if (tile.fmt == G_IM_FMT_I && tile.siz == G_IM_SIZ_4b) {
                const uint8_t byte = read_byte(row_base, x >> 1, odd_xor, 0);
                const uint8_t i4 = (x & 1u) ? (byte & 0x0Fu) : (byte >> 4);
                const uint8_t val = uint8_t((i4 << 4) | i4);
                r = g = b = a = val;
            } else if (tile.fmt == G_IM_FMT_I && tile.siz == G_IM_SIZ_8b) {
                const uint8_t val = read_byte(row_base, x, odd_xor, 0);
                r = g = b = a = val;
            }

            dst[x * 4 + 0] = r;
            dst[x * 4 + 1] = g;
            dst[x * 4 + 2] = b;
            dst[x * 4 + 3] = a;
        }
    }
    return img;
}

// ---------------------------------------------------------------------------
// High-quality 4x HD upscaler (premultiplied alpha, wrap/mirror/clamp-aware)
// ---------------------------------------------------------------------------
enum class WrapMode : uint8_t { Clamp, Wrap, Mirror };

inline int wrap_coord(int c, int size, WrapMode mode) {
    if (size <= 1) return 0;
    if (mode == WrapMode::Clamp) {
        return std::clamp(c, 0, size - 1);
    }
    if (mode == WrapMode::Wrap) {
        int m = c % size;
        return (m < 0) ? (m + size) : m;
    }
    // Mirror
    const int period = size * 2;
    int m = c % period;
    if (m < 0) m += period;
    return (m < size) ? m : (period - 1 - m);
}

struct FloatRGBA {
    float r = 0, g = 0, b = 0, a = 0;
};

struct FloatImage {
    int w = 0, h = 0;
    std::vector<FloatRGBA> px;  // Premultiplied RGBA in [0, 1]

    FloatImage() = default;
    FloatImage(int width, int height) : w(width), h(height), px(size_t(width) * height) {}

    const FloatRGBA& at(int x, int y, WrapMode wx, WrapMode wy) const {
        return px[size_t(wrap_coord(y, h, wy)) * w + wrap_coord(x, w, wx)];
    }
};

FloatImage to_premult(const ImageRGBA& img) {
    FloatImage out(img.w, img.h);
    for (int i = 0; i < img.w * img.h; ++i) {
        const float a = img.px[i * 4 + 3] / 255.0f;
        out.px[i].r = (img.px[i * 4 + 0] / 255.0f) * a;
        out.px[i].g = (img.px[i * 4 + 1] / 255.0f) * a;
        out.px[i].b = (img.px[i * 4 + 2] / 255.0f) * a;
        out.px[i].a = a;
    }
    return out;
}

inline uint8_t to_u8(float v) {
    return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l));
}

ImageRGBA from_premult(const FloatImage& img) {
    ImageRGBA out(img.w, img.h);
    for (int i = 0; i < img.w * img.h; ++i) {
        const float a = std::clamp(img.px[i].a, 0.0f, 1.0f);
        float r = 0.0f, g = 0.0f, b = 0.0f;
        if (a > 1e-4f) {
            r = std::clamp(img.px[i].r / a, 0.0f, 1.0f);
            g = std::clamp(img.px[i].g / a, 0.0f, 1.0f);
            b = std::clamp(img.px[i].b / a, 0.0f, 1.0f);
        }
        out.px[i * 4 + 0] = to_u8(r);
        out.px[i * 4 + 1] = to_u8(g);
        out.px[i * 4 + 2] = to_u8(b);
        out.px[i * 4 + 3] = to_u8(a);
    }
    return out;
}

inline float color_dist(const FloatRGBA& x, const FloatRGBA& y) {
    const float dr = x.r - y.r;
    const float dg = x.g - y.g;
    const float db = x.b - y.b;
    const float da = (x.a - y.a) * 1.5f;
    return std::sqrt(0.299f * dr * dr + 0.587f * dg * dg + 0.114f * db * db + da * da);
}

inline FloatRGBA mix_rgba(const FloatRGBA& x, const FloatRGBA& y, float t) {
    const float u = 1.0f - t;
    return { x.r * u + y.r * t, x.g * u + y.g * t, x.b * u + y.b * t, x.a * u + y.a * t };
}

// Stage 1 (for 2D UI/HUD sprites): Crisp Scale2x / diagonal-preserving 2x upscaler.
// Keeps 1px horizontal/vertical text strokes razor-sharp while smoothing genuine
// diagonal edges cleanly without blurring.
FloatImage upscale_2x_crisp_2d(const FloatImage& src, WrapMode wx, WrapMode wy) {
    FloatImage dst(src.w * 2, src.h * 2);
    for (int y = 0; y < src.h; ++y) {
        for (int x = 0; x < src.w; ++x) {
            const FloatRGBA& C  = src.at(x,     y,     wx, wy);
            const FloatRGBA& N  = src.at(x,     y - 1, wx, wy);
            const FloatRGBA& S  = src.at(x,     y + 1, wx, wy);
            const FloatRGBA& W  = src.at(x - 1, y,     wx, wy);
            const FloatRGBA& E  = src.at(x + 1, y,     wx, wy);

            const float dNS = color_dist(N, S);
            const float dWE = color_dist(W, E);

            auto corner = [&](const FloatRGBA& H, const FloatRGBA& V) -> FloatRGBA {
                // Only smooth when N!=S and W!=E (not a 1px horizontal/vertical line!)
                // and H & V are much closer to each other than to C.
                const float dHV = color_dist(H, V);
                const float dCH = color_dist(C, H);
                const float dCV = color_dist(C, V);
                const float line_guard = std::clamp(std::min(dNS, dWE) * 4.5f, 0.0f, 1.0f);
                const float diag_match = std::clamp((std::min(dCH, dCV) - dHV * 1.35f) * 3.5f, 0.0f, 1.0f);
                const float w = line_guard * diag_match * 0.65f;
                return mix_rgba(C, mix_rgba(H, V, 0.5f), w);
            };

            dst.px[size_t(y * 2)     * dst.w + (x * 2)]     = corner(W, N);
            dst.px[size_t(y * 2)     * dst.w + (x * 2 + 1)] = corner(E, N);
            dst.px[size_t(y * 2 + 1) * dst.w + (x * 2)]     = corner(W, S);
            dst.px[size_t(y * 2 + 1) * dst.w + (x * 2 + 1)] = corner(E, S);
        }
    }
    return dst;
}

inline float catmull_rom(float x) {
    x = std::fabs(x);
    if (x < 1.0f) return (1.5f * x - 2.5f) * x * x + 1.0f;
    if (x < 2.0f) return ((-0.5f * x + 2.5f) * x - 4.0f) * x + 2.0f;
    return 0.0f;
}

FloatImage resample_catmull_rom(const FloatImage& src, int dst_w, int dst_h, WrapMode wx, WrapMode wy) {
    FloatImage tmp(dst_w, src.h);
    const float sx_ratio = float(src.w) / float(dst_w);
    for (int dx = 0; dx < dst_w; ++dx) {
        const float cx = (dx + 0.5f) * sx_ratio - 0.5f;
        const int x0 = int(std::floor(cx)) - 1;
        float ws[4];
        float wsum = 0.0f;
        for (int k = 0; k < 4; ++k) { ws[k] = catmull_rom((x0 + k) - cx); wsum += ws[k]; }
        const float inv = (std::fabs(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;
        for (int y = 0; y < src.h; ++y) {
            FloatRGBA acc{};
            for (int k = 0; k < 4; ++k) {
                const float w = ws[k] * inv;
                const FloatRGBA& s = src.at(x0 + k, y, wx, wy);
                acc.r += s.r * w; acc.g += s.g * w; acc.b += s.b * w; acc.a += s.a * w;
            }
            tmp.px[size_t(y) * dst_w + dx] = {
                std::clamp(acc.r, 0.0f, 1.0f), std::clamp(acc.g, 0.0f, 1.0f),
                std::clamp(acc.b, 0.0f, 1.0f), std::clamp(acc.a, 0.0f, 1.0f)
            };
        }
    }
    FloatImage dst(dst_w, dst_h);
    const float sy_ratio = float(src.h) / float(dst_h);
    for (int dy = 0; dy < dst_h; ++dy) {
        const float cy = (dy + 0.5f) * sy_ratio - 0.5f;
        const int y0 = int(std::floor(cy)) - 1;
        float ws[4];
        float wsum = 0.0f;
        for (int k = 0; k < 4; ++k) { ws[k] = catmull_rom((y0 + k) - cy); wsum += ws[k]; }
        const float inv = (std::fabs(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;
        for (int x = 0; x < dst_w; ++x) {
            FloatRGBA acc{};
            for (int k = 0; k < 4; ++k) {
                const float w = ws[k] * inv;
                const FloatRGBA& s = tmp.at(x, y0 + k, wx, wy);
                acc.r += s.r * w; acc.g += s.g * w; acc.b += s.b * w; acc.a += s.a * w;
            }
            dst.px[size_t(dy) * dst_w + x] = {
                std::clamp(acc.r, 0.0f, 1.0f), std::clamp(acc.g, 0.0f, 1.0f),
                std::clamp(acc.b, 0.0f, 1.0f), std::clamp(acc.a, 0.0f, 1.0f)
            };
        }
    }
    return dst;
}

inline float lanczos(float x, float a) {
    x = std::fabs(x);
    if (x < 1e-6f) return 1.0f;
    if (x >= a) return 0.0f;
    const float pix = 3.14159265358979323846f * x;
    return (std::sin(pix) / pix) * (std::sin(pix / a) / (pix / a));
}

// Separable Lanczos-3 resampler (handles arbitrary up- and downscaling cleanly).
FloatImage resample_lanczos(const FloatImage& src, int dst_w, int dst_h, WrapMode wx, WrapMode wy) {
    constexpr float kA = 3.0f;

    // Horizontal pass
    FloatImage tmp(dst_w, src.h);
    const float scale_x = float(src.w) / float(dst_w);
    const float support_x = (scale_x > 1.0f) ? (kA * scale_x) : kA;
    const float inv_scale_x = (scale_x > 1.0f) ? (1.0f / scale_x) : 1.0f;

    for (int dx = 0; dx < dst_w; ++dx) {
        const float cx = (dx + 0.5f) * scale_x - 0.5f;
        const int x0 = int(std::floor(cx - support_x));
        const int x1 = int(std::ceil(cx + support_x));

        std::vector<float> weights;
        weights.reserve(size_t(x1 - x0 + 1));
        float wsum = 0.0f;
        for (int sx = x0; sx <= x1; ++sx) {
            const float w = lanczos((sx - cx) * inv_scale_x, kA);
            weights.push_back(w);
            wsum += w;
        }
        const float inv_wsum = (std::fabs(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;

        for (int y = 0; y < src.h; ++y) {
            FloatRGBA acc{};
            for (int sx = x0; sx <= x1; ++sx) {
                const float w = weights[size_t(sx - x0)] * inv_wsum;
                const FloatRGBA& s = src.at(sx, y, wx, wy);
                acc.r += s.r * w;
                acc.g += s.g * w;
                acc.b += s.b * w;
                acc.a += s.a * w;
            }
            tmp.px[size_t(y) * dst_w + dx] = {
                std::clamp(acc.r, 0.0f, 1.0f),
                std::clamp(acc.g, 0.0f, 1.0f),
                std::clamp(acc.b, 0.0f, 1.0f),
                std::clamp(acc.a, 0.0f, 1.0f)
            };
        }
    }

    // Vertical pass
    FloatImage dst(dst_w, dst_h);
    const float scale_y = float(src.h) / float(dst_h);
    const float support_y = (scale_y > 1.0f) ? (kA * scale_y) : kA;
    const float inv_scale_y = (scale_y > 1.0f) ? (1.0f / scale_y) : 1.0f;

    for (int dy = 0; dy < dst_h; ++dy) {
        const float cy = (dy + 0.5f) * scale_y - 0.5f;
        const int y0 = int(std::floor(cy - support_y));
        const int y1 = int(std::ceil(cy + support_y));

        std::vector<float> weights;
        weights.reserve(size_t(y1 - y0 + 1));
        float wsum = 0.0f;
        for (int sy = y0; sy <= y1; ++sy) {
            const float w = lanczos((sy - cy) * inv_scale_y, kA);
            weights.push_back(w);
            wsum += w;
        }
        const float inv_wsum = (std::fabs(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;

        for (int x = 0; x < dst_w; ++x) {
            FloatRGBA acc{};
            for (int sy = y0; sy <= y1; ++sy) {
                const float w = weights[size_t(sy - y0)] * inv_wsum;
                const FloatRGBA& s = tmp.at(x, sy, wx, wy);
                acc.r += s.r * w;
                acc.g += s.g * w;
                acc.b += s.b * w;
                acc.a += s.a * w;
            }
            dst.px[size_t(dy) * dst_w + x] = {
                std::clamp(acc.r, 0.0f, 1.0f),
                std::clamp(acc.g, 0.0f, 1.0f),
                std::clamp(acc.b, 0.0f, 1.0f),
                std::clamp(acc.a, 0.0f, 1.0f)
            };
        }
    }
    return dst;
}

// Contrast-Adaptive Sharpening (CAS-style, zero halo overshoot) + optional
// seamless organic micro-detail for 3D world textures.
void enhance_hd_details(ImageRGBA& img, WrapMode wx, WrapMode wy, bool is_world_3d, uint64_t seed) {
    const int w = img.w;
    const int h = img.h;
    const ImageRGBA orig = img;

    auto px_at = [&](int x, int y) -> const uint8_t* {
        return &orig.px[(size_t(wrap_coord(y, h, wy)) * w + wrap_coord(x, w, wx)) * 4];
    };

    const float sharpness = is_world_3d ? 0.85f : 0.72f;
    const float peak = -1.0f / (8.0f - 3.0f * sharpness);
    const int seed_z = int(seed & 0xFFu);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* c  = px_at(x,     y);
            const uint8_t* n  = px_at(x,     y - 1);
            const uint8_t* s  = px_at(x,     y + 1);
            const uint8_t* l  = px_at(x - 1, y);
            const uint8_t* r  = px_at(x + 1, y);

            const size_t idx = size_t(y) * w + x;
            const uint8_t alpha = c[3];

            // Compute CAS weight per pixel from green/luminance neighborhood.
            auto luma = [](const uint8_t* p) -> float {
                return (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f;
            };
            const float lc = luma(c);
            const float ln = luma(n);
            const float ls = luma(s);
            const float ll = luma(l);
            const float lr = luma(r);
            const float mn = std::min({ lc, ln, ls, ll, lr });
            const float mx = std::max({ lc, ln, ls, ll, lr });
            const float d_min = mn;
            const float d_max = 1.0f - mx;
            const float amp = std::sqrt(std::clamp(std::min(d_min, d_max) / std::max(mx, 1e-4f), 0.0f, 1.0f));
            const float weight = amp * peak;
            const float rcp_w = 1.0f / (1.0f + 4.0f * weight);

            float grain = 0.0f;
            if (is_world_3d && alpha >= 240 && lc > 0.05f && lc < 0.95f) {
                const float local_var = std::fabs(ll - lr) + std::fabs(ln - ls);
                if (local_var > 0.015f) {
                    const int px_per = std::max(w / 4, 8);
                    const int py_per = std::max(h / 4, 8);
                    const float nx = (float(x) / float(w)) * float(px_per);
                    const float ny = (float(y) / float(h)) * float(py_per);
                    const float n1 = stb_perlin_noise3(nx, ny, float(seed_z) * 0.37f, px_per, py_per, 256);
                    const float n2 = stb_perlin_noise3(nx * 2.0f, ny * 2.0f, float(seed_z) * 0.71f + 13.0f,
                                                       px_per * 2, py_per * 2, 256);
                    grain = (n1 * 0.65f + n2 * 0.35f) * 0.030f * std::min(local_var * 6.0f, 1.0f);
                }
            }

            for (int ch = 0; ch < 3; ++ch) {
                const float vc = c[ch] / 255.0f;
                const float vn = n[ch] / 255.0f;
                const float vs = s[ch] / 255.0f;
                const float vl = l[ch] / 255.0f;
                const float vr = r[ch] / 255.0f;
                float sharpened = (vc + (vn + vs + vl + vr) * weight) * rcp_w;
                // Tight anti-ringing clamp around local neighborhood for crisp halo-free edges.
                const float ch_min = std::min({ vc, vn, vs, vl, vr });
                const float ch_max = std::max({ vc, vn, vs, vl, vr });
                sharpened = std::clamp(sharpened, ch_min - 0.04f, ch_max + 0.04f) + grain;
                img.px[idx * 4 + ch] = to_u8(std::clamp(sharpened, 0.0f, 1.0f));
            }

            if (!is_world_3d && alpha > 0 && alpha < 255) {
                const float a = alpha / 255.0f;
                const float refined = std::clamp((a - 0.5f) * 1.45f + 0.5f, 0.0f, 1.0f);
                img.px[idx * 4 + 3] = to_u8(refined);
            }
        }
    }
}

ImageRGBA upscale_hd(const ImageRGBA& orig, int scale, WrapMode wx, WrapMode wy, bool is_world_3d, uint64_t seed) {
    if (scale <= 1 || orig.w <= 0 || orig.h <= 0) {
        return orig;
    }
    FloatImage f = to_premult(orig);
    const int target_w = orig.w * scale;
    const int target_h = orig.h * scale;

    if (is_world_3d) {
        // Direct Lanczos-3 4x preserves crisp 1px brick/metal/runway detail cleanly.
        f = resample_lanczos(f, target_w, target_h, wx, wy);
    } else {
        // 2D HUD / text / icons: crisp Scale2x-style diagonal smoothing + Catmull-Rom.
        f = upscale_2x_crisp_2d(f, wx, wy);
        if (f.w != target_w || f.h != target_h) {
            f = resample_catmull_rom(f, target_w, target_h, wx, wy);
        }
    }

    ImageRGBA out = from_premult(f);
    enhance_hd_details(out, wx, wy, is_world_3d, seed);
    return out;
}

ImageRGBA crop_image(const ImageRGBA& src, int x0, int y0, int cw, int ch) {
    ImageRGBA out(cw, ch);
    for (int y = 0; y < ch; ++y) {
        const int sy = std::clamp(y0 + y, 0, src.h - 1);
        for (int x = 0; x < cw; ++x) {
            const int sx = std::clamp(x0 + x, 0, src.w - 1);
            std::memcpy(&out.px[(size_t(y) * cw + x) * 4],
                        &src.px[(size_t(sy) * src.w + sx) * 4], 4);
        }
    }
    return out;
}

std::vector<uint8_t> encode_png_memory(const ImageRGBA& img) {
    std::vector<uint8_t> buf;
    buf.reserve(size_t(img.w) * img.h * 2);
    auto cb = [](void* ctx, void* data, int size) {
        auto* v = static_cast<std::vector<uint8_t>*>(ctx);
        const auto* b = static_cast<const uint8_t*>(data);
        v->insert(v->end(), b, b + size);
    };
    stbi_write_png_to_func(cb, &buf, img.w, img.h, 4, img.px.data(), img.w * 4);
    return buf;
}

WrapMode wrap_mode_from_cm(uint8_t cm, uint8_t mask) {
    if (mask == 0 || (cm & G_TX_CLAMP)) return WrapMode::Clamp;
    if (cm & G_TX_MIRROR) return WrapMode::Mirror;
    return WrapMode::Wrap;
}

std::string hex_hash(uint64_t h) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016" PRIx64, h);
    return std::string(buf);
}

// Compute CALC_DXT exactly as libultra gbi.h defines it.
uint16_t calc_dxt(uint32_t width, uint32_t siz) {
    uint32_t bpr = 0;
    if (siz == G_IM_SIZ_4b)       bpr = width >> 1;
    else if (siz == G_IM_SIZ_8b)  bpr = width;
    else if (siz == G_IM_SIZ_16b) bpr = width * 2;
    else if (siz == G_IM_SIZ_32b) bpr = width * 2;  // 32b uses 2 bytes per pixel in lower/upper TMEM
    const uint32_t words = std::max((bpr + 7u) >> 3, 1u);
    return static_cast<uint16_t>((1u << 11) + words - 1u) / words;
}

uint16_t gbi_load_block_lrs(uint32_t width, uint32_t height, uint32_t siz) {
    const uint32_t n = width * height;
    if (siz == G_IM_SIZ_4b)       return static_cast<uint16_t>(((n + 3u) >> 2) - 1u);
    if (siz == G_IM_SIZ_8b)       return static_cast<uint16_t>(((n + 1u) >> 1) - 1u);
    if (siz == G_IM_SIZ_16b)      return static_cast<uint16_t>(n - 1u);
    return static_cast<uint16_t>(n - 1u);
}

uint16_t gbi_tile_line(uint32_t width, uint32_t siz) {
    if (siz == G_IM_SIZ_4b)       return static_cast<uint16_t>((((width >> 1) + 7u) >> 3));
    if (siz == G_IM_SIZ_8b)       return static_cast<uint16_t>(((width + 7u) >> 3));
    if (siz == G_IM_SIZ_16b)      return static_cast<uint16_t>(((width * 2u + 7u) >> 3));
    return static_cast<uint16_t>(((width * 2u + 7u) >> 3));
}

struct ReplacementJob {
    std::string rel_path;
    std::vector<uint64_t> hashes;
    ImageRGBA orig;
    ImageRGBA prebuilt_hd;  // Used for stitched UVBT tiles / mipmaps
    bool has_prebuilt_hd = false;
    WrapMode wx = WrapMode::Clamp;
    WrapMode wy = WrapMode::Clamp;
    bool is_world_3d = true;
    uint64_t seed = 0;
};

struct UvtxParsed {
    int index = -1;
    uint16_t size = 0;
    uint16_t gfx_count = 0;
    std::vector<uint8_t> tex_bytes;
    std::vector<uint32_t> dl_w0;
    std::vector<uint32_t> dl_w1;
    uint16_t width = 0;
    uint16_t height = 0;
    uint8_t bitdepth = 0;
    uint16_t tex_id = 0;
    uint16_t sec_tex_id = 0;
    uint8_t unk22 = 0;
    bool valid = false;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
            "Usage: %s <thermic64.eu.z64> <output.rtz> [--scale 4] [--sample-sheet out.png]\n",
            argv[0]);
        return 1;
    }

    const std::filesystem::path rom_path = argv[1];
    const std::filesystem::path out_rtz  = argv[2];
    int scale = 4;
    std::filesystem::path sample_sheet_path;

    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            scale = std::clamp(std::atoi(argv[++i]), 2, 8);
        } else if (std::strcmp(argv[i], "--sample-sheet") == 0 && i + 1 < argc) {
            sample_sheet_path = argv[++i];
        }
    }

    std::vector<uint8_t> rom;
    if (!load_rom_big_endian(rom_path, rom)) {
        return 1;
    }

    // 1. Parse filetable -> offsets of UVTX and UVBT blocks in filesys.
    std::vector<uint32_t> uvtx_offsets;
    std::vector<uint32_t> uvbt_offsets;
    {
        auto chunks = parse_iff(rom, kEuFiletableOff);
        uint32_t rom_off = kEuFilesysOff;
        for (const auto& c : chunks) {
            if (std::strcmp(c.tag, "TABL") != 0) continue;
            for (size_t i = 0; i + 8 <= c.data.size(); i += 8) {
                const uint8_t* e = c.data.data() + i;
                const uint32_t bsz = read_be32(e + 4);
                if (std::memcmp(e, "UVTX", 4) == 0) {
                    uvtx_offsets.push_back(rom_off);
                } else if (std::memcmp(e, "UVBT", 4) == 0) {
                    uvbt_offsets.push_back(rom_off);
                }
                rom_off += bsz;
            }
        }
    }

    std::printf("[pw64-hd] Found %zu UVTX and %zu UVBT blocks in EU ROM (scale=%dx)\n",
                uvtx_offsets.size(), uvbt_offsets.size(), scale);

    // 2. Parse all UVTX raw data first (so multi-texture UVTX can resolve sec_tex_id).
    std::vector<UvtxParsed> uvtx_list(uvtx_offsets.size());
    std::unordered_map<uint16_t, size_t> uvtx_by_id;

    for (size_t i = 0; i < uvtx_offsets.size(); ++i) {
        auto chunks = parse_iff(rom, uvtx_offsets[i]);
        for (const auto& c : chunks) {
            if (std::strcmp(c.tag, "COMM") != 0 || c.data.size() < 20) continue;
            UvtxParsed u;
            u.index = static_cast<int>(i);
            u.size = read_be16(c.data.data() + 0);
            u.gfx_count = read_be16(c.data.data() + 2);
            const size_t dl_off = 20u + u.size;
            const size_t dl_end = dl_off + size_t(u.gfx_count) * 8u;
            if (dl_end + 11 > c.data.size()) continue;

            u.tex_bytes.assign(c.data.begin() + 20, c.data.begin() + 20 + u.size);
            u.dl_w0.resize(u.gfx_count);
            u.dl_w1.resize(u.gfx_count);
            for (uint16_t g = 0; g < u.gfx_count; ++g) {
                u.dl_w0[g] = read_be32(c.data.data() + dl_off + g * 8);
                u.dl_w1[g] = read_be32(c.data.data() + dl_off + g * 8 + 4);
            }
            const uint8_t* meta = c.data.data() + dl_end;
            u.width      = read_be16(meta + 0);
            u.height     = read_be16(meta + 2);
            u.bitdepth   = meta[4];
            // meta[5]=unkF, meta[6]=unk10 (u8!)
            u.tex_id     = read_be16(meta + 7) & 0x0FFFu;
            u.sec_tex_id = read_be16(meta + 9);
            if (dl_end + 14 <= c.data.size()) {
                u.unk22 = meta[13];
            }
            u.valid = true;
            uvtx_list[i] = std::move(u);
            uvtx_by_id[uvtx_list[i].tex_id] = i;
            break;
        }
    }

    // 3. Simulate RT64 TMEM for every UVTX and collect replacement jobs.
    std::vector<ReplacementJob> jobs;
    std::unordered_map<uint64_t, size_t> hash_to_job;

    auto register_hash = [&](uint64_t h, size_t job_idx) -> bool {
        if (hash_to_job.find(h) != hash_to_job.end()) {
            return false;
        }
        hash_to_job[h] = job_idx;
        jobs[job_idx].hashes.push_back(h);
        return true;
    };

    size_t uvtx_tiles_total = 0;
    size_t uvtx_sprt_aliases = 0;

    for (size_t i = 0; i < uvtx_list.size(); ++i) {
        const UvtxParsed& u = uvtx_list[i];
        if (!u.valid || u.tex_bytes.empty()) continue;

        uint8_t tmem[kTmemBytes]{};
        RT64::LoadTile tiles[8]{};
        bool tile_sized[8]{};
        RT64::LoadTexture cur_tex{};
        const std::vector<uint8_t>* cur_buf = &u.tex_bytes;
        int setimg_seen = 0;

        for (uint16_t g = 0; g < u.gfx_count; ++g) {
            const uint32_t w0 = u.dl_w0[g];
            const uint32_t w1 = u.dl_w1[g];
            const uint8_t op = uint8_t(w0 >> 24);

            if (op == 0xFD) {  // G_SETTIMG
                cur_tex.fmt   = uint8_t((w0 >> 21) & 0x7u);
                cur_tex.siz   = uint8_t((w0 >> 19) & 0x3u);
                cur_tex.width = uint16_t((w0 & 0xFFFu) + 1u);
                cur_tex.address = 0;
                if (setimg_seen == 0) {
                    cur_buf = &u.tex_bytes;
                } else {
                    const uint16_t sec_id = u.sec_tex_id & 0x0FFFu;
                    if (sec_id < uvtx_list.size() && uvtx_list[sec_id].valid) {
                        cur_buf = &uvtx_list[sec_id].tex_bytes;
                    } else if (auto it = uvtx_by_id.find(sec_id); it != uvtx_by_id.end()) {
                        cur_buf = &uvtx_list[it->second].tex_bytes;
                    }
                }
                ++setimg_seen;
            } else if (op == 0xF5) {  // G_SETTILE
                const uint8_t tidx = uint8_t((w1 >> 24) & 0x7u);
                RT64::LoadTile& t = tiles[tidx];
                t.fmt     = uint8_t((w0 >> 21) & 0x7u);
                t.siz     = uint8_t((w0 >> 19) & 0x3u);
                t.line    = uint16_t((w0 >> 9) & 0x1FFu);
                t.tmem    = uint16_t(w0 & 0x1FFu);
                t.palette = uint8_t((w1 >> 20) & 0xFu);
                t.cmt     = uint8_t((w1 >> 18) & 0x3u);
                t.maskt   = uint8_t((w1 >> 14) & 0xFu);
                t.shiftt  = uint8_t((w1 >> 10) & 0xFu);
                t.cms     = uint8_t((w1 >> 8)  & 0x3u);
                t.masks   = uint8_t((w1 >> 4)  & 0xFu);
                t.shifts  = uint8_t(w1 & 0xFu);
            } else if (op == 0xF3) {  // G_LOADBLOCK
                const uint8_t tidx = uint8_t((w1 >> 24) & 0x7u);
                RT64::LoadTile& t = tiles[tidx];
                t.uls = uint16_t((w0 >> 12) & 0xFFFu);
                t.ult = uint16_t(w0 & 0xFFFu);
                t.lrs = uint16_t((w1 >> 12) & 0xFFFu);
                t.lrt = uint16_t(w1 & 0xFFFu);
                rt64_load_block(tmem, t, cur_tex, cur_buf->data(), cur_buf->size());
            } else if (op == 0xF2) {  // G_SETTILESIZE
                const uint8_t tidx = uint8_t((w1 >> 24) & 0x7u);
                RT64::LoadTile& t = tiles[tidx];
                t.uls = uint16_t((w0 >> 12) & 0xFFFu);
                t.ult = uint16_t(w0 & 0xFFFu);
                t.lrs = uint16_t((w1 >> 12) & 0xFFFu);
                t.lrt = uint16_t(w1 & 0xFFFu);
                tile_sized[tidx] = true;
            }
        }

        // Emit jobs for every sized tile in this UVTX (tile 0 = main, tiles 1..5 = mipmaps or secondary).
        size_t base_job_idx = SIZE_MAX;
        for (int tidx = 0; tidx < 7; ++tidx) {
            if (!tile_sized[tidx]) continue;
            const RT64::LoadTile& t = tiles[tidx];
            if (t.line == 0) continue;

            uint16_t sw = 0, sh = 0;
            compute_sample_dims(t, sw, sh);
            if (sw == 0 || sh == 0 || sw > 256 || sh > 256) continue;
            if (RT64::TMEMHasher::requiresRawTMEM(t, sw, sh, 0)) continue;

            const uint64_t h = RT64::TMEMHasher::hash(tmem, t, sw, sh, 0, RT64::TMEMHasher::CurrentHashVersion);
            if (hash_to_job.find(h) != hash_to_job.end()) {
                if (tidx == 0) base_job_idx = hash_to_job[h];
                continue;
            }

            ImageRGBA decoded = decode_tmem_to_rgba(tmem, t, sw, sh);
            ReplacementJob job;
            char name[96];
            std::snprintf(name, sizeof(name), "textures/uvtx_%03zu_t%d_%016" PRIx64 ".png", i, tidx, h);
            job.rel_path = name;
            job.orig = std::move(decoded);
            job.wx = wrap_mode_from_cm(t.cms, t.masks);
            job.wy = wrap_mode_from_cm(t.cmt, t.maskt);
            job.is_world_3d = true;
            job.seed = h;

            const size_t jidx = jobs.size();
            jobs.push_back(std::move(job));
            register_hash(h, jidx);
            if (tidx == 0) base_job_idx = jidx;
            ++uvtx_tiles_total;
        }

        // Also compute the uvSprt_80230750 (2D sprite via SP_TEXSHUF) hash alias if applicable.
        if (base_job_idx != SIZE_MAX && u.width > 0 && u.height > 0 && u.width <= 128 && u.height <= 128) {
            uint8_t s_fmt = G_IM_FMT_RGBA;
            if (u.unk22 == 1) s_fmt = G_IM_FMT_I;
            else if (u.unk22 == 2) s_fmt = G_IM_FMT_IA;
            uint8_t s_siz = G_IM_SIZ_16b;
            if (u.bitdepth == 4) s_siz = G_IM_SIZ_4b;
            else if (u.bitdepth == 8) s_siz = G_IM_SIZ_8b;

            const size_t expected = (size_t(u.width) * u.height * u.bitdepth) / 8u;
            if (expected <= u.tex_bytes.size() && expected <= kTmemBytes) {
                uint8_t stmem[kTmemBytes]{};
                RT64::LoadTexture ltex{};
                ltex.fmt = s_fmt;
                ltex.siz = (s_siz == G_IM_SIZ_32b) ? G_IM_SIZ_32b : G_IM_SIZ_16b;
                ltex.width = 1;
                ltex.address = 0;

                RT64::LoadTile ltile{};
                ltile.fmt = s_fmt;
                ltile.siz = ltex.siz;
                ltile.line = 0;
                ltile.tmem = 0;
                ltile.uls = 0;
                ltile.ult = 0;
                ltile.lrs = gbi_load_block_lrs(u.width, u.height, s_siz);
                ltile.lrt = 0;  // SP_TEXSHUF -> dxt = 0

                rt64_load_block(stmem, ltile, ltex, u.tex_bytes.data(), u.tex_bytes.size());

                RT64::LoadTile rtile{};
                rtile.fmt = s_fmt;
                rtile.siz = s_siz;
                rtile.line = gbi_tile_line(u.width, s_siz);
                rtile.tmem = 0;
                rtile.cms = G_TX_CLAMP;
                rtile.cmt = G_TX_CLAMP;
                rtile.masks = 0;
                rtile.maskt = 0;
                rtile.uls = 0;
                rtile.ult = 0;
                rtile.lrs = uint16_t((u.width - 1u) << 2);
                rtile.lrt = uint16_t((u.height - 1u) << 2);

                if (rtile.line > 0 && !RT64::TMEMHasher::requiresRawTMEM(rtile, u.width, u.height, 0)) {
                    const uint64_t sh = RT64::TMEMHasher::hash(stmem, rtile, u.width, u.height, 0,
                                                               RT64::TMEMHasher::CurrentHashVersion);
                    if (register_hash(sh, base_job_idx)) {
                        ++uvtx_sprt_aliases;
                    }
                }
            }
        }
    }

    // 4. Parse all UVBT (2D HUD / menus / logos / portraits), stitch full sprite,
    //    upscale cleanly as ONE seamless image, then slice back into RT64 tiles!
    size_t uvbt_tiles_total = 0;
    size_t uvbt_skipped_partial = 0;

    for (size_t i = 0; i < uvbt_offsets.size(); ++i) {
        auto chunks = parse_iff(rom, uvbt_offsets[i]);
        for (const auto& c : chunks) {
            if (std::strcmp(c.tag, "COMM") != 0 || c.data.size() < 14) continue;
            const uint16_t bmfmt    = read_be16(c.data.data() + 0);
            const uint16_t bitdepth = read_be16(c.data.data() + 2);
            const uint16_t width    = read_be16(c.data.data() + 4);
            const uint16_t pad_w    = read_be16(c.data.data() + 6);
            const uint16_t height   = read_be16(c.data.data() + 8);
            const uint16_t tw       = read_be16(c.data.data() + 10);
            const uint16_t th       = read_be16(c.data.data() + 12);
            (void)pad_w;
            if (width == 0 || height == 0 || tw == 0 || th == 0) continue;

            uint8_t siz = G_IM_SIZ_16b;
            if (bitdepth == 4) siz = G_IM_SIZ_4b;
            else if (bitdepth == 8) siz = G_IM_SIZ_8b;
            else if (bitdepth == 16) siz = G_IM_SIZ_16b;
            else if (bitdepth == 32) siz = G_IM_SIZ_32b;
            else continue;

            // Matches uvSprtSetBlit (src/kernel/sprite.c lines 347-365):
            const bool texshuf = !(bmfmt == G_IM_FMT_RGBA && bitdepth == 32);

            const int nx = (width + tw - 1) / tw;
            const int ny = (height + th - 1) / th;
            const uint8_t* ptr = c.data.data() + 14;
            const uint8_t* end = c.data.data() + c.data.size();

            struct TileInfo {
                int gx = 0, gy = 0;
                int actual_w = 0, actual_h = 0;
                uint64_t hash = 0;
                bool hash_valid = false;
                ImageRGBA decoded;
            };
            std::vector<TileInfo> sprite_tiles;
            sprite_tiles.reserve(size_t(nx) * ny);

            ImageRGBA stitched(nx * tw, ny * th);

            for (int gy = 0; gy < ny; ++gy) {
                for (int gx = 0; gx < nx; ++gx) {
                    const int act_h = ((height % th != 0) && (gy == ny - 1)) ? (height % th) : th;
                    const int act_w = ((width % tw != 0) && (gx == nx - 1)) ? (width % tw) : tw;
                    const size_t tile_bytes = (size_t(act_h) * tw * bitdepth) / 8u;
                    if (ptr + tile_bytes > end) {
                        ptr = end;
                        continue;
                    }

                    uint8_t tmem[kTmemBytes]{};
                    RT64::LoadTexture ltex{};
                    ltex.fmt = uint8_t(bmfmt);
                    ltex.siz = (siz == G_IM_SIZ_32b) ? G_IM_SIZ_32b : G_IM_SIZ_16b;
                    ltex.width = 1;
                    ltex.address = 0;

                    RT64::LoadTile ltile{};
                    ltile.fmt = uint8_t(bmfmt);
                    ltile.siz = ltex.siz;
                    ltile.line = 0;
                    ltile.tmem = 0;
                    ltile.uls = 0;
                    ltile.ult = 0;
                    ltile.lrs = gbi_load_block_lrs(tw, th, siz);
                    ltile.lrt = texshuf ? 0 : calc_dxt(tw, siz);

                    rt64_load_block(tmem, ltile, ltex, ptr, tile_bytes);

                    RT64::LoadTile rtile{};
                    rtile.fmt = uint8_t(bmfmt);
                    rtile.siz = siz;
                    rtile.line = gbi_tile_line(tw, siz);
                    rtile.tmem = 0;
                    rtile.cms = G_TX_CLAMP;
                    rtile.cmt = G_TX_CLAMP;
                    rtile.masks = 0;
                    rtile.maskt = 0;
                    rtile.uls = 0;
                    rtile.ult = 0;
                    rtile.lrs = uint16_t((tw - 1u) << 2);
                    rtile.lrt = uint16_t((th - 1u) << 2);

                    TileInfo ti;
                    ti.gx = gx;
                    ti.gy = gy;
                    ti.actual_w = act_w;
                    ti.actual_h = act_h;
                    ti.decoded = decode_tmem_to_rgba(tmem, rtile, tw, act_h);

                    // Blit decoded tile into the stitched canvas.
                    for (int y = 0; y < act_h; ++y) {
                        std::memcpy(&stitched.px[(size_t(gy * th + y) * stitched.w + gx * tw) * 4],
                                    &ti.decoded.px[size_t(y) * tw * 4], size_t(tw) * 4);
                    }

                    // Only emit deterministic hash when full tile bytes exist (act_h == th).
                    if (act_h == th && rtile.line > 0 && !RT64::TMEMHasher::requiresRawTMEM(rtile, tw, th, 0)) {
                        ti.hash = RT64::TMEMHasher::hash(tmem, rtile, tw, th, 0,
                                                         RT64::TMEMHasher::CurrentHashVersion);
                        ti.hash_valid = true;
                    } else if (act_h != th) {
                        ++uvbt_skipped_partial;
                    }

                    sprite_tiles.push_back(std::move(ti));
                    ptr += tile_bytes;
                }
            }

            // Upscale the full stitched canvas (preserving transparent padding outside width x height
            // so right/bottom tile padding never smears border pixels!).
            ImageRGBA hd_full = upscale_hd(stitched, scale, WrapMode::Clamp, WrapMode::Clamp, false,
                                           uint64_t(i) * 0x9E3779B97F4A7C15ULL);

            for (const auto& ti : sprite_tiles) {
                if (!ti.hash_valid) continue;
                if (hash_to_job.find(ti.hash) != hash_to_job.end()) continue;

                // Slice exact (tw*scale x th*scale) tile directly out of the stitched HD canvas.
                ImageRGBA tile_hd = crop_image(hd_full, ti.gx * tw * scale, ti.gy * th * scale,
                                               tw * scale, th * scale);

                ReplacementJob job;
                char name[96];
                std::snprintf(name, sizeof(name), "textures/uvbt_%03zu_%dx%d_%016" PRIx64 ".png",
                              i, ti.gx, ti.gy, ti.hash);
                job.rel_path = name;
                job.orig = ti.decoded;
                job.prebuilt_hd = std::move(tile_hd);
                job.has_prebuilt_hd = true;
                job.is_world_3d = false;
                job.seed = ti.hash;

                const size_t jidx = jobs.size();
                jobs.push_back(std::move(job));
                register_hash(ti.hash, jidx);
                ++uvbt_tiles_total;
            }
            break;
        }
    }

    std::printf("[pw64-hd] Collected %zu unique texture PNGs (%zu UVTX tiles + %zu UVTX sprite aliases, %zu UVBT tiles, %zu partial UVBT skipped)\n",
                jobs.size(), uvtx_tiles_total, uvtx_sprt_aliases, uvbt_tiles_total, uvbt_skipped_partial);

    // 5. Upscale remaining UVTX jobs and PNG-encode all jobs in parallel!
    std::vector<std::vector<uint8_t>> encoded_pngs(jobs.size());
    std::vector<ImageRGBA> sample_hd(std::min<size_t>(jobs.size(), 24));
    std::atomic<size_t> next_job{ 0 };

    const unsigned num_threads = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> workers;
    workers.reserve(num_threads);

    for (unsigned t = 0; t < num_threads; ++t) {
        workers.emplace_back([&]() {
            while (true) {
                const size_t idx = next_job.fetch_add(1);
                if (idx >= jobs.size()) break;
                const ReplacementJob& job = jobs[idx];
                ImageRGBA hd = job.has_prebuilt_hd
                    ? job.prebuilt_hd
                    : upscale_hd(job.orig, scale, job.wx, job.wy, job.is_world_3d, job.seed);
                if (idx < sample_hd.size()) {
                    sample_hd[idx] = hd;
                }
                encoded_pngs[idx] = encode_png_memory(hd);
            }
        });
    }
    for (auto& th : workers) th.join();

    // Optional visual verification contact sheet (Original nearest-4x vs HD 4x side-by-side).
    if (!sample_sheet_path.empty() && !jobs.empty()) {
        std::vector<size_t> picks;
        // Pick diverse 32x32+ UVTX and UVBT samples.
        for (size_t i = 0; i < jobs.size() && picks.size() < 8; ++i) {
            if (jobs[i].is_world_3d && jobs[i].orig.w >= 32 && jobs[i].orig.h >= 32) {
                picks.push_back(i);
            }
        }
        for (size_t i = 0; i < jobs.size() && picks.size() < 12; ++i) {
            if (!jobs[i].is_world_3d && jobs[i].orig.w >= 32 && jobs[i].orig.h >= 32) {
                picks.push_back(i);
            }
        }

        const int cell = 128;
        const int pad = 8;
        const int cols = 2;  // 2 pairs per row (4 cells wide)
        const int rows = int((picks.size() + cols - 1) / cols);
        ImageRGBA sheet(cols * (cell * 2 + pad * 3), rows * (cell + pad * 2));
        // Dark checkerboard background so alpha shows clearly.
        for (int y = 0; y < sheet.h; ++y) {
            for (int x = 0; x < sheet.w; ++x) {
                const uint8_t c = (((x / 8) + (y / 8)) & 1) ? 42 : 56;
                uint8_t* p = &sheet.px[(size_t(y) * sheet.w + x) * 4];
                p[0] = p[1] = p[2] = c;
                p[3] = 255;
            }
        }
        auto blit_fit = [&](const ImageRGBA& src, int bx, int by, bool nearest) {
            for (int y = 0; y < cell; ++y) {
                const int sy = std::min((y * src.h) / cell, src.h - 1);
                for (int x = 0; x < cell; ++x) {
                    const int sx = std::min((x * src.w) / cell, src.w - 1);
                    const uint8_t* sp = &src.px[(size_t(sy) * src.w + sx) * 4];
                    uint8_t* dp = &sheet.px[(size_t(by + y) * sheet.w + bx + x) * 4];
                    const float a = sp[3] / 255.0f;
                    for (int k = 0; k < 3; ++k) {
                        dp[k] = uint8_t(sp[k] * a + dp[k] * (1.0f - a));
                    }
                    dp[3] = 255;
                }
            }
            (void)nearest;
        };
        for (size_t p = 0; p < picks.size(); ++p) {
            const size_t ji = picks[p];
            const int r = int(p) / cols;
            const int c = int(p) % cols;
            const int x0 = c * (cell * 2 + pad * 3) + pad;
            const int y0 = r * (cell + pad * 2) + pad;
            ImageRGBA hd = jobs[ji].has_prebuilt_hd
                ? jobs[ji].prebuilt_hd
                : upscale_hd(jobs[ji].orig, scale, jobs[ji].wx, jobs[ji].wy, jobs[ji].is_world_3d, jobs[ji].seed);
            blit_fit(jobs[ji].orig, x0, y0, true);
            blit_fit(hd, x0 + cell + pad, y0, false);
        }
        std::filesystem::create_directories(sample_sheet_path.parent_path());
        stbi_write_png(sample_sheet_path.string().c_str(), sheet.w, sheet.h, 4, sheet.px.data(), sheet.w * 4);
        std::printf("[pw64-hd] Wrote visual sample sheet: %s\n", sample_sheet_path.string().c_str());
    }

    // 6. Build rt64.json + mod.json and write .rtz ZIP archive.
    nlohmann::json rt64_json;
    rt64_json["configuration"] = {
        { "configurationVersion", 3 },
        { "autoPath", "rt64" },
        { "defaultOperation", "stream" },
        { "defaultShift", "half" },
        { "hashVersion", RT64::TMEMHasher::CurrentHashVersion }
    };
    rt64_json["textures"] = nlohmann::json::array();
    rt64_json["operationFilters"] = nlohmann::json::array();
    rt64_json["shiftFilters"] = nlohmann::json::array();
    rt64_json["extraFiles"] = nlohmann::json::array();

    size_t total_hash_entries = 0;
    for (const auto& job : jobs) {
        for (uint64_t h : job.hashes) {
            rt64_json["textures"].push_back({
                { "path", job.rel_path },
                { "hashes", { { "rt64", hex_hash(h) }, { "rice", "" } } }
            });
            ++total_hash_entries;
        }
    }

    nlohmann::json mod_json = {
        { "game_id", "thermic64" },
        { "id", "thermic64_hd_textures" },
        { "display_name", "Thermic64 HD Textures (" + std::to_string(scale) + "x)" },
        { "short_description", "4x HD textures for all islands, vehicles, and 2D HUD sprites." },
        { "description", "Locally generated 4x HD texture pack for the European version with seamless tiling and edge-directed upscaling. Live-toggleable via F5 / L3." },
        { "version", "0.2.0" },
        { "authors", nlohmann::json::array({ "Thermic64: Recompiled" }) },
        { "minimum_recomp_version", "0.1.0" },
        { "enabled_by_default", true }
    };

    const std::string rt64_str = rt64_json.dump(2);
    const std::string mod_str  = mod_json.dump(2);

    std::filesystem::create_directories(out_rtz.parent_path());
    std::filesystem::remove(out_rtz);

    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file(&zip, out_rtz.string().c_str(), 0)) {
        std::fprintf(stderr, "error: failed to create output archive %s\n", out_rtz.string().c_str());
        return 1;
    }

    auto add_mem = [&](const std::string& name, const void* data, size_t len, mz_uint level) -> bool {
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), data, len, level)) {
            std::fprintf(stderr, "error: failed adding %s to archive\n", name.c_str());
            return false;
        }
        return true;
    };

    if (!add_mem("mod.json", mod_str.data(), mod_str.size(), MZ_BEST_COMPRESSION) ||
        !add_mem("rt64.json", rt64_str.data(), rt64_str.size(), MZ_BEST_COMPRESSION)) {
        mz_zip_writer_end(&zip);
        return 1;
    }

    // PNGs are already zlib-compressed -> store with level 0 for instant RT64 streaming!
    for (size_t i = 0; i < jobs.size(); ++i) {
        if (!add_mem(jobs[i].rel_path, encoded_pngs[i].data(), encoded_pngs[i].size(), MZ_NO_COMPRESSION)) {
            mz_zip_writer_end(&zip);
            return 1;
        }
    }

    if (!mz_zip_writer_finalize_archive(&zip)) {
        std::fprintf(stderr, "error: failed finalizing archive\n");
        mz_zip_writer_end(&zip);
        return 1;
    }
    mz_zip_writer_end(&zip);

    const uintmax_t final_bytes = std::filesystem::file_size(out_rtz);
    std::printf("[pw64-hd] Done: %s (%.2f MiB, %zu PNGs, %zu RT64 v%u hashes)\n",
                out_rtz.string().c_str(),
                double(final_bytes) / (1024.0 * 1024.0),
                jobs.size(), total_hash_entries, RT64::TMEMHasher::CurrentHashVersion);
    return 0;
}
