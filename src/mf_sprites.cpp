// mf_sprites.cpp - launcher-side custom Samus sprite packs.
//
// The runtime already loads a compiled `samus.mfs` next to the EXE. This module
// gives the launcher four ways to create one:
//   * install an existing MFS1/MFS2/MFS3/MFS4 pack,
//   * compile a traditional tile-atlas image (BMP/PNG) + palettes.txt,
//   * start from a 2x atlas decoded from the cartridge graphics, or
//   * generate a blank 2x atlas and a palette template for editing.
// It deliberately does not reinterpret the clean reference PNGs in
// samus_sprites/ directly: those are art references, while the game's editable
// sheet is the tile atlas produced by tools/samus/samus_sheets.py.

#include "mf_sprites.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "common/launcher_gl.h"
#include "common/launcher_ini.h"
#include "mf_skin_pack.h"
#include "recomp_launcher.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__)
#include <limits.h>
#include <unistd.h>
#endif

namespace {

constexpr std::size_t kMaxPackBytes = 4u * 1024u * 1024u;
constexpr int kBaseWidth = 512;
constexpr int kTile = 8;
constexpr std::uint8_t kMagenta[3] = {255, 0, 255};

// Exact cartridge palette banks (BGR555 expanded to 8-bit RGB). These are the
// default Fusion, Varia, Gravity and SA-X suit banks at 0x28dd7c..0x28dddc.
constexpr const char* kFusionPalette[16] = {
    "989898", "989898", "48F8A0", "00A0E0", "3850A8", "401880",
    "F8F8F8", "F8F800", "B02000", "E82800", "701800", "00F870",
    "A8A800", "90C8B0", "407860", "302850"};
constexpr const char* kVariaPalette[16] = {
    "989898", "000000", "E0F800", "70C018", "6050C0", "500040",
    "F8F8F8", "F0B000", "B02000", "E82800", "701800", "00F870",
    "B80078", "90C8B0", "509078", "305030"};
constexpr const char* kGravityPalette[16] = {
    "989898", "000000", "D8A0B8", "803888", "401878", "300048",
    "F8F8F8", "60F800", "B02000", "E82800", "701800", "00F870",
    "00A8B0", "90C8B0", "509078", "000000"};
constexpr const char* kSaXPalette[16] = {
    "989898", "000000", "F8B800", "F06800", "983000", "300048",
    "F8F8F8", "788000", "B02000", "E82800", "701800", "00F870",
    "404000", "90C8B0", "407860", "302850"};

struct GraphicsPart {
    std::uint32_t offset = 0;
    std::uint32_t count = 0;
    std::string name;
};
struct PalettePart {
    std::uint32_t offset = 0;
    std::uint32_t count = 0;
    std::string name;
};
struct Layout {
    std::vector<GraphicsPart> graphics;
    std::vector<PalettePart> palettes;
};

std::filesystem::path exe_dir() {
#if defined(_WIN32)
    char path[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameA(nullptr, path, sizeof(path));
    if (n > 0 && n < sizeof(path)) {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) return p.parent_path();
    }
#elif defined(__linux__)
    char path[PATH_MAX] = {};
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n > 0) {
        path[n] = '\0';
        const std::filesystem::path p(path);
        if (p.has_parent_path()) return p.parent_path();
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

// The Sprites page edits one character's pack at a time: Samus (samus.mfs) or
// the SA-X enemy (sax.mfs, full-body packs only; without one the SA-X keeps
// its vanilla sprite, or with the cartridge Samus look is drawn as the
// cartridge Samus in SA-X colours).
constexpr int kTargetSamus = 0, kTargetSaX = 1, kTargetCount = 2;
int g_target = kTargetSamus;
const char* pack_name(int target = g_target) {
    return target == kTargetSaX ? "sax.mfs" : "samus.mfs";
}
std::filesystem::path pack_path(int target) { return exe_dir() / pack_name(target); }
std::filesystem::path pack_path() { return pack_path(g_target); }

// Identity of a file's contents for caching: existence, size and mtime. The
// Sprites page asks for pack/config/ROM state every frame; a stat is cheap
// where re-reading (and re-parsing) whole files is not.
struct FileStamp {
    std::filesystem::file_time_type mtime{};
    std::uintmax_t size = 0;
    bool exists = false;
    bool operator==(const FileStamp& o) const {
        return exists == o.exists && mtime == o.mtime && size == o.size;
    }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};

FileStamp file_stamp(const std::filesystem::path& path) {
    FileStamp stamp;
    std::error_code ec;
    stamp.mtime = std::filesystem::last_write_time(path, ec);
    if (ec) return stamp;
    stamp.size = std::filesystem::file_size(path, ec);
    if (ec) return FileStamp{};
    stamp.exists = true;
    return stamp;
}

// The SA-X's cartridge Samus look: config.ini [MetroidFusion]
// sax_cartridge_look (off by default), read by the game at boot.
constexpr const char* kSaxLookKey = "sax_cartridge_look";
std::filesystem::path config_path() { return exe_dir() / "config.ini"; }
// The look flag is asked for on UI frames; cache the parsed value against the
// config file's stamp so those calls are a stat, not a re-read. look_set
// re-primes the cache (a same-size edit can land within one mtime tick).
bool g_sax_look_cached_value = false;
FileStamp g_sax_look_cached_stamp{};
bool g_sax_look_cache_valid = false;
void prime_sax_look_cache(bool on) {
    g_sax_look_cached_value = on;
    g_sax_look_cached_stamp = file_stamp(config_path());
    g_sax_look_cache_valid = true;
}
bool sax_cartridge_look() {
    const FileStamp stamp = file_stamp(config_path());
    if (g_sax_look_cache_valid && stamp == g_sax_look_cached_stamp)
        return g_sax_look_cached_value;
    std::ifstream f(config_path());
    std::string line;
    bool in_section = false;
    auto trim = [](std::string s) {
        const auto a = s.find_first_not_of(" \t\r\n");
        const auto b = s.find_last_not_of(" \t\r\n");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    while (std::getline(f, line)) {
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            in_section = line == "[MetroidFusion]";
            continue;
        }
        const auto eq = line.find('=');
        if (in_section && eq != std::string::npos && trim(line.substr(0, eq)) == kSaxLookKey) {
            const bool on = trim(line.substr(eq + 1)) == "1";
            prime_sax_look_cache(on);
            return on;
        }
    }
    prime_sax_look_cache(false);
    return false;
}

std::filesystem::path find_resource(const char* relative) {
    std::error_code ec;
    std::filesystem::path p = exe_dir() / relative;
    if (std::filesystem::exists(p, ec)) return p;
    p = std::filesystem::current_path(ec) / relative;
    if (std::filesystem::exists(p, ec)) return p;
    return {};
}

bool load_layout(const std::filesystem::path& path, Layout& layout,
                 std::string& error) {
    std::ifstream f(path);
    if (!f) {
        error = "tools/samus/layout.tsv was not found";
        return false;
    }
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::istringstream in(line);
        std::string kind, address, count, name;
        if (!(in >> kind >> address >> count)) continue;
        std::getline(in, name);
        if (!name.empty() && name.front() == ' ') name.erase(0, 1);
        const unsigned long offset = std::strtoul(address.c_str(), nullptr, 16);
        const unsigned long n = std::strtoul(count.c_str(), nullptr, 10);
        if (kind == "graphics")
            layout.graphics.push_back({static_cast<std::uint32_t>(offset),
                                       static_cast<std::uint32_t>(n), name});
        else if (kind == "palettes")
            layout.palettes.push_back({static_cast<std::uint32_t>(offset),
                                       static_cast<std::uint32_t>(n), name});
    }
    if (layout.graphics.empty()) {
        error = "layout.tsv contains no graphics entries";
        return false;
    }
    return true;
}

std::uint32_t tile_count(const Layout& layout) {
    std::uint32_t n = 0;
    for (const auto& part : layout.graphics) n += part.count;
    return n;
}

int base_height(const Layout& layout) {
    const std::uint32_t cols = kBaseWidth / kTile;
    return static_cast<int>((tile_count(layout) + cols - 1) / cols) * kTile;
}

struct Bitmap {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgb;
};

bool read_image(const std::filesystem::path& path, Bitmap& out,
                std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        error = "could not open the sprite sheet";
        return false;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)),
                                   std::istreambuf_iterator<char>());
    const bool is_bmp = data.size() >= 2 && data[0] == 'B' && data[1] == 'M';
    const bool is_png = data.size() >= 8 && data[0] == 0x89 &&
                        data[1] == 'P' && data[2] == 'N' && data[3] == 'G';
    const bool is_jpeg = data.size() >= 2 && data[0] == 0xFF &&
                         data[1] == 0xD8;

    if (is_png || is_jpeg) {
        int width = 0;
        int height = 0;
        unsigned char* pixels = launcher_image_load_rgba(path.string().c_str(),
                                                         &width, &height);
        if (!pixels || width <= 0 || height <= 0 || width > 4096 ||
            height > 4096) {
            if (pixels) launcher_image_free(pixels);
            error = "could not read the sprite sheet image";
            return false;
        }
        out.width = width;
        out.height = height;
        out.rgb.resize(static_cast<std::size_t>(width) * height * 3u);
        for (int i = 0; i < width * height; ++i) {
            const std::uint8_t a = pixels[i * 4 + 3];
            out.rgb[i * 3 + 0] = a ? pixels[i * 4 + 0] : 0;
            out.rgb[i * 3 + 1] = a ? pixels[i * 4 + 1] : 0;
            out.rgb[i * 3 + 2] = a ? pixels[i * 4 + 2] : 0;
        }
        launcher_image_free(pixels);
        return true;
    }

    if (!is_bmp) {
        error = "the sprite sheet must be a BMP, PNG or JPEG image";
        return false;
    }
    if (data.size() < 54) {
        error = "the sprite sheet must be an uncompressed 24-bit BMP";
        return false;
    }
    auto u16 = [&](std::size_t at) {
        return static_cast<std::uint16_t>(data[at] | data[at + 1] << 8);
    };
    auto u32 = [&](std::size_t at) {
        return static_cast<std::uint32_t>(data[at] | data[at + 1] << 8 |
                                          data[at + 2] << 16 |
                                          data[at + 3] << 24);
    };
    const std::uint32_t start = u32(10);
    const std::uint32_t header = u32(14);
    const int width = static_cast<int>(u32(18));
    const int raw_height = static_cast<int>(u32(22));
    const int height = raw_height < 0 ? -raw_height : raw_height;
    const int planes = u16(26);
    const int depth = u16(28);
    const std::uint32_t compression = u32(30);
    const std::size_t stride = (static_cast<std::size_t>(width) * 3u + 3u) & ~3u;
    if (header < 40 || width <= 0 || height <= 0 || width > 4096 ||
        height > 4096 || planes != 1 || depth != 24 || compression != 0 ||
        start + stride * static_cast<std::size_t>(height) > data.size()) {
        error = "the sprite sheet must be an uncompressed 24-bit BMP";
        return false;
    }
    out.width = width;
    out.height = height;
    out.rgb.resize(static_cast<std::size_t>(width) * height * 3u);
    for (int y = 0; y < height; ++y) {
        const int source_y = raw_height > 0 ? height - 1 - y : y;
        const std::size_t source = start + static_cast<std::size_t>(source_y) * stride;
        const std::size_t target = static_cast<std::size_t>(y) * width * 3u;
        for (int x = 0; x < width; ++x) {
            out.rgb[target + x * 3 + 0] = data[source + x * 3 + 2];
            out.rgb[target + x * 3 + 1] = data[source + x * 3 + 1];
            out.rgb[target + x * 3 + 2] = data[source + x * 3 + 0];
        }
    }
    return true;
}

int detect_scale(const Bitmap& bmp, const Layout& layout, std::string& error) {
    for (int scale = 1; scale <= 4; ++scale) {
        if (bmp.width == kBaseWidth * scale &&
            bmp.height == base_height(layout) * scale)
            return scale;
    }
    char message[192];
    std::snprintf(message, sizeof(message),
                  "sheet is %dx%d; expected a 1x-4x atlas of %dx%d, %dx%d, "
                  "%dx%d, or %dx%d",
                  bmp.width, bmp.height, kBaseWidth, base_height(layout),
                  kBaseWidth * 2, base_height(layout) * 2, kBaseWidth * 3,
                  base_height(layout) * 3, kBaseWidth * 4,
                  base_height(layout) * 4);
    error = message;
    return 0;
}

bool parse_hex_color(const std::string& text, std::uint8_t& r,
                     std::uint8_t& g, std::uint8_t& b) {
    std::string s = text;
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6) return false;
    char* end = nullptr;
    const unsigned long value = std::strtoul(s.c_str(), &end, 16);
    if (end == s.c_str() || *end != '\0' || value > 0xFFFFFFul) return false;
    r = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    g = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    b = static_cast<std::uint8_t>(value & 0xFF);
    return true;
}

bool load_palettes(const std::filesystem::path& path, const Layout& layout,
                   std::map<std::uint32_t, std::array<std::uint8_t, 32>>& out,
                   std::string& error) {
    std::ifstream f(path);
    if (!f) {
        error = "could not open the palette file";
        return false;
    }
    std::map<std::uint32_t, bool> valid;
    for (const auto& part : layout.palettes)
        for (std::uint32_t bank = 0; bank < part.count; ++bank)
            valid[part.offset + 32u * bank] = true;

    std::string line;
    std::size_t number = 0;
    while (std::getline(f, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        std::istringstream in(line);
        std::string offset_text;
        if (!(in >> offset_text)) continue;
        char* end = nullptr;
        const unsigned long offset = std::strtoul(offset_text.c_str(), &end, 16);
        if (end == offset_text.c_str() || *end != '\0' || !valid[offset]) {
            error = "invalid palette row " + std::to_string(number);
            return false;
        }
        std::array<std::uint8_t, 32> payload{};
        for (int i = 0; i < 16; ++i) {
            std::string color;
            if (!(in >> color)) {
                error = "palette row " + std::to_string(number) +
                        " needs 16 colours";
                return false;
            }
            std::uint8_t r = 0, g = 0, b = 0;
            if (!parse_hex_color(color, r, g, b)) {
                error = "invalid colour on palette row " +
                        std::to_string(number);
                return false;
            }
            const std::uint16_t word = static_cast<std::uint16_t>(
                (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
            payload[i * 2] = static_cast<std::uint8_t>(word & 0xFF);
            payload[i * 2 + 1] = static_cast<std::uint8_t>(word >> 8);
        }
        out[offset] = payload;
    }
    return true;
}

bool write_pack(const Layout& layout, const Bitmap& bmp, int scale,
                const std::map<std::uint32_t, std::array<std::uint8_t, 32>>&
                    palettes,
                const std::filesystem::path& output, std::string& error) {
    std::map<std::uint32_t, std::vector<std::uint8_t>> records;
    const int tile_px = kTile * scale;
    std::uint32_t tile_number = 0;
    for (const auto& part : layout.graphics) {
        for (std::uint32_t number = 0; number < part.count; ++number) {
            const int origin_x = static_cast<int>(tile_number % 64u) * tile_px;
            const int origin_y = static_cast<int>(tile_number / 64u) * tile_px;
            ++tile_number;

            bool all_magenta = true;
            for (int y = 0; y < tile_px && all_magenta; ++y) {
                for (int x = 0; x < tile_px; ++x) {
                    const std::size_t at =
                        (static_cast<std::size_t>(origin_y + y) * bmp.width +
                         origin_x + x) * 3u;
                    if (bmp.rgb[at] != kMagenta[0] ||
                        bmp.rgb[at + 1] != kMagenta[1] ||
                        bmp.rgb[at + 2] != kMagenta[2]) {
                        all_magenta = false;
                        break;
                    }
                }
            }
            if (all_magenta) continue;

            std::vector<std::uint8_t> pixels(
                static_cast<std::size_t>(tile_px) * tile_px);
            for (int y = 0; y < tile_px; ++y) {
                for (int x = 0; x < tile_px; ++x) {
                    const std::size_t at =
                        (static_cast<std::size_t>(origin_y + y) * bmp.width +
                         origin_x + x) * 3u;
                    const std::uint8_t r = bmp.rgb[at];
                    const std::uint8_t g = bmp.rgb[at + 1];
                    const std::uint8_t b = bmp.rgb[at + 2];
                    if (r == kMagenta[0] && g == kMagenta[1] &&
                        b == kMagenta[2]) {
                        pixels[static_cast<std::size_t>(y) * tile_px + x] = 0;
                        continue;
                    }
                    if (r != g || g != b || (r % 17) != 0) {
                        char message[192];
                        std::snprintf(message, sizeof(message),
                                      "%s tile %u must use grayscale indices "
                                      "(0-15 * 17) or magenta for transparency",
                                      part.name.c_str(),
                                      static_cast<unsigned>(number));
                        error = message;
                        return false;
                    }
                    pixels[static_cast<std::size_t>(y) * tile_px + x] = r / 17;
                }
            }
            std::vector<std::uint8_t> payload(
                static_cast<std::size_t>(tile_px) * tile_px / 2u);
            for (std::size_t i = 0; i < pixels.size(); i += 2)
                payload[i / 2] = static_cast<std::uint8_t>(
                    pixels[i] | (pixels[i + 1] << 4));
            records[part.offset + 32u * number] = std::move(payload);
        }
    }
    for (const auto& palette : palettes) {
        std::vector<std::uint8_t> payload(palette.second.begin(),
                                          palette.second.end());
        records[0x80000000u | palette.first] = std::move(payload);
    }
    if (records.empty()) {
        error = "the sheet contains no edited tiles or palettes";
        return false;
    }

    std::size_t bytes = scale == 1 ? 4u : 8u;
    for (const auto& record : records) bytes += 4u + record.second.size();
    if (bytes > kMaxPackBytes) {
        error = "the compiled pack would exceed the 4 MiB limit";
        return false;
    }

    std::ofstream f(output, std::ios::binary | std::ios::trunc);
    if (!f) {
        error = "could not write samus.mfs";
        return false;
    }
    if (scale == 1) {
        f.write("MFS1", 4);
    } else {
        const std::uint8_t header[8] = {'M', 'F', 'S', '2',
                                        static_cast<std::uint8_t>(scale),
                                        0, 0, 0};
        f.write(reinterpret_cast<const char*>(header), sizeof(header));
    }
    for (const auto& record : records) {
        const std::uint8_t key[4] = {
            static_cast<std::uint8_t>(record.first),
            static_cast<std::uint8_t>(record.first >> 8),
            static_cast<std::uint8_t>(record.first >> 16),
            static_cast<std::uint8_t>(record.first >> 24)};
        f.write(reinterpret_cast<const char*>(key), sizeof(key));
        f.write(reinterpret_cast<const char*>(record.second.data()),
                static_cast<std::streamsize>(record.second.size()));
    }
    return static_cast<bool>(f);
}

void backup_existing_pack() {
    std::error_code ec;
    const auto path = pack_path();
    if (!std::filesystem::exists(path, ec)) return;
    std::filesystem::copy_file(path, path.string() + ".bak",
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
}

// Defined with the pack cache below. Every write path here calls it after
// replacing the pack: a same-size rewrite through a temp file can land on
// the same mtime tick, which would otherwise leave the cache stale.
void invalidate_pack_cache(int target);

bool install_pack_file(const std::filesystem::path& source,
                       std::string& error) {
    std::error_code ec;
    if (!std::filesystem::exists(source, ec)) {
        error = "the selected pack does not exist";
        return false;
    }
    const auto size = std::filesystem::file_size(source, ec);
    if (ec || size < 4 || size > kMaxPackBytes) {
        error = "the selected pack is empty or larger than 4 MiB";
        return false;
    }
    // Validate with the game's own loader before installing: a pack that
    // only has the right magic would otherwise install "successfully" and
    // then be silently ignored at boot.
    std::ifstream in(source, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    if (bytes.size() != size) {
        error = "could not read the selected pack";
        return false;
    }
    MfSkinPack pack;
    if (!pack.load(bytes) || pack.empty()) {
        error = "the selected file is not a valid MFS1/MFS2/MFS3/MFS4 pack";
        return false;
    }
    if (g_target == kTargetSaX && !pack.has_frames()) {
        // The SA-X has no tile layer to recolour: only full-body art applies
        // (its colours are edited on this page).
        error = "the SA-X needs a full-body (MFS3/MFS4) pack";
        return false;
    }
    {
        // Browsing to the already-installed pack must not copy it onto
        // itself (that can truncate it on some platforms).
        std::error_code eq_ec;
        if (std::filesystem::exists(pack_path(), eq_ec) &&
            std::filesystem::equivalent(source, pack_path(), eq_ec))
            return true;
    }
    backup_existing_pack();
    std::filesystem::copy_file(source, pack_path(),
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        error = std::string("could not write ") + pack_name() + " next to the EXE";
        return false;
    }
    invalidate_pack_cache(g_target);
    return true;
}

bool write_bmp_rgb(const std::filesystem::path& path, int width, int height,
                   const std::vector<std::uint8_t>& rgb, std::string& error) {
    const std::size_t image_bytes =
        static_cast<std::size_t>(width) * height * 3u;
    if (rgb.size() != image_bytes) {
        error = "internal error: bad atlas image size";
        return false;
    }
    std::ofstream bmp(path, std::ios::binary | std::ios::trunc);
    if (!bmp) {
        error = "could not write samus.bmp";
        return false;
    }
    auto u16 = [&](std::uint16_t value) {
        bmp.put(static_cast<char>(value & 0xFF));
        bmp.put(static_cast<char>(value >> 8));
    };
    auto u32 = [&](std::uint32_t value) {
        for (int i = 0; i < 4; ++i)
            bmp.put(static_cast<char>((value >> (i * 8)) & 0xFF));
    };
    bmp.put('B'); bmp.put('M');
    u32(static_cast<std::uint32_t>(54 + image_bytes));
    u16(0); u16(0); u32(54);
    u32(40); u32(static_cast<std::uint32_t>(width));
    u32(static_cast<std::uint32_t>(height));
    u16(1); u16(24); u32(0); u32(static_cast<std::uint32_t>(image_bytes));
    u32(2835); u32(2835); u32(0); u32(0);
    // Positive-height BMP rows are stored bottom-up.
    for (int y = height - 1; y >= 0; --y)
        for (int x = 0; x < width; ++x) {
            const std::size_t at =
                (static_cast<std::size_t>(y) * width + x) * 3u;
            bmp.put(static_cast<char>(rgb[at + 2]));
            bmp.put(static_cast<char>(rgb[at + 1]));
            bmp.put(static_cast<char>(rgb[at + 0]));
        }
    bmp.close();
    if (!bmp) {
        error = "could not write samus.bmp";
        return false;
    }
    return true;
}

void write_palette_row(std::ostream& out, std::uint32_t offset,
                       const char* const* colors) {
    out << std::hex << offset << std::dec << " ";
    for (int i = 0; i < 16; ++i)
        out << colors[i] << (i == 15 ? "\n" : " ");
}

bool write_palette_template(const std::filesystem::path& directory,
                            const Layout& layout, std::string& error) {
    std::ofstream pal(directory / "palettes.txt", std::ios::trunc);
    if (!pal) {
        error = "could not write palettes.txt";
        return false;
    }
    pal << "# Editable Samus palette banks. Index 0 is transparent for OBJ art.\n";
    pal << "# The Fusion, Varia, Gravity and SA-X suit banks are prefilled with\n";
    pal << "# the cartridge colours. See samus_sprites/samus_palettes.txt for\n";
    pal << "# the reference swatches and effect colours.\n";
    for (const auto& part : layout.palettes) {
        for (std::uint32_t bank = 0; bank < part.count; ++bank) {
            const std::uint32_t offset = part.offset + 32u * bank;
            pal << "# " << part.name << ", bank " << bank << "\n";
            if (offset == 0x28dd7c)
                write_palette_row(pal, offset, kFusionPalette);
            else if (offset == 0x28dd9c)
                write_palette_row(pal, offset, kVariaPalette);
            else if (offset == 0x28ddbc)
                write_palette_row(pal, offset, kGravityPalette);
            else if (offset == 0x28dddc)
                write_palette_row(pal, offset, kSaXPalette);
            else {
                pal << "# " << std::hex << offset << std::dec << " ";
                for (int i = 0; i < 16; ++i)
                    pal << "000000" << (i == 15 ? "\n" : " ");
            }
        }
    }
    pal.close();
    if (!pal) {
        error = "could not write palettes.txt";
        return false;
    }
    return true;
}

bool write_tiles_guide(const std::filesystem::path& directory,
                       const Layout& layout, int scale, std::string& error) {
    std::ofstream guide(directory / "tiles.txt", std::ios::trunc);
    if (!guide) {
        error = "could not write tiles.txt";
        return false;
    }
    const int tile_px = kTile * scale;
    guide << "# Scale: " << scale << "x (" << tile_px
          << "x" << tile_px << " pixels per tile). Rows wrap at x="
          << kBaseWidth * scale << ".\n";
    guide << "# First pixel (x, y), tile count, part.\n";
    std::uint32_t tile_number = 0;
    for (const auto& part : layout.graphics) {
        const int x = static_cast<int>(tile_number % 64u) * tile_px;
        const int y = static_cast<int>(tile_number / 64u) * tile_px;
        guide << x << " " << y << " " << part.count << " " << part.name
              << "\n";
        tile_number += part.count;
    }
    guide.close();
    if (!guide) {
        error = "could not write tiles.txt";
        return false;
    }
    return true;
}

bool make_atlas(const std::filesystem::path& directory, int scale,
                const std::filesystem::path& rom, std::string& error) {
    Layout layout;
    const auto layout_path = find_resource("tools/samus/layout.tsv");
    if (layout_path.empty() || !load_layout(layout_path, layout, error))
        return false;

    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        error = "could not create the template folder";
        return false;
    }

    const int width = kBaseWidth * scale;
    const int height = base_height(layout) * scale;
    std::vector<std::uint8_t> rgb(
        static_cast<std::size_t>(width) * height * 3u);
    for (std::size_t i = 0; i < rgb.size(); i += 3) {
        rgb[i + 0] = kMagenta[0];
        rgb[i + 1] = kMagenta[1];
        rgb[i + 2] = kMagenta[2];
    }

    if (!rom.empty()) {
        std::ifstream f(rom, std::ios::binary | std::ios::ate);
        if (!f) {
            error = "could not open the selected ROM";
            return false;
        }
        const auto size = f.tellg();
        if (size <= 0) {
            error = "the selected ROM is empty";
            return false;
        }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(bytes.data()), size)) {
            error = "could not read the selected ROM";
            return false;
        }
        std::uint32_t tile_number = 0;
        for (const auto& part : layout.graphics) {
            if (static_cast<std::size_t>(part.offset) +
                    static_cast<std::size_t>(part.count) * 32u >
                bytes.size()) {
                error = "the selected ROM does not match this game layout";
                return false;
            }
            for (std::uint32_t number = 0; number < part.count; ++number) {
                const int origin_x =
                    static_cast<int>(tile_number % 64u) * kTile * scale;
                const int origin_y =
                    static_cast<int>(tile_number / 64u) * kTile * scale;
                ++tile_number;
                for (int y = 0; y < kTile; ++y) {
                    for (int x = 0; x < kTile; ++x) {
                        const std::uint8_t byte =
                            bytes[part.offset + number * 32u + y * 4u + x / 2u];
                        const std::uint8_t index =
                            (x & 1) ? (byte >> 4) : (byte & 0x0F);
                        if (!index) continue;
                        const std::uint8_t value =
                            static_cast<std::uint8_t>(index * 17u);
                        for (int sy = 0; sy < scale; ++sy) {
                            for (int sx = 0; sx < scale; ++sx) {
                                const std::size_t at =
                                    (static_cast<std::size_t>(
                                         origin_y + y * scale + sy) *
                                         width +
                                     origin_x + x * scale + sx) *
                                    3u;
                                rgb[at + 0] = value;
                                rgb[at + 1] = value;
                                rgb[at + 2] = value;
                            }
                        }
                    }
                }
            }
        }
    }

    if (!write_bmp_rgb(directory / "samus.bmp", width, height, rgb, error))
        return false;
    if (!write_palette_template(directory, layout, error)) return false;
    return write_tiles_guide(directory, layout, scale, error);
}

bool make_template(const std::filesystem::path& directory, std::string& error) {
    return make_atlas(directory, 2, {}, error);
}

bool make_rom_template(const std::filesystem::path& rom,
                       const std::filesystem::path& directory,
                       std::string& error) {
    if (rom.empty()) {
        error = "choose a ROM on the dashboard first";
        return false;
    }
    return make_atlas(directory, 2, rom, error);
}

struct SplitPack;
bool read_file(const std::filesystem::path& path, std::string& out);
bool split_pack(const std::string& b, SplitPack& out);

// Defined with the pack cache below; the modal asks for the status line
// every frame, so it must not re-read the pack from disk to answer.
int pack_status(char* out, size_t cap, int target);

int status_cb(void*, char* out, size_t cap) {
    return pack_status(out, cap, g_target);
}

int install_cb(void*, const char* path) {
    if (!path || !path[0]) return 0;
    std::string error;
    return install_pack_file(path, error) ? 1 : 0;
}

void clear_cb(void*) {
    backup_existing_pack();
    std::error_code ec;
    std::filesystem::remove(pack_path(), ec);
    invalidate_pack_cache(g_target);
}

int build_cb(void*, const char* sheet, const char* palettes, char* out,
             size_t cap) {
    std::string error;
    if (g_target != kTargetSamus) {
        std::snprintf(out, cap, "Sheets build Samus tile packs. Install a full-body pack "
                                "for the SA-X instead.");
        return 0;
    }
    if (!sheet || !sheet[0]) {
        std::snprintf(out, cap, "Choose a tile atlas image (BMP/PNG/JPEG) first.");
        return 0;
    }
    Layout layout;
    const auto layout_path = find_resource("tools/samus/layout.tsv");
    if (layout_path.empty() || !load_layout(layout_path, layout, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    Bitmap bmp;
    if (!read_image(sheet, bmp, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    const int scale = detect_scale(bmp, layout, error);
    if (!scale) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    std::map<std::uint32_t, std::array<std::uint8_t, 32>> palette_records;
    if (palettes && palettes[0] &&
        !load_palettes(palettes, layout, palette_records, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    if (palette_records.empty()) {
        std::snprintf(out, cap,
                      "Choose a palettes.txt file so the suit banks are applied.");
        return 0;
    }
    const auto temp = pack_path().string() + ".tmp";
    if (!write_pack(layout, bmp, scale, palette_records, temp, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    {
        // Same guard as palette saves: never replace a working pack with
        // one the game would reject at boot.
        std::ifstream in(temp, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
        MfSkinPack check;
        if (!check.load(bytes) || check.empty()) {
            std::error_code ec;
            std::filesystem::remove(temp, ec);
            std::snprintf(out, cap,
                          "The compiled pack did not validate, so samus.mfs "
                          "was left as it was.");
            return 0;
        }
    }
    backup_existing_pack();
    std::error_code ec;
    std::filesystem::rename(temp, pack_path(), ec);
    if (ec) {
        std::filesystem::remove(pack_path(), ec);
        ec.clear();
        std::filesystem::rename(temp, pack_path(), ec);
    }
    if (ec) {
        std::snprintf(out, cap, "Could not replace samus.mfs.");
        return 0;
    }
    invalidate_pack_cache(kTargetSamus);
    std::snprintf(out, cap, "Built samus.mfs (%dx, %zu palette banks).", scale,
                  palette_records.size());
    return 1;
}

int template_cb(void*, const char* directory, char* out, size_t cap) {
    if (!directory || !directory[0]) {
        std::snprintf(out, cap, "Choose a folder for the template.");
        return 0;
    }
    std::string error;
    if (!make_template(directory, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    std::snprintf(out, cap,
                  "Created samus.bmp (2x), palettes.txt and tiles.txt. The "
                  "Fusion, Varia, Gravity and SA-X suit banks are prefilled.");
    return 1;
}

int rom_template_cb(void*, const char* rom, const char* directory, char* out,
                    size_t cap) {
    if (!directory || !directory[0]) {
        std::snprintf(out, cap, "Choose a folder for the atlas.");
        return 0;
    }
    std::string error;
    if (!make_rom_template(rom ? rom : "", directory, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    std::snprintf(out, cap,
                  "Created samus.bmp (2x) from the cartridge graphics, plus "
                  "palettes.txt and tiles.txt. Recolour the tiles you want to "
                  "change, then Build samus.mfs.");
    return 1;
}

// ---- suit palette editor ---------------------------------------------------
// The four suit banks (palette row 0). Saved colours become palette records in
// samus.mfs next to whatever tiles the pack already has, so they reach online
// partners with the rest of the skin.
constexpr std::uint32_t kSuitBanks[4] = {0x28dd7c, 0x28dd9c, 0x28ddbc, 0x28dddc};
constexpr const char* kSuitNames[4] = {"Fusion Suit", "Varia Suit", "Gravity Suit", "SA-X"};
constexpr const char* const* kSuitDefaults[4] = {kFusionPalette, kVariaPalette,
                                                 kGravityPalette, kSaXPalette};

bool read_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto size = f.tellg();
    if (size < 0 || size > static_cast<std::streamoff>(kMaxPackBytes)) return false;
    out.assign(static_cast<std::size_t>(size), '\0');
    f.seekg(0);
    return static_cast<bool>(f.read(out.data(), size));
}

std::uint16_t rd16(const std::string& b, std::size_t at) {
    return static_cast<std::uint16_t>(static_cast<std::uint8_t>(b[at]) |
                                      (static_cast<std::uint8_t>(b[at + 1]) << 8));
}
std::uint32_t rd32(const std::string& b, std::size_t at) {
    return rd16(b, at) | (static_cast<std::uint32_t>(rd16(b, at + 2)) << 16);
}

// A pack split into everything before its tile/palette records (header, plus
// MFS3/MFS4 sprites and frame bindings, kept byte for byte) and the records.
struct SplitPack {
    std::string head;
    bool has_frames = false;
    std::map<std::uint32_t, std::string> records;
};

bool split_pack(const std::string& b, SplitPack& out) {
    if (b.size() < 4) return false;
    unsigned scale = 1;
    std::size_t pos = 0;
    const std::string magic = b.substr(0, 4);
    if (magic == "MFS1") {
        pos = 4;
    } else if (magic == "MFS2" || magic == "MFS3" || magic == "MFS4") {
        if (b.size() < 8) return false;
        scale = static_cast<std::uint8_t>(b[4]);
        if (scale < 1 || scale > 4) return false;
        pos = 8;
        if (magic == "MFS3" || magic == "MFS4") {
            const unsigned sprites = rd16(b, 6);
            for (unsigned i = 0; i < sprites; ++i) {
                if (b.size() - pos < 4) return false;
                const std::size_t w = rd16(b, pos), h = rd16(b, pos + 2);
                pos += 4 + (w + 1) / 2 * h;
                if (pos > b.size()) return false;
            }
            if (b.size() - pos < 4) return false;
            const std::uint32_t bindings = rd32(b, pos);
            pos += 4 + static_cast<std::size_t>(bindings) * (magic == "MFS4" ? 20u : 12u);
            if (pos > b.size()) return false;
            out.has_frames = sprites > 0 || bindings > 0;
        }
    } else {
        return false;
    }
    out.head = b.substr(0, pos);
    const std::size_t tile_bytes = 32u * scale * scale;
    while (pos < b.size()) {
        if (b.size() - pos < 4) return false;
        const std::uint32_t key = rd32(b, pos);
        pos += 4;
        const std::size_t n = (key & 0x80000000u) ? 32u : tile_bytes;
        if (b.size() - pos < n) return false;
        out.records[key] = b.substr(pos, n);
        pos += n;
    }
    return true;
}

// The installed pack, parsed once per on-disk version. The Sprites page
// asks which pack is installed (and whether it has frames / colours-only
// records) on every frame; without this each ask re-read the whole pack
// (up to 4 MiB) and re-split every record. Keyed by the file's stamp, so
// installs, builds and palette saves are picked up automatically.
struct PackState {
    bool checked = false;
    bool exists = false;
    bool valid = false;
    bool colours_only = false;
    FileStamp stamp{};
    MfSkinPack pack;
    SplitPack split;
    bool split_ok = false;
};

PackState g_pack_states[kTargetCount];
// Bumped on every pack write path so pose previews (keyed by file stamps,
// which can collide on a same-tick rewrite) never serve stale art.
int g_pack_epoch = 0;

void invalidate_pack_cache(int target) {
    if (target < 0 || target >= kTargetCount) return;
    g_pack_states[target].checked = false;
    ++g_pack_epoch;
}

const PackState& refreshed_pack_state(int target) {
    PackState& state = g_pack_states[target];
    const auto path = pack_path(target);
    const FileStamp stamp = file_stamp(path);
    if (state.checked && state.exists == stamp.exists &&
        (!stamp.exists || stamp == state.stamp))
        return state;
    state = PackState{};
    state.checked = true;
    state.exists = stamp.exists;
    state.stamp = stamp;
    if (!stamp.exists) return state;
    std::string bytes;
    if (!read_file(path, bytes)) return state;
    state.valid = state.pack.load(bytes) && !state.pack.empty();
    state.split_ok = split_pack(bytes, state.split);
    if (state.split_ok && !state.split.has_frames &&
        !state.split.records.empty()) {
        state.colours_only = true;
        for (const auto& r : state.split.records)
            if (!(r.first & 0x80000000u)) state.colours_only = false;
    }
    return state;
}

int pack_status(char* out, size_t cap, int target) {
    if (!out || cap == 0) return 0;
    const char* name = pack_name(target);
    const PackState& state = refreshed_pack_state(target);
    if (!state.exists) {
        if (target == kTargetSaX)
            std::snprintf(out, cap, sax_cartridge_look() ? "Cartridge Samus in SA-X colours (no %s)"
                                                         : "Vanilla SA-X sprite (no %s)", name);
        else
            std::snprintf(out, cap, "Cartridge sprites (no %s)", name);
        return 0;
    }
    if (!state.valid) {
        std::snprintf(out, cap, "%s could not be read (using the cartridge sprites)", name);
        return 0;
    }
    if (state.colours_only) {
        std::snprintf(out, cap, "%s · suit colours only", name);
        return 1;
    }
    std::snprintf(out, cap, "%s · %s · %dx · %.0f KB", name,
                  state.pack.has_frames() ? "full-body" : "tile atlas",
                  state.pack.scale(),
                  static_cast<double>(state.stamp.size) / 1024.0);
    return 1;
}

void default_bank(int bank, std::uint16_t out[16]) {
    for (int i = 0; i < 16; ++i) {
        std::uint8_t r = 0, g = 0, bl = 0;
        parse_hex_color(kSuitDefaults[bank][i], r, g, bl);
        out[i] = static_cast<std::uint16_t>((r >> 3) | ((g >> 3) << 5) | ((bl >> 3) << 10));
    }
}

const MfSkinPack& load_pack(int target);

// The suit banks the page edits: Samus's four, or the SA-X's own one (the
// Samus-layout SA-X bank its full-body art or cartridge Samus look is drawn
// in). The vanilla SA-X sprite has no suit bank to edit.
int bank_count() {
    if (g_target != kTargetSaX) return 4;
    return sax_cartridge_look() || load_pack(kTargetSaX).has_frames() ? 1 : 0;
}
int suit_of(int bank) {
    if (bank < 0 || bank >= bank_count()) return -1;
    return g_target == kTargetSaX ? 3 : bank;
}

const char* palette_name_cb(void*, int bank) {
    const int suit = suit_of(bank);
    return suit >= 0 ? kSuitNames[suit] : nullptr;
}

int palette_default_cb(void*, int bank, std::uint16_t out[16]) {
    if (suit_of(bank) < 0 || !out) return 0;
    default_bank(suit_of(bank), out);
    return 1;
}

int palette_get_cb(void*, int page_bank, std::uint16_t out[16]) {
    const int bank = suit_of(page_bank);
    if (bank < 0 || !out) return 0;
    default_bank(bank, out);
    const PackState& state = refreshed_pack_state(g_target);
    if (state.split_ok) {
        const auto it = state.split.records.find(0x80000000u | kSuitBanks[bank]);
        if (it != state.split.records.end())
            for (int i = 0; i < 16; ++i) out[i] = rd16(it->second, i * 2u) & 0x7fff;
    }
    return 1;
}

int palette_save_cb(void*, const std::uint16_t* banks, char* status, size_t cap) {
    auto say = [&](const char* text) {
        if (status && cap) std::snprintf(status, cap, "%s", text);
    };
    if (!banks) return 0;
    std::error_code ec;
    const auto path = pack_path();
    const std::string name = pack_name();
    SplitPack pack;
    std::string bytes;
    if (std::filesystem::exists(path, ec)) {
        if (!read_file(path, bytes) || !split_pack(bytes, pack)) {
            say((name + " could not be read, so the colours were not saved.").c_str());
            return 0;
        }
    } else {
        pack.head = "MFS1";
    }
    // Colours that match the cartridge need no record.
    for (int page_bank = 0; page_bank < bank_count(); ++page_bank) {
        const int bank = suit_of(page_bank);
        std::uint16_t def[16];
        default_bank(bank, def);
        const std::uint32_t key = 0x80000000u | kSuitBanks[bank];
        bool same = true;
        std::string payload(32, '\0');
        for (int i = 0; i < 16; ++i) {
            const std::uint16_t w = banks[page_bank * 16 + i] & 0x7fff;
            if (i && w != def[i]) same = false;   // index 0 is transparent
            payload[i * 2] = static_cast<char>(w & 0xff);
            payload[i * 2 + 1] = static_cast<char>(w >> 8);
        }
        if (same) pack.records.erase(key);
        else pack.records[key] = payload;
    }
    if (pack.records.empty() && !pack.has_frames) {
        // Nothing left to override: back to the cartridge sprites.
        if (std::filesystem::exists(path, ec)) {
            backup_existing_pack();
            std::filesystem::remove(path, ec);
        }
        invalidate_pack_cache(g_target);
        say("Saved. All suits use the cartridge colours.");
        return 1;
    }
    std::string out = pack.head;
    for (const auto& r : pack.records) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((r.first >> (8 * i)) & 0xff));
        out += r.second;
    }
    if (out.size() > kMaxPackBytes) {
        say("The pack would exceed the 4 MiB limit.");
        return 0;
    }
    const auto temp = path.string() + ".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(out.data(), static_cast<std::streamsize>(out.size()))) {
            say(("Could not write " + name + ".").c_str());
            return 0;
        }
    }
    // Make sure the result loads before it replaces anything.
    MfSkinPack check;
    if (!check.load(out)) {
        std::filesystem::remove(temp, ec);
        say(("The updated pack did not validate, so " + name + " was left as it was.").c_str());
        return 0;
    }
    backup_existing_pack();
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(temp, path, ec);
    }
    if (ec) {
        say(("Could not replace " + name + ".").c_str());
        return 0;
    }
    invalidate_pack_cache(g_target);
    say(("Saved to " + name + ". The colours apply on the next PLAY.").c_str());
    return 1;
}

// Preview poses, as Samus's graphics state holds them for the frame (ROM
// offsets for the USA layout every supported ROM shares). body_gfx/legs_gfx
// are the gSamusGraphicsInfo body and legs pointers full-body (MFS4) packs
// key their frames on.
struct PosePart { std::uint32_t offset; std::uint16_t bytes; std::uint16_t tile; };
struct Pose {
    const char* name;
    std::uint32_t body_oam;
    std::uint32_t arm_oam;
    std::uint16_t placement;   // 0x1000 arm behind the body, 0x2000 in front
    std::uint32_t body_gfx;
    std::uint32_t legs_gfx;
    PosePart parts[6];
};
constexpr int kPoseCount = 3;
constexpr Pose kPoses[kPoseCount] = {
    // standing facing the screen, arms at the sides (save station / loading)
    {"Facing forward", 0x2cac42, 0x28998e, 0x0000, 0x2c6cd6, 0x28998e,
     {{0x2c6cd6, 288, 0}, {0x2c6df6, 192, 32}, {0, 0, 20},
      {0, 0, 52}, {0x2e0810, 192, 64}, {0x2e0bd0, 192, 96}}},
    {"Facing right", 0x2bccc6, 0x28a0ac, 0x2003, 0x2b9b9c, 0x2b783c,
     {{0x2b9b9c, 96, 0}, {0x2b9bfc, 64, 32}, {0x2b783c, 160, 20},
      {0x2b78dc, 96, 52}, {0x2e0090, 192, 64}, {0x2e0450, 192, 96}}},
    // curled up, first frame of the idle roll
    {"Morph Ball", 0x2cabe8, 0, 0x0000, 0x2c6b92, 0x28998e,
     {{0x2c6b92, 96, 0}, {0x2c6bf2, 64, 32}}},
};

// SA-X preview frames, keyed as gSaXData holds them (ROM offsets of the OAM
// list and the top gfx): standing facing left and right, and the Morph Ball.
struct SaxPose { const char* name; std::uint32_t oam, gfx; };
constexpr SaxPose kSaxPoses[kPoseCount] = {
    {"Facing left", 0x29a718, 0x294552},
    {"Facing right", 0x29a776, 0x294fba},
    {"Morph Ball", 0x29ab36, 0x29868c},
};

const char* pose_name_cb(void*, int pose) {
    if (pose < 0 || pose >= kPoseCount) return nullptr;
    return g_target == kTargetSaX ? kSaxPoses[pose].name : kPoses[pose].name;
}

const std::string& cached_rom(const char* rom_path) {
    static std::string rom_cache_path;
    static FileStamp rom_stamp;
    static std::string rom;
    const FileStamp stamp = file_stamp(rom_path);
    if (rom_cache_path != rom_path || stamp != rom_stamp) {
        rom.clear();
        rom_cache_path = rom_path;
        rom_stamp = stamp;
        std::ifstream f(rom_path, std::ios::binary | std::ios::ate);
        const std::streamoff size = f ? static_cast<std::streamoff>(f.tellg()) : -1;
        if (size > 0 && size <= 32 * 1024 * 1024) {
            rom.assign(static_cast<std::size_t>(size), '\0');
            f.seekg(0);
            if (!f.read(rom.data(), size)) rom.clear();
        }
    }
    return rom;
}

// A preview picture: palette indices at k pixels per GBA pixel, anchored at
// (kAnchorX, kAnchorY) GBA pixels.
struct PoseCanvas {
    static constexpr int kW1 = 96, kH1 = 96, kAnchorX = 48, kAnchorY = 80;
    int k, W, H;
    std::vector<std::uint8_t> px;
    explicit PoseCanvas(int scale)
        : k(scale), W(kW1 * scale), H(kH1 * scale),
          px(static_cast<std::size_t>(W) * H, 0) {}
    void plot(int x, int y, unsigned c) {   // one GBA pixel, k x k
        for (int yy = 0; yy < k; ++yy)
            for (int xx = 0; xx < k; ++xx) {
                const int qx = x * k + xx, qy = y * k + yy;
                if (qx >= 0 && qx < W && qy >= 0 && qy < H)
                    px[static_cast<std::size_t>(qy) * W + qx] = static_cast<std::uint8_t>(c);
            }
    }
    // A ROM OAM list over `vram` (2D mapping).
    void draw_oam(const std::string& rom, std::uint32_t oam, const std::uint8_t* vram,
                  std::size_t vram_size) {
        static const int ow[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
        static const int oh[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
        if (oam + 2 > rom.size()) return;
        const unsigned count = static_cast<std::uint8_t>(rom[oam]);
        if (count > 32 || oam + 2 + count * 6u > rom.size()) return;
        // Lower OAM entries are in front, so draw from the last one.
        for (unsigned i = count; i > 0; --i) {
            const std::size_t e = oam + 2 + (i - 1) * 6u;
            const unsigned a0 = rd16(rom, e), a1 = rd16(rom, e + 2), a2 = rd16(rom, e + 4);
            const unsigned shape = a0 >> 14;
            if (shape == 3 || (a0 & 0x2000)) continue;   // 4bpp only
            const int w = ow[shape][a1 >> 14], h = oh[shape][a1 >> 14];
            int dx = a1 & 511; if (dx >= 256) dx -= 512;
            int dy = a0 & 255; if (dy >= 128) dy -= 256;
            const bool fx = a1 & 0x1000, fy = a1 & 0x2000;
            const unsigned first = a2 & 0x3ff;
            for (int y = 0; y < h; ++y) {
                const int sy = fy ? h - 1 - y : y;
                for (int x = 0; x < w; ++x) {
                    const int sx = fx ? w - 1 - x : x;
                    const unsigned tile = first + (sy / 8) * 32 + sx / 8;   // 2D mapping
                    const std::size_t at = tile * 32u + (sy & 7) * 4u + (sx & 7) / 2u;
                    if (at >= vram_size) continue;
                    const unsigned c = (vram[at] >> ((sx & 1) * 4)) & 15;
                    if (c) plot(kAnchorX + dx + x, kAnchorY + dy + y, c);
                }
            }
        }
    }
    void draw_full(const MfSkinPack::ResolvedFrame& full) {
        const std::size_t stride = (full.width + 1u) / 2u;
        for (int y = 0; y < full.height; ++y) {
            const int sy = full.vflip ? full.height - 1 - y : y;
            for (int x = 0; x < full.width; ++x) {
                const int sx = full.hflip ? full.width - 1 - x : x;
                const std::uint8_t b = full.pixels_4bpp[sy * stride + sx / 2];
                const unsigned c = (sx & 1) ? (b >> 4) : (b & 15u);
                const int qx = kAnchorX * k + full.offset_x + x, qy = kAnchorY * k + full.offset_y + y;
                if (c && qx >= 0 && qx < W && qy >= 0 && qy < H)
                    px[static_cast<std::size_t>(qy) * W + qx] = static_cast<std::uint8_t>(c);
            }
        }
    }
    // Crops to the drawn pixels into `out`.
    int crop(unsigned char* out, size_t cap, int* out_w, int* out_h, int* out_scale) const {
        int x0 = W, y0 = H, x1 = -1, y1 = -1;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                if (px[static_cast<std::size_t>(y) * W + x]) {
                    x0 = std::min(x0, x); x1 = std::max(x1, x);
                    y0 = std::min(y0, y); y1 = std::max(y1, y);
                }
        if (x1 < 0) return 0;
        const int w = x1 - x0 + 1, h = y1 - y0 + 1;
        if (static_cast<std::size_t>(w) * h > cap) return 0;
        for (int y = 0; y < h; ++y)
            std::memcpy(out + y * w, px.data() + static_cast<std::size_t>(y0 + y) * W + x0, w);
        if (out_w) *out_w = w;
        if (out_h) *out_h = h;
        if (out_scale) *out_scale = k;
        return 1;
    }
};

const MfSkinPack& load_pack(int target) {
    return refreshed_pack_state(target).pack;
}

// Draws a pose as palette indices, cropped to the sprite. A full-body pack's
// frame is drawn at the pack's own scale (*out_scale screen pixels per GBA
// pixel), with the GBA arm cannon scaled up behind or in front of it;
// otherwise the cartridge OAM is drawn with the pack's 1x tiles at scale 1.
int render_pose(const char* rom_path, int pose, unsigned char* out, size_t cap,
                int* out_w, int* out_h, int* out_scale) {
    if (pose < 0 || pose >= kPoseCount || !rom_path || !rom_path[0] || !out) return 0;
    const std::string& rom = cached_rom(rom_path);
    const Pose& p = kPoses[pose];
    auto in_rom = [&](std::uint32_t at, std::size_t n) { return at + n <= rom.size(); };
    if (!in_rom(p.body_oam, 2) || static_cast<std::uint8_t>(rom[p.body_oam]) == 0 ||
        static_cast<std::uint8_t>(rom[p.body_oam]) > 32)
        return 0;
    const MfSkinPack& pack = load_pack(kTargetSamus);
    MfSkinPack::ResolvedFrame full{};
    const bool has_full = pack.has_frames() &&
                          pack.find_frame(p.body_oam, full, p.body_gfx, p.legs_gfx) &&
                          full.pixels_4bpp && full.width && full.height;
    std::array<std::uint8_t, 128 * 32> vram{};
    for (const auto& part : p.parts) {
        if (!in_rom(part.offset, part.bytes)) return 0;
        for (unsigned t = 0; t + 32 <= part.bytes; t += 32) {
            const std::uint8_t* src = reinterpret_cast<const std::uint8_t*>(rom.data()) + part.offset + t;
            if (const std::uint8_t* rep = pack.find_1x(part.offset + t)) src = rep;
            const std::size_t dst = part.tile * 32u + t;
            if (dst + 32 <= vram.size()) std::memcpy(vram.data() + dst, src, 32);
        }
    }
    PoseCanvas canvas(has_full ? static_cast<int>(std::clamp(pack.scale(), 1u, 4u)) : 1);
    const bool arm = p.arm_oam && !(has_full && full.hide_arm_cannon);
    if (arm && (p.placement & 0x1000)) canvas.draw_oam(rom, p.arm_oam, vram.data(), vram.size());
    if (has_full) canvas.draw_full(full);
    else canvas.draw_oam(rom, p.body_oam, vram.data(), vram.size());
    if (arm && (p.placement & 0x2000)) canvas.draw_oam(rom, p.arm_oam, vram.data(), vram.size());
    return canvas.crop(out, cap, out_w, out_h, out_scale);
}

// The vanilla SA-X frame from the ROM: its top and bottom gfx rows load at OBJ
// tiles 0x200/0x220 (the tiles its OAM lists use), in its own palette.
constexpr std::uint16_t kVanillaSaxPalette[16] = {
    0x42c0, 0x1405, 0x579f, 0x3be0, 0x21a8, 0x00bc, 0x0074, 0x000d,
    0x031f, 0x01de, 0x00d3, 0x0252, 0x0108, 0x5314, 0x4290, 0x1104,
};
int render_vanilla_sax_pose(const std::string& rom, const SaxPose& p, unsigned char* out,
                            size_t cap, int* out_w, int* out_h, int* out_scale) {
    const std::size_t top = static_cast<std::uint8_t>(rom[p.gfx - 2]) * 32u;
    const std::size_t bottom = static_cast<std::uint8_t>(rom[p.gfx - 1]) * 32u;
    if (top > 32 * 32u || bottom > 32 * 32u || p.gfx + top + bottom > rom.size()) return 0;
    std::vector<std::uint8_t> vram(0x240u * 32u, 0);
    std::copy_n(rom.data() + p.gfx, top, vram.data() + 0x200u * 32u);
    std::copy_n(rom.data() + p.gfx + top, bottom, vram.data() + 0x220u * 32u);
    PoseCanvas canvas(1);
    canvas.draw_oam(rom, p.oam, vram.data(), vram.size());
    return canvas.crop(out, cap, out_w, out_h, out_scale);
}

// The SA-X: its pack's art for the frame, else (with the cartridge Samus
// look) the cartridge Samus frame the game draws it as, both in the SA-X suit
// bank's colour indices; else its vanilla sprite.
int render_sax_pose(const char* rom_path, int pose, unsigned char* out, size_t cap,
                    int* out_w, int* out_h, int* out_scale) {
    if (pose < 0 || pose >= kPoseCount || !rom_path || !rom_path[0] || !out) return 0;
    const std::string& rom = cached_rom(rom_path);
    const SaxPose& p = kSaxPoses[pose];
    if (p.gfx < 2 || p.oam + 2 > rom.size()) return 0;
    const MfSkinPack& pack = load_pack(kTargetSaX);
    MfSkinPack::ResolvedFrame full{};
    if (mf_sax_resolve_frame(pack, p.oam, p.gfx, false, full) && full.pixels_4bpp &&
        full.width && full.height) {
        PoseCanvas canvas(static_cast<int>(std::clamp(pack.scale(), 1u, 4u)));
        canvas.draw_full(full);
        return canvas.crop(out, cap, out_w, out_h, out_scale);
    }
    if (!pack.has_frames() && !sax_cartridge_look())
        return render_vanilla_sax_pose(rom, p, out, cap, out_w, out_h, out_scale);
    // No pack art: the cartridge Samus frame the game draws for this pose.
    if (!mf_sax_cartridge_frame(reinterpret_cast<const std::uint8_t*>(rom.data()), rom.size(),
                                p.oam, p.gfx, full) || !full.pixels_4bpp)
        return 0;
    PoseCanvas canvas(1);
    canvas.draw_full(full);
    return canvas.crop(out, cap, out_w, out_h, out_scale);
}

// Pose previews are re-rendered from the ROM every UI frame; the render
// depends only on the ROM and the installed pack, so cache it per pose
// keyed by both files' stamps (and the pack epoch for same-tick rewrites).
struct PoseCacheEntry {
    bool valid = false;
    int epoch = -1;
    std::string rom_path;
    FileStamp rom_stamp{};
    FileStamp pack_stamp{};
    int w = 0, h = 0, k = 1;
    std::vector<unsigned char> px;
};

int pose_pixels_scaled_cb(void*, const char* rom_path, int pose, unsigned char* out,
                          size_t cap, int* out_w, int* out_h, int* out_scale) {
    if (!out || pose < 0 || pose >= kPoseCount) return 0;
    static PoseCacheEntry caches[kTargetCount][kPoseCount];
    PoseCacheEntry& entry = caches[g_target][pose];
    const FileStamp rom_stamp = file_stamp(rom_path ? rom_path : "");
    const FileStamp pack_stamp = file_stamp(pack_path(g_target));
    const bool hit = entry.valid && entry.epoch == g_pack_epoch && rom_path &&
                     entry.rom_path == rom_path &&
                     entry.rom_stamp == rom_stamp &&
                     entry.pack_stamp == pack_stamp;
    if (!hit) {
        std::vector<unsigned char> big(384u * 384u);
        int w = 0, h = 0, k = 1;
        const int ok = g_target == kTargetSaX
                           ? render_sax_pose(rom_path, pose, big.data(),
                                             big.size(), &w, &h, &k)
                           : render_pose(rom_path, pose, big.data(), big.size(),
                                         &w, &h, &k);
        entry = PoseCacheEntry{};
        entry.valid = ok != 0;
        entry.epoch = g_pack_epoch;
        entry.rom_path = rom_path ? rom_path : "";
        entry.rom_stamp = rom_stamp;
        entry.pack_stamp = pack_stamp;
        if (ok) {
            entry.w = w;
            entry.h = h;
            entry.k = k;
            entry.px.assign(big.begin(),
                            big.begin() + static_cast<std::size_t>(w) * h);
        }
    }
    if (!entry.valid || cap < entry.px.size()) return 0;
    std::memcpy(out, entry.px.data(), entry.px.size());
    if (out_w) *out_w = entry.w;
    if (out_h) *out_h = entry.h;
    if (out_scale) *out_scale = entry.k;
    return 1;
}

// 1x picture for launchers without pose_pixels_scaled: a full-body frame is
// sampled down to one pixel per GBA pixel.
int pose_pixels_cb(void*, const char* rom_path, int pose, unsigned char* out,
                   size_t cap, int* out_w, int* out_h) {
    if (!out) return 0;
    std::vector<unsigned char> big(384u * 384u);
    int w = 0, h = 0, k = 1;
    if (!pose_pixels_scaled_cb(nullptr, rom_path, pose, big.data(), big.size(), &w, &h, &k))
        return 0;
    const int ow = (w + k - 1) / k, oh = (h + k - 1) / k;
    if (static_cast<std::size_t>(ow) * oh > cap) return 0;
    for (int y = 0; y < oh; ++y)
        for (int x = 0; x < ow; ++x)
            out[y * ow + x] = big[static_cast<std::size_t>(std::min(h - 1, y * k + k / 2)) * w +
                                  std::min(w - 1, x * k + k / 2)];
    if (out_w) *out_w = ow;
    if (out_h) *out_h = oh;
    return 1;
}

const char* target_name_cb(void*, int target) {
    if (target == kTargetSamus) return "Samus";
    if (target == kTargetSaX) return "SA-X";
    return nullptr;
}

RecompLauncherCSprites& sprites_provider();

void set_target_cb(void*, int target) {
    if (target < 0 || target >= kTargetCount) return;
    g_target = target;
    sprites_provider().palette_count = bank_count();
}

const char* look_name_cb(void*) {
    return g_target == kTargetSaX ? "Cartridge Samus look" : nullptr;
}

const char* look_help_cb(void*) {
    return "Draw the SA-X with the cartridge Samus sprites in SA-X colours instead of its "
           "own sprite (a full-body SA-X pack still comes first). Recolour it here once on.";
}

int look_get_cb(void*) { return sax_cartridge_look() ? 1 : 0; }

void look_set_cb(void*, int on) {
    launcher_ini_kv_write(config_path().string().c_str(), "MetroidFusion", kSaxLookKey,
                          on ? "1" : "0");
    prime_sax_look_cache(on != 0);
    sprites_provider().palette_count = bank_count();
}

int preview_palette_cb(void*, std::uint16_t out[16]) {
    if (g_target != kTargetSaX || !out) return 0;
    std::copy_n(kVanillaSaxPalette, 16, out);
    return 1;
}

// Renders every preview pose (in the colours the page would show) side by
// side into a BMP next to the EXE, so a pack can be shared or checked
// outside the launcher.
int save_preview_sheet_cb(void*, const char* rom, char* status, size_t cap) {
    auto say = [&](const char* text) {
        if (status && cap) std::snprintf(status, cap, "%s", text);
    };
    if (!rom || !rom[0]) {
        say("Choose a ROM first, then save the preview sheet.");
        return 0;
    }
    std::uint16_t pal[16] = {};
    if (bank_count() > 0)
        palette_get_cb(nullptr, 0, pal);
    else if (!preview_palette_cb(nullptr, pal))
        default_bank(3, pal);

    struct PoseImage {
        int w = 0, h = 0;
        std::vector<unsigned char> px;  // palette indices, row major
    };
    std::vector<PoseImage> poses;
    for (int i = 0; i < kPoseCount; ++i) {
        std::vector<unsigned char> buf(384u * 384u);
        int w = 0, h = 0, k = 1;
        if (!pose_pixels_scaled_cb(nullptr, rom, i, buf.data(), buf.size(), &w,
                                   &h, &k) ||
            w <= 0 || h <= 0)
            continue;
        buf.resize(static_cast<std::size_t>(w) * h);
        poses.push_back({w, h, std::move(buf)});
    }
    if (poses.empty()) {
        say("No preview poses could be rendered from that ROM.");
        return 0;
    }
    constexpr int kPad = 8, kGap = 12;
    int width = kPad * 2 - kGap, height = 0;
    for (const auto& pose : poses) {
        width += pose.w + kGap;
        height = std::max(height, pose.h);
    }
    height += kPad * 2;
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(width) * height * 3u);
    for (std::size_t i = 0; i < rgb.size(); i += 3) {
        rgb[i + 0] = 24;
        rgb[i + 1] = 24;
        rgb[i + 2] = 32;
    }
    int x0 = kPad;
    for (const auto& pose : poses) {
        const int y0 = height - kPad - pose.h;  // bottom-aligned
        for (int y = 0; y < pose.h; ++y) {
            for (int x = 0; x < pose.w; ++x) {
                const unsigned index = pose.px[static_cast<std::size_t>(y) * pose.w + x] & 15u;
                if (!index) continue;
                const std::uint16_t word = pal[index];
                const std::size_t at =
                    (static_cast<std::size_t>(y0 + y) * width + x0 + x) * 3u;
                rgb[at + 0] = static_cast<std::uint8_t>((word & 31u) << 3);
                rgb[at + 1] = static_cast<std::uint8_t>(((word >> 5) & 31u) << 3);
                rgb[at + 2] = static_cast<std::uint8_t>(((word >> 10) & 31u) << 3);
            }
        }
        x0 += pose.w + kGap;
    }
    const char* file = g_target == kTargetSaX ? "sax_preview.bmp" : "samus_preview.bmp";
    std::string error;
    if (!write_bmp_rgb(exe_dir() / file, width, height, rgb, error)) {
        say(error.c_str());
        return 0;
    }
    char message[160];
    std::snprintf(message, sizeof(message), "Saved %s next to the EXE (%zu poses).",
                  file, poses.size());
    say(message);
    return 1;
}

// Reference-sheet colours (the Fusion swatch order used by the sheet
// builder) mapped to ROM palette indices of the default Fusion bank.
constexpr int kRefRgb[15][3] = {
    {0, 0, 0}, {248, 248, 0}, {168, 168, 0}, {72, 248, 160}, {0, 160, 224},
    {56, 80, 168}, {64, 24, 128}, {248, 248, 248}, {144, 200, 176},
    {64, 120, 96}, {48, 40, 80}, {232, 40, 0}, {176, 32, 0}, {112, 24, 0},
    {0, 248, 112}};
constexpr std::uint8_t kRefRomIndex[15] = {1, 7, 12, 2, 3, 4, 5,
                                          6, 13, 14, 15, 9, 8, 10, 11};

struct RefBinding {
    std::uint32_t oam = 0, body = 0, legs = 0;
    int ref_id = 0, offset_x = 0, offset_y = 0;
    bool operator<(const RefBinding& o) const {
        if (oam != o.oam) return oam < o.oam;
        if (body != o.body) return body < o.body;
        return legs < o.legs;
    }
    bool operator==(const RefBinding& o) const {
        return oam == o.oam && body == o.body && legs == o.legs;
    }
};

// Builds an MFS4 pack from a samus_sprites folder: frames are cropped from
// Samus_Fusion_Unique.png via its CSV index, converted to palette indices,
// and bound to cartridge OAM frames through the generated bindings table
// (tools/samus/reference_bindings.tsv, see import_reference_frames.py).
// The reference art includes the arm cannon, so bindings hide the game's
// own cannon layer like other baked-cannon packs.
int import_reference_cb(void*, const char* folder, const char* rom,
                        char* status, size_t cap) {
    auto say = [&](const std::string& text) {
        if (status && cap) std::snprintf(status, cap, "%s", text.c_str());
    };
    if (g_target != kTargetSamus) {
        say("Reference sheets build Samus packs. Install a full-body pack "
            "for the SA-X instead.");
        return 0;
    }
    if (!folder || !folder[0]) {
        say("Choose a samus_sprites folder first.");
        return 0;
    }
    if (!rom || !rom[0]) {
        say("Choose a ROM first, then import the reference sheets.");
        return 0;
    }
    const std::filesystem::path dir(folder);
    const auto sheet_path = dir / "Samus_Fusion_Unique.png";
    const auto csv_path = dir / "samus_fusion_index.csv";
    std::error_code ec;
    if (!std::filesystem::exists(sheet_path, ec) ||
        !std::filesystem::exists(csv_path, ec)) {
        say("That folder needs Samus_Fusion_Unique.png and "
            "samus_fusion_index.csv from a samus_sprites download.");
        return 0;
    }
    const auto bindings_path =
        find_resource("tools/samus/reference_bindings.tsv");
    if (bindings_path.empty()) {
        say("tools/samus/reference_bindings.tsv was not found next to the EXE.");
        return 0;
    }
    Layout layout;
    {
        const auto layout_path = find_resource("tools/samus/layout.tsv");
        std::string error;
        if (layout_path.empty() || !load_layout(layout_path, layout, error)) {
            say(error);
            return 0;
        }
    }

    // Reference frame rectangles by id.
    struct RefRect { int x = 0, y = 0, w = 0, h = 0; };
    std::map<int, RefRect> rects;
    {
        std::ifstream f(csv_path);
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == 'i') continue;  // header
            std::vector<std::string> tok;
            std::stringstream ss(line);
            std::string item;
            while (std::getline(ss, item, ',')) tok.push_back(item);
            if (tok.size() < 10) continue;
            char* end = nullptr;
            const long id = std::strtol(tok[0].c_str(), &end, 10);
            if (end == tok[0].c_str() || id <= 0) continue;
            auto num_at = [&](std::size_t at) {
                return static_cast<int>(std::strtol(tok[at].c_str(), nullptr, 10));
            };
            rects[static_cast<int>(id)] = {num_at(8), num_at(9), num_at(6), num_at(7)};
        }
    }
    if (rects.empty()) {
        say("samus_fusion_index.csv contains no frame rectangles.");
        return 0;
    }

    // Frame bindings (generated offline; see the generator's docstring).
    std::vector<RefBinding> bindings;
    {
        std::ifstream f(bindings_path);
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream in(line);
            RefBinding b;
            double score = 0.0, frac = 0.0;
            if (!(in >> b.oam >> b.body >> b.legs >> b.ref_id >> b.offset_x >>
                  b.offset_y >> score >> frac))
                continue;
            bindings.push_back(b);
        }
    }
    std::sort(bindings.begin(), bindings.end());
    bindings.erase(std::unique(bindings.begin(), bindings.end()), bindings.end());
    if (bindings.empty()) {
        say("The reference bindings table is empty.");
        return 0;
    }

    int sheet_w = 0, sheet_h = 0;
    unsigned char* sheet =
        launcher_image_load_rgba(sheet_path.string().c_str(), &sheet_w, &sheet_h);
    if (!sheet) {
        say("Could not read Samus_Fusion_Unique.png.");
        return 0;
    }
    struct SpriteData {
        int w = 0, h = 0;
        std::vector<std::uint8_t> packed;
    };
    std::map<int, int> sprite_by_ref;
    std::vector<SpriteData> sprites;
    for (const auto& b : bindings) {
        if (sprite_by_ref.count(b.ref_id)) continue;
        const auto it = rects.find(b.ref_id);
        if (it == rects.end()) continue;
        const RefRect& r = it->second;
        if (r.w <= 0 || r.h <= 0 || r.w > 256 || r.h > 256 ||
            r.x < 0 || r.y < 0 || r.x + r.w > sheet_w || r.y + r.h > sheet_h)
            continue;
        SpriteData sprite;
        sprite.w = r.w;
        sprite.h = r.h;
        const std::size_t stride = (static_cast<std::size_t>(r.w) + 1u) / 2u;
        sprite.packed.assign(stride * r.h, 0);
        for (int y = 0; y < r.h; ++y) {
            for (int x = 0; x < r.w; ++x) {
                const unsigned char* px =
                    sheet + (static_cast<std::size_t>(r.y + y) * sheet_w +
                             r.x + x) * 4u;
                if (px[3] == 0) continue;
                int best = 0, best_dist = 1 << 30;
                for (int c = 0; c < 15; ++c) {
                    const int dr = static_cast<int>(px[0]) - kRefRgb[c][0];
                    const int dg = static_cast<int>(px[1]) - kRefRgb[c][1];
                    const int db = static_cast<int>(px[2]) - kRefRgb[c][2];
                    const int dist = dr * dr + dg * dg + db * db;
                    if (dist < best_dist) {
                        best_dist = dist;
                        best = c;
                        if (dist == 0) break;
                    }
                }
                const std::uint8_t idx = kRefRomIndex[best];
                std::uint8_t& byte = sprite.packed[y * stride + x / 2];
                if (x & 1)
                    byte = static_cast<std::uint8_t>(byte | (idx << 4));
                else
                    byte = static_cast<std::uint8_t>(byte | idx);
            }
        }
        sprite_by_ref[b.ref_id] = static_cast<int>(sprites.size());
        sprites.push_back(std::move(sprite));
    }
    launcher_image_free(sheet);
    if (sprites.empty() || sprites.size() > MfSkinPack::max_sprites) {
        say("No reference frames could be converted from that sheet.");
        return 0;
    }
    std::vector<RefBinding> usable;
    for (const auto& b : bindings)
        if (sprite_by_ref.count(b.ref_id)) usable.push_back(b);
    if (usable.empty()) {
        say("No bindings matched frames in that sheet.");
        return 0;
    }

    // Palette banks copied from the cartridge so every suit recolour
    // applies to the indexed art (only the banks are overridden).
    std::vector<std::uint8_t> rom_bytes;
    {
        std::ifstream f(rom, std::ios::binary | std::ios::ate);
        if (!f) {
            say("Could not open the selected ROM.");
            return 0;
        }
        const auto size = static_cast<std::size_t>(f.tellg());
        rom_bytes.resize(size);
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(rom_bytes.data()), size)) {
            say("Could not read the selected ROM.");
            return 0;
        }
    }
    std::map<std::uint32_t, std::vector<std::uint8_t>> records;
    for (const auto& part : layout.palettes) {
        for (std::uint32_t bank = 0; bank < part.count; ++bank) {
            const std::uint32_t offset = part.offset + 32u * bank;
            if (static_cast<std::size_t>(offset) + 32u > rom_bytes.size())
                continue;
            records[0x80000000u | offset] = std::vector<std::uint8_t>(
                rom_bytes.begin() + offset, rom_bytes.begin() + offset + 32);
        }
    }

    const auto out_path = pack_path();
    const auto temp = out_path.string() + ".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f) {
            say("Could not write samus.mfs next to the EXE.");
            return 0;
        }
        auto w16 = [&](std::uint16_t v) {
            const char b[2] = {static_cast<char>(v & 0xFF),
                               static_cast<char>(v >> 8)};
            f.write(b, 2);
        };
        auto w32 = [&](std::uint32_t v) {
            const char b[4] = {static_cast<char>(v & 0xFF),
                               static_cast<char>((v >> 8) & 0xFF),
                               static_cast<char>((v >> 16) & 0xFF),
                               static_cast<char>((v >> 24) & 0xFF)};
            f.write(b, 4);
        };
        const char header[6] = {'M', 'F', 'S', '4', 1, 0};
        f.write(header, 6);
        w16(static_cast<std::uint16_t>(sprites.size()));
        for (const auto& sprite : sprites) {
            w16(static_cast<std::uint16_t>(sprite.w));
            w16(static_cast<std::uint16_t>(sprite.h));
            f.write(reinterpret_cast<const char*>(sprite.packed.data()),
                    static_cast<std::streamsize>(sprite.packed.size()));
        }
        w32(static_cast<std::uint32_t>(usable.size()));
        for (const auto& b : usable) {
            w32(b.oam);
            w32(b.body);
            w32(b.legs);
            w16(static_cast<std::uint16_t>(sprite_by_ref[b.ref_id]));
            w16(static_cast<std::uint16_t>(static_cast<std::int16_t>(b.offset_x)));
            w16(static_cast<std::uint16_t>(static_cast<std::int16_t>(b.offset_y)));
            f.put(static_cast<char>(MfSkinPack::flag_hide_arm_cannon));
            f.put(static_cast<char>(64));  // replace_tile_end
        }
        for (const auto& record : records) {
            w32(record.first);
            f.write(reinterpret_cast<const char*>(record.second.data()),
                    static_cast<std::streamsize>(record.second.size()));
        }
        f.close();
        if (!f) {
            std::filesystem::remove(temp, ec);
            say("Could not write samus.mfs next to the EXE.");
            return 0;
        }
    }
    {
        std::string bytes;
        MfSkinPack check;
        if (!read_file(temp, bytes) || !check.load(bytes) || check.empty() ||
            !check.has_frames()) {
            std::filesystem::remove(temp, ec);
            say("The imported pack did not validate, so samus.mfs was left "
                "as it was.");
            return 0;
        }
    }
    backup_existing_pack();
    std::filesystem::rename(temp, out_path, ec);
    if (ec) {
        std::filesystem::remove(out_path, ec);
        ec.clear();
        std::filesystem::rename(temp, out_path, ec);
    }
    if (ec) {
        say("Could not replace samus.mfs.");
        return 0;
    }
    invalidate_pack_cache(kTargetSamus);
    char message[192];
    std::snprintf(message, sizeof(message),
                  "Imported %zu reference frames (%zu bindings) into "
                  "samus.mfs.",
                  sprites.size(), usable.size());
    say(message);
    return 1;
}

}  // namespace

extern "C" const void* mf_sprites_launcher_provider(void) {
    return &sprites_provider();
}

namespace {
RecompLauncherCSprites& sprites_provider() {
    static RecompLauncherCSprites provider = {
        nullptr,
        status_cb,
        install_cb,
        clear_cb,
        build_cb,
        template_cb,
        rom_template_cb,
        4,
        palette_name_cb,
        palette_get_cb,
        palette_default_cb,
        palette_save_cb,
        kPoseCount,
        pose_name_cb,
        pose_pixels_cb,
        pose_pixels_scaled_cb,
        kTargetCount,
        target_name_cb,
        set_target_cb,
        look_name_cb,
        look_help_cb,
        look_get_cb,
        look_set_cb,
        preview_palette_cb,
        save_preview_sheet_cb,
        import_reference_cb,
    };
    return provider;
}
}  // namespace

extern "C" int mf_sprites_pack_status(char* out, size_t cap) {
    return pack_status(out, cap, kTargetSamus);
}
