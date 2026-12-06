#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace pw64 {

enum class RomFormat {
    Unknown,
    Z64,  // big endian,     0x80371240
    N64,  // little endian,  0x40123780
    V64,  // byte swapped,   0x37804012
};

struct RomHeader {
    RomFormat   format = RomFormat::Unknown;
    uint32_t    crc1 = 0;
    uint32_t    crc2 = 0;
    std::string internal_name;
    std::string cartridge_id;
    char        region = '\0';
    uint8_t     revision = 0;
    uint64_t    size_bytes = 0;
};

// European version (NPWP, rev 0)
//   sha1 (z64) fa4e0a1941eea83e09ca00197569e2464d70ecb0
inline constexpr char        kTargetCartridgeId[] = "PW";
inline constexpr char        kTargetRegion        = 'P';
inline constexpr uint8_t     kTargetRevision      = 0;
inline constexpr uint64_t    kTargetSizeBytes     = 8u * 1024u * 1024u;

inline constexpr uint32_t    kTargetCrc1 = 0x1AA05AD5;
inline constexpr uint32_t    kTargetCrc2 = 0x46F52D80;

std::string to_string(RomFormat format);
bool read_header(const std::filesystem::path& path, RomHeader& out, std::string& error);
bool verify(const RomHeader& header, std::vector<std::string>& problems);

// XXH3-64 of the big-endian European-version .z64 image.
inline constexpr uint64_t kRomHash = 0xE4448DEC4A0BA0FFULL;
inline constexpr char8_t  kGameId[] = u8"thermic64.eu";
inline constexpr char     kModGameId[] = "thermic64";
inline constexpr char     kDisplayName[] = "Thermic64 (Europe)";

inline constexpr uint32_t kEntrypoint = 0x80200050u;

}  // namespace pw64
