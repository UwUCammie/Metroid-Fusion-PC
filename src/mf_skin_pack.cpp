#include "mf_skin_pack.h"
#include "mf_skin.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <tuple>

namespace {
constexpr std::string_view magic_v1 = "MFS1";
constexpr std::string_view magic_v2 = "MFS2";
constexpr std::string_view magic_v3 = "MFS3";
constexpr std::string_view magic_v4 = "MFS4";
constexpr std::uint32_t oam_offset_min = 0x280000u;
constexpr std::uint32_t oam_offset_max = 0x320000u;
constexpr std::size_t palette_bytes = 32;
MfSkinPack local_skin;
std::string local_bytes;
std::array<MfSkinPack, 4> peers;
MfSkinPack local_sax_skin;

constexpr MfSaxFrameMap sax_frames[] = {
#include "mf_sax_frames.inc"
};

std::uint16_t read_u16_le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
}

std::int16_t read_s16_le(const std::uint8_t* p) {
    return static_cast<std::int16_t>(read_u16_le(p));
}

std::uint32_t read_u32_le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void downsample_tile_to_1x(const std::uint8_t* src, unsigned scale, std::uint8_t* dst) {
    const std::size_t row_stride = 4u * scale;
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            std::array<unsigned, 16> counts{};
            unsigned best_color = 0;
            unsigned best_count = 0;
            for (unsigned dy = 0; dy < scale; ++dy) {
                const unsigned sy = y * scale + dy;
                const auto* row = src + sy * row_stride;
                for (unsigned dx = 0; dx < scale; ++dx) {
                    const unsigned sx = x * scale + dx;
                    const unsigned byte = row[sx >> 1];
                    const unsigned idx = (sx & 1u) ? (byte >> 4) : (byte & 0x0Fu);
                    if (!idx) continue;
                    const unsigned c = ++counts[idx];
                    if (c > best_count) {
                        best_count = c;
                        best_color = idx;
                    }
                }
            }
            // Keep pixel opaque if at least half of subpixels are opaque.
            const unsigned total_opaque = [&] {
                unsigned sum = 0;
                for (unsigned i = 1; i < 16; ++i) sum += counts[i];
                return sum;
            }();
            const unsigned out_idx = (total_opaque * 2 >= scale * scale) ? best_color : 0u;
            auto& out_byte = dst[y * 4u + (x >> 1)];
            if ((x & 1u) == 0) out_byte = static_cast<std::uint8_t>(out_idx & 0x0Fu);
            else out_byte = static_cast<std::uint8_t>(out_byte | ((out_idx & 0x0Fu) << 4));
        }
    }
}
}  // namespace

bool MfSkinPack::load(std::string_view bytes) {
    if (bytes.size() < 4 || bytes.size() > max_bytes) return false;
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());

    unsigned parsed_scale = 1;
    std::size_t pos = 0;
    std::vector<FullSprite> parsed_sprites;
    std::vector<std::uint8_t> parsed_sprite_blob;
    std::vector<FrameBinding> parsed_bindings;

    if (std::equal(magic_v1.begin(), magic_v1.end(), bytes.begin())) {
        if ((bytes.size() - magic_v1.size()) % 36u != 0) return false;
        parsed_scale = 1;
        pos = magic_v1.size();
    } else if (std::equal(magic_v2.begin(), magic_v2.end(), bytes.begin())) {
        if (bytes.size() < 8) return false;
        parsed_scale = data[4];
        if (parsed_scale < 1 || parsed_scale > max_scale ||
            data[5] != 0 || data[6] != 0 || data[7] != 0)
            return false;
        pos = 8;
    } else if (std::equal(magic_v3.begin(), magic_v3.end(), bytes.begin()) ||
               std::equal(magic_v4.begin(), magic_v4.end(), bytes.begin())) {
        const bool v4 = bytes[3] == '4';
        const std::size_t binding_bytes = v4 ? 20u : 12u;
        if (bytes.size() < 8) return false;
        parsed_scale = data[4];
        if (parsed_scale < 1 || parsed_scale > max_scale || data[5] != 0)
            return false;
        const std::uint16_t sprite_count = read_u16_le(data + 6);
        if (sprite_count > max_sprites) return false;
        pos = 8;
        parsed_sprites.reserve(sprite_count);
        for (unsigned i = 0; i < sprite_count; ++i) {
            if (bytes.size() - pos < 4) return false;
            const std::uint16_t w = read_u16_le(data + pos);
            const std::uint16_t h = read_u16_le(data + pos + 2);
            pos += 4;
            if (w == 0 || w > max_sprite_dim || h == 0 || h > max_sprite_dim) return false;
            const std::size_t row_stride = (static_cast<std::size_t>(w) + 1u) / 2u;
            const std::size_t pix_bytes = row_stride * static_cast<std::size_t>(h);
            if (bytes.size() - pos < pix_bytes) return false;
            FullSprite sp{};
            sp.width = w;
            sp.height = h;
            sp.data_offset = parsed_sprite_blob.size();
            parsed_sprite_blob.insert(parsed_sprite_blob.end(), data + pos, data + pos + pix_bytes);
            parsed_sprites.push_back(sp);
            pos += pix_bytes;
        }
        if (bytes.size() - pos < 4) return false;
        const std::uint32_t binding_count = read_u32_le(data + pos);
        pos += 4;
        if (binding_count > max_bindings) return false;
        if (bytes.size() - pos < static_cast<std::size_t>(binding_count) * binding_bytes)
            return false;
        parsed_bindings.reserve(binding_count);
        auto gfx_ok = [](std::uint32_t off) {
            return off == 0 || (off >= oam_offset_min && off < oam_offset_max);
        };
        for (std::uint32_t i = 0; i < binding_count; ++i) {
            FrameBinding b{};
            b.oam_offset = read_u32_le(data + pos);
            std::size_t at = pos + 4;
            if (v4) {
                b.body_gfx = read_u32_le(data + at);
                b.legs_gfx = read_u32_le(data + at + 4);
                at += 8;
            }
            b.sprite_id = read_u16_le(data + at);
            b.offset_x = read_s16_le(data + at + 2);
            b.offset_y = read_s16_le(data + at + 4);
            b.flags = data[at + 6];
            b.replace_tile_end = data[at + 7];
            pos += binding_bytes;
            const auto key = [](const FrameBinding& f) {
                return std::make_tuple(f.oam_offset, f.body_gfx, f.legs_gfx,
                                       (f.flags & flag_armed_variant) ? 1 : 0);
            };
            if (b.oam_offset < oam_offset_min || b.oam_offset >= oam_offset_max ||
                (b.oam_offset & 1u) != 0 || !gfx_ok(b.body_gfx) || !gfx_ok(b.legs_gfx) ||
                b.sprite_id >= sprite_count ||
                b.offset_x < -512 || b.offset_x > 512 ||
                b.offset_y < -512 || b.offset_y > 512 ||
                (b.flags & (v4 ? ~31u : ~3u)) != 0 ||
                b.replace_tile_end == 0 || b.replace_tile_end > 128 ||
                (!parsed_bindings.empty() && key(parsed_bindings.back()) >= key(b)))
                return false;
            parsed_bindings.push_back(b);
        }
    } else {
        return false;
    }

    const std::size_t tile_size = 32u * parsed_scale * parsed_scale;
    std::vector<Record> parsed;
    std::vector<std::uint8_t> parsed_blob;
    std::vector<std::uint8_t> parsed_1x;
    parsed_blob.reserve(bytes.size() - pos);

    while (pos < bytes.size()) {
        if (bytes.size() - pos < 4) return false;
        const auto key = std::uint32_t(data[pos]) | std::uint32_t(data[pos + 1]) << 8 |
                         std::uint32_t(data[pos + 2]) << 16 | std::uint32_t(data[pos + 3]) << 24;
        pos += 4;
        const auto offset = key & ~palette_key;
        const bool palette = (key & palette_key) != 0;
        if ((!palette && (offset < 0x2b505a || offset > 0x2e4650 - 32 || (offset & 1))) ||
            (palette && (offset < 0x28dd7c || offset > 0x28f93c - 32 ||
                        (offset - 0x28dd7c) % 32)) ||
            (!parsed.empty() && parsed.back().key >= key))
            return false;

        const std::size_t payload_size = palette ? palette_bytes : tile_size;
        if (bytes.size() - pos < payload_size) return false;
        if (palette) {
            for (std::size_t i = 1; i < payload_size; i += 2)
                if (data[pos + i] & 0x80u) return false;
        }

        Record record{};
        record.key = key;
        record.data_offset = parsed_blob.size();
        record.data_size = payload_size;
        parsed_blob.insert(parsed_blob.end(), data + pos, data + pos + payload_size);

        if (!palette && parsed_scale > 1) {
            record.fallback_1x_offset = parsed_1x.size();
            parsed_1x.resize(parsed_1x.size() + 32u, 0);
            downsample_tile_to_1x(data + pos, parsed_scale,
                                  parsed_1x.data() + record.fallback_1x_offset);
        }
        parsed.push_back(record);
        pos += payload_size;
    }

    scale_ = parsed_scale;
    records_ = std::move(parsed);
    blob_ = std::move(parsed_blob);
    fallback_1x_ = std::move(parsed_1x);
    sprites_ = std::move(parsed_sprites);
    sprite_blob_ = std::move(parsed_sprite_blob);
    bindings_ = std::move(parsed_bindings);
    return true;
}

bool MfSkinPack::find_frame(std::uint32_t oam_offset, ResolvedFrame& out,
                            std::uint32_t body_gfx, std::uint32_t legs_gfx,
                            bool armed) const {
    using Key = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, int>;
    auto key_of = [](const FrameBinding& b) {
        return std::make_tuple(b.oam_offset, b.body_gfx, b.legs_gfx,
                               (b.flags & flag_armed_variant) ? 1 : 0);
    };
    auto lookup1 = [&](const Key& want) -> const FrameBinding* {
        const auto it = std::lower_bound(bindings_.begin(), bindings_.end(), want,
            [&](const FrameBinding& b, const Key& target) { return key_of(b) < target; });
        if (it == bindings_.end() || key_of(*it) != want) return nullptr;
        return &*it;
    };
    auto lookup = [&](std::uint32_t body, std::uint32_t legs) -> const FrameBinding* {
        const FrameBinding* f = armed ? lookup1({oam_offset, body, legs, 1}) : nullptr;
        return f ? f : lookup1({oam_offset, body, legs, 0});
    };
    const FrameBinding* found = nullptr;
    if (body_gfx && legs_gfx) found = lookup(body_gfx, legs_gfx);
    if (!found && body_gfx) found = lookup(body_gfx, 0);
    if (!found) found = lookup(0, 0);
    if (!found) return false;
    const auto* it = found;
    const auto& sp = sprites_[it->sprite_id];
    out.pixels_4bpp = sprite_blob_.data() + sp.data_offset;
    out.width = sp.width;
    out.height = sp.height;
    out.offset_x = it->offset_x;
    out.offset_y = it->offset_y;
    out.hflip = (it->flags & 1u) != 0;
    out.vflip = (it->flags & 2u) != 0;
    out.hide_arm_cannon = (it->flags & flag_hide_arm_cannon) != 0;
    out.armed_cannon = (it->flags & flag_armed_cannon) != 0;
    out.replace_tile_end = it->replace_tile_end;
    return true;
}

const std::uint8_t* MfSkinPack::find(std::uint32_t key) const {
    const auto it = std::lower_bound(records_.begin(), records_.end(), key,
        [](const Record& record, std::uint32_t target) { return record.key < target; });
    return it != records_.end() && it->key == key ? (blob_.data() + it->data_offset) : nullptr;
}

const std::uint8_t* MfSkinPack::find_1x(std::uint32_t key) const {
    const auto it = std::lower_bound(records_.begin(), records_.end(), key,
        [](const Record& record, std::uint32_t target) { return record.key < target; });
    if (it == records_.end() || it->key != key) return nullptr;
    if (scale_ == 1 || (key & palette_key) != 0) return blob_.data() + it->data_offset;
    return fallback_1x_.data() + it->fallback_1x_offset;
}

void mf_load_local_skin(const std::filesystem::path& path) {
    local_skin = {};
    local_bytes.clear();
    mf_skin_invalidate_cache();
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return;
    const auto size = file.tellg();
    if (size > 0 && size <= static_cast<std::streamoff>(MfSkinPack::max_bytes)) {
        std::string bytes(static_cast<std::size_t>(size), '\0');
        file.seekg(0);
        if (file.read(bytes.data(), size) && local_skin.load(bytes)) {
            if (!local_skin.empty()) local_bytes = std::move(bytes);
            return;
        }
    }
    std::fprintf(stderr, "[mf] invalid samus.mfs, using cartridge sprites\n");
}

const std::string& mf_local_skin_bytes() { return local_bytes; }
const MfSkinPack& mf_local_skin() { return local_skin; }
const MfSkinPack& mf_peer_skin(unsigned seat) { return peers.at(seat); }

void mf_load_local_sax_skin(const std::filesystem::path& path) {
    local_sax_skin = {};
    mf_skin_invalidate_cache();
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return;
    const auto size = file.tellg();
    if (size > 0 && size <= static_cast<std::streamoff>(MfSkinPack::max_bytes)) {
        std::string bytes(static_cast<std::size_t>(size), '\0');
        file.seekg(0);
        if (file.read(bytes.data(), size) && local_sax_skin.load(bytes)) return;
    }
    local_sax_skin = {};
    std::fprintf(stderr, "[mf] invalid sax.mfs, using the vanilla SA-X\n");
}

const MfSkinPack& mf_local_sax_skin() { return local_sax_skin; }

const MfSaxFrameMap* mf_sax_frame_map(std::uint32_t sax_oam, std::uint32_t sax_gfx) {
    const auto it = std::lower_bound(std::begin(sax_frames), std::end(sax_frames),
        std::make_pair(sax_oam, sax_gfx), [](const MfSaxFrameMap& f, const auto& key) {
            return std::make_pair(f.sax_oam, f.sax_gfx) < key;
        });
    if (it == std::end(sax_frames) || it->sax_oam != sax_oam || it->sax_gfx != sax_gfx)
        return nullptr;
    return it;
}

bool mf_sax_resolve_frame(const MfSkinPack& pack, std::uint32_t sax_oam,
                          std::uint32_t sax_gfx, bool armed,
                          MfSkinPack::ResolvedFrame& out) {
    if (!pack.has_frames()) return false;
    if (pack.find_frame(sax_oam, out, sax_gfx, 0, armed)) return true;
    const auto* map = mf_sax_frame_map(sax_oam, sax_gfx);
    if (!map) return false;
    if (!pack.find_frame(map->samus_oam, out, map->samus_body, map->samus_legs,
                         armed || (map->flags & mf_sax_frame_armed)))
        return false;
    if (!out.hide_arm_cannon && !(map->flags & mf_sax_frame_no_cannon)) return false;
    const int k = static_cast<int>(pack.scale());
    out.offset_x = static_cast<std::int16_t>(out.offset_x - map->dx * k);
    out.offset_y = static_cast<std::int16_t>(out.offset_y - map->dy * k);
    return true;
}
namespace {
// Draws a ROM OAM list (count, then 3 halfwords per entry; lower entries in
// front) over 2D-mapped 4bpp `vram` into `canvas` (palette indices).
void draw_rom_oam(const std::uint8_t* rom, std::size_t rom_size, std::uint32_t oam,
                  const std::uint8_t* vram, std::size_t vram_size, std::uint8_t* canvas,
                  int cw, int ch, int ox, int oy) {
    static const int ow[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
    static const int oh[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    if (!oam || oam + 2 > rom_size) return;
    const unsigned count = rom[oam];
    if (count > 32 || oam + 2 + count * 6u > rom_size) return;
    for (unsigned i = count; i > 0; --i) {
        const std::uint8_t* e = rom + oam + 2 + (i - 1) * 6u;
        const unsigned a0 = read_u16_le(e), a1 = read_u16_le(e + 2), a2 = read_u16_le(e + 4);
        const unsigned shape = a0 >> 14;
        if (shape == 3 || (a0 & 0x2000)) continue;
        const int w = ow[shape][a1 >> 14], h = oh[shape][a1 >> 14];
        int dx = a1 & 511; if (dx >= 256) dx -= 512;
        int dy = a0 & 255; if (dy >= 128) dy -= 256;
        const bool fx = a1 & 0x1000, fy = a1 & 0x2000;
        for (int y = 0; y < h; ++y) {
            const int sy = fy ? h - 1 - y : y;
            const int qy = oy + dy + y;
            if (qy < 0 || qy >= ch) continue;
            for (int x = 0; x < w; ++x) {
                const int sx = fx ? w - 1 - x : x;
                const int qx = ox + dx + x;
                if (qx < 0 || qx >= cw) continue;
                const unsigned tile = (a2 & 0x3ffu) + (sy / 8) * 32u + sx / 8u;
                const std::size_t at = tile * 32u + (sy & 7) * 4u + (sx & 7) / 2u;
                if (at >= vram_size) continue;
                const unsigned c = (vram[at] >> ((sx & 1) * 4)) & 15u;
                if (c) canvas[qy * cw + qx] = static_cast<std::uint8_t>(c);
            }
        }
    }
}

struct CartridgeFrame {
    bool done = false, ok = false;
    std::vector<std::uint8_t> pixels;
    std::uint16_t width = 0, height = 0;
    std::int16_t offset_x = 0, offset_y = 0;
};
std::mutex cartridge_mutex;
const std::uint8_t* cartridge_rom = nullptr;
std::size_t cartridge_rom_size = 0;
std::unique_ptr<CartridgeFrame[]> cartridge_frames;

// Builds the frame the way the game loads Samus: body top/bottom at OBJ
// tiles 0/32, legs at 20/52, arm cannon at 64/96 (6 tiles each).
void build_cartridge_frame(const std::uint8_t* rom, std::size_t size, const MfSaxFrameMap& m,
                           CartridgeFrame& f) {
    std::array<std::uint8_t, 128 * 32> vram{};
    auto load = [&](std::uint32_t at, std::size_t n, unsigned tile) {
        if (!at || at + n > size || tile * 32u + n > vram.size()) return false;
        std::copy_n(rom + at, n, vram.data() + tile * 32u);
        return true;
    };
    auto load_parts = [&](std::uint32_t gfx, unsigned tile) {
        if (gfx < 2 || gfx > size) return false;
        const std::size_t top = rom[gfx - 2] * 32u, bottom = rom[gfx - 1] * 32u;
        return top <= 12 * 32u && bottom <= 12 * 32u && load(gfx, top, tile) &&
               (bottom == 0 || load(gfx + top, bottom, tile + 32));
    };
    if (!load_parts(m.samus_body, 0) || !load_parts(m.samus_legs, 20)) return;
    const bool armed = m.flags & mf_sax_frame_armed;
    unsigned arm_order = 0;
    if (m.arm_oam && m.arm_oam + 2 <= size &&
        load(armed ? m.arm_top_armed : m.arm_top, 0xc0, 64) &&
        load(armed ? m.arm_bottom_armed : m.arm_bottom, 0xc0, 96))
        arm_order = read_u16_le(rom + m.arm_oam) & 0x3000u;
    constexpr int cw = 128, ch = 128, ox = 64, oy = 96;
    std::vector<std::uint8_t> canvas(cw * ch, 0);
    // 0x1000: the cannon is listed after the body (behind it), 0x2000 before.
    if (arm_order & 0x1000) draw_rom_oam(rom, size, m.arm_oam, vram.data(), vram.size(), canvas.data(), cw, ch, ox, oy);
    draw_rom_oam(rom, size, m.samus_oam, vram.data(), vram.size(), canvas.data(), cw, ch, ox, oy);
    if (arm_order & 0x2000) draw_rom_oam(rom, size, m.arm_oam, vram.data(), vram.size(), canvas.data(), cw, ch, ox, oy);
    int x0 = cw, y0 = ch, x1 = -1, y1 = -1;
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x)
            if (canvas[y * cw + x]) {
                x0 = std::min(x0, x); x1 = std::max(x1, x);
                y0 = std::min(y0, y); y1 = std::max(y1, y);
            }
    if (x1 < 0) return;
    f.width = static_cast<std::uint16_t>(x1 - x0 + 1);
    f.height = static_cast<std::uint16_t>(y1 - y0 + 1);
    const std::size_t stride = (f.width + 1u) / 2u;
    f.pixels.assign(stride * f.height, 0);
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x) {
            const std::uint8_t c = canvas[(y0 + y) * cw + x0 + x];
            f.pixels[y * stride + x / 2] |= static_cast<std::uint8_t>((x & 1) ? c << 4 : c);
        }
    f.offset_x = static_cast<std::int16_t>(x0 - ox - m.dx);
    f.offset_y = static_cast<std::int16_t>(y0 - oy - m.dy);
    f.ok = true;
}
}  // namespace

bool mf_sax_cartridge_frame(const std::uint8_t* rom, std::size_t rom_size,
                            std::uint32_t sax_oam, std::uint32_t sax_gfx,
                            MfSkinPack::ResolvedFrame& out) {
    const auto* map = mf_sax_frame_map(sax_oam, sax_gfx);
    if (!rom || !map) return false;
    std::lock_guard<std::mutex> lock(cartridge_mutex);
    if (!cartridge_frames || cartridge_rom != rom || cartridge_rom_size != rom_size) {
        cartridge_frames = std::make_unique<CartridgeFrame[]>(std::size(sax_frames));
        cartridge_rom = rom;
        cartridge_rom_size = rom_size;
    }
    auto& f = cartridge_frames[static_cast<std::size_t>(map - std::begin(sax_frames))];
    if (!f.done) {
        f.done = true;
        build_cartridge_frame(rom, rom_size, *map, f);
    }
    if (!f.ok) return false;
    out = {};
    out.pixels_4bpp = f.pixels.data();
    out.width = f.width;
    out.height = f.height;
    out.offset_x = f.offset_x;
    out.offset_y = f.offset_y;
    out.hide_arm_cannon = true;
    out.replace_tile_end = 0;
    return true;
}

// Samus's front-facing elevator frame (sSamusAnim_UsingElevator frame 2:
// sSamusOam_UsingElevator_Frame2 and the frame-2 body/legs graphics; ROM
// offsets, graphics pointing at tile data with the size bytes before).
namespace {
constexpr std::uint32_t kElevatorOam = 0x2cad54;
constexpr std::uint32_t kElevatorBody = 0x2c7f96;
constexpr std::uint32_t kElevatorLegs = 0x2c80b8;
CartridgeFrame elevator_frame;
const std::uint8_t* elevator_rom = nullptr;
std::size_t elevator_rom_size = 0;
}  // namespace

bool mf_sax_pack_elevator_frame(const MfSkinPack& pack,
                                MfSkinPack::ResolvedFrame& out) {
    if (!pack.has_frames()) return false;
    if (pack.find_frame(kElevatorOam, out, kElevatorBody, kElevatorLegs, false))
        return true;
    if (pack.find_frame(kElevatorOam, out, kElevatorBody, kElevatorLegs, true))
        return true;
    return pack.find_frame(kElevatorOam, out, 0, 0, false);
}

bool mf_sax_pack_has_elevator_frame(const MfSkinPack& pack) {
    MfSkinPack::ResolvedFrame out{};
    return mf_sax_pack_elevator_frame(pack, out);
}

bool mf_sax_cartridge_elevator_frame(const std::uint8_t* rom,
                                     std::size_t rom_size,
                                     MfSkinPack::ResolvedFrame& out) {
    if (!rom) return false;
    std::lock_guard<std::mutex> lock(cartridge_mutex);
    if (elevator_rom != rom || elevator_rom_size != rom_size) {
        elevator_frame = {};
        elevator_rom = rom;
        elevator_rom_size = rom_size;
    }
    if (!elevator_frame.done) {
        elevator_frame.done = true;
        const MfSaxFrameMap map{0, 0, kElevatorOam, kElevatorBody, kElevatorLegs,
                                0, 0, 0, 0, 0, 0, 0, 0};
        build_cartridge_frame(rom, rom_size, map, elevator_frame);
    }
    if (!elevator_frame.ok) return false;
    out = {};
    out.pixels_4bpp = elevator_frame.pixels.data();
    out.width = elevator_frame.width;
    out.height = elevator_frame.height;
    out.offset_x = elevator_frame.offset_x;
    out.offset_y = elevator_frame.offset_y;
    out.hide_arm_cannon = true;
    out.replace_tile_end = 0;
    return true;
}

#include "mf_sax_elevator_art.inc"

bool mf_sax_baked_elevator_frame(MfSkinPack::ResolvedFrame& out, unsigned& scale) {
    out = {};
    out.pixels_4bpp = kBakedElevatorPixels;
    out.width = kBakedElevatorWidth;
    out.height = kBakedElevatorHeight;
    out.offset_x = kBakedElevatorOffsetX;
    out.offset_y = kBakedElevatorOffsetY;
    out.hide_arm_cannon = true;
    out.replace_tile_end = 0;
    scale = kBakedElevatorScale;
    return true;
}

bool mf_sax_elevator_pad_pixels(const std::uint8_t* rom, std::size_t rom_size,
                                std::vector<std::uint8_t>& pixels) {
    // sArmCannonGfx_Elevator_Top (no size header): the ride pad is the
    // first four tiles (a 32x8 row), drawn at (-16, -1) from Samus's
    // origin in 1x pixels.
    constexpr std::size_t kPadGfx = 0x2de9b0;
    if (!rom || kPadGfx + 128 > rom_size) return false;
    // Stored as four VRAM tiles; return row-major 32x8 (stride 16).
    pixels.assign(128, 0);
    for (int t = 0; t < 4; ++t)
        for (int y = 0; y < 8; ++y)
            for (int b = 0; b < 4; ++b)
                pixels[y * 16 + t * 4 + b] = rom[kPadGfx + t * 32 + y * 4 + b];
    return true;
}

void mf_set_peer_skin(unsigned seat, MfSkinPack pack) { peers.at(seat) = std::move(pack); }
void mf_clear_peer_skins() { peers = {}; }
