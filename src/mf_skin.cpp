#include "mf_skin.h"

#include "gba_bus.h"
#include "gba_ppu.h"
#include "mf_beta_hud.h"
#include "mf_coop.h"
#include "mf_hooks.h"
#include "mf_sax.h"
#include "mf_skin_pack.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <unordered_map>

namespace {
using Byte = std::uint8_t;
constexpr unsigned rom_base = 0x08000000;
constexpr unsigned samus_obj_base = 0x10000;
constexpr unsigned gfx_first = 0x2b505a;
constexpr unsigned gfx_end = 0x2e4650;
constexpr unsigned palette_first = 0x28dd7c;
constexpr unsigned palette_end = 0x28f93c;

std::uint64_t hash_tile32(const Byte* p) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned i = 0; i < 32; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

bool tile32_nonzero(const Byte* p) {
    for (unsigned i = 0; i < 32; ++i)
        if (p[i] != 0) return true;
    return false;
}

struct LocalFrame {
    MfSamusTiles tiles;
    std::vector<Byte> hires_tiles;
    unsigned hires_scale = 1;
    std::array<Byte, 96> palettes;
    MfSamusTiles original_tiles;
    std::array<Byte, 96> original_palettes;
    std::array<Byte, 96> original_unfaded;
    std::array<Byte, 0x3a> graphics;
    // Sticky per-VRAM-slot ROM offset cache: when Metroid Fusion updates
    // gSamusGraphicsInfo mid-frame (before VBlank DMA updates VRAM), VRAM still
    // holds Frame N's tiles. Remembering each slot's last matched ROM offset
    // prevents stock-Samus flashes on every animation frame transition!
    std::array<unsigned, 128> prev_slot_offset{};
    // Content-hash index of all pack tile offsets in the active ROM (fallback
    // for cold starts / arm-cannon length=0 / cutscene tiles still in VRAM).
    std::unordered_multimap<std::uint64_t, unsigned> rom_tile_index;
    const Byte* indexed_rom = nullptr;
    std::size_t indexed_rom_size = 0;
    bool rom_tile_index_built = false;
    unsigned rom_index_builds = 0;
    unsigned prev_body_oam_offset = 0;
    unsigned prev_body_gfx = 0;
    unsigned prev_legs_gfx = 0;
    unsigned banks = 0;
    std::uint32_t hud_key = 0;  // beta life bar drawn into tiles (0 = none)
    bool valid = false;
};
LocalFrame local;

// Tiles for the beta life bar when no skin pack is active.
struct HudFrame {
    MfSamusTiles tiles;
    MfSamusTiles original_tiles;
    std::uint32_t key = 0;
    bool valid = false;
};
HudFrame hud_only;
bool g_skin_enabled = false;

void ensure_rom_tile_index(const gba::GbaBus& bus, const MfSkinPack& pack) {
    if (local.rom_tile_index_built && local.indexed_rom == bus.rom_ptr() &&
        local.indexed_rom_size == bus.rom_size())
        return;
    local.rom_tile_index.clear();
    local.indexed_rom = bus.rom_ptr();
    local.indexed_rom_size = bus.rom_size();
    local.rom_tile_index_built = true;
    ++local.rom_index_builds;
    if (!bus.rom_ptr() || bus.rom_size() < gfx_end || pack.empty()) return;
    local.rom_tile_index.reserve(6000);
    // Index every graphics tile present in the loaded pack by its 32-byte ROM content.
    for (unsigned off = gfx_first; off + 32u <= gfx_end; off += 2u) {
        if (!pack.find(off)) continue;
        const Byte* tile = bus.rom_ptr() + off;
        if (!tile32_nonzero(tile)) continue;
        local.rom_tile_index.emplace(hash_tile32(tile), off);
    }
}

unsigned find_rom_offset_by_content(const gba::GbaBus& bus, const MfSkinPack& pack,
                                    const Byte* live_tile, unsigned hint_offset = 0) {
    if (!tile32_nonzero(live_tile)) return 0;
    ensure_rom_tile_index(bus, pack);
    if (local.rom_tile_index.empty()) return 0;
    const auto range = local.rom_tile_index.equal_range(hash_tile32(live_tile));
    unsigned best = 0;
    unsigned best_dist = 0xFFFFFFFFu;
    for (auto it = range.first; it != range.second; ++it) {
        if (std::memcmp(bus.rom_ptr() + it->second, live_tile, 32) != 0)
            continue;
        if (!hint_offset) return it->second;
        const unsigned dist = it->second > hint_offset
            ? (it->second - hint_offset) : (hint_offset - it->second);
        if (dist < best_dist || (dist == best_dist && it->second < best)) {
            best_dist = dist;
            best = it->second;
        }
    }
    return best;
}

unsigned read16(const Byte* bytes) {
    return bytes[0] | unsigned(bytes[1]) << 8;
}

void upscale_1x_tile_nearest(const Byte* src, unsigned scale, Byte* dst) {
    const std::size_t dst_row_stride = 4u * scale;
    std::memset(dst, 0, 32u * scale * scale);
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            const unsigned sb = src[y * 4u + (x >> 1)];
            const unsigned idx = (x & 1u) ? (sb >> 4) : (sb & 0x0Fu);
            if (!idx) continue;
            for (unsigned dy = 0; dy < scale; ++dy) {
                Byte* drow = dst + (y * scale + dy) * dst_row_stride;
                for (unsigned dx = 0; dx < scale; ++dx) {
                    const unsigned hx = x * scale + dx;
                    Byte& db = drow[hx >> 1];
                    if ((hx & 1u) == 0) db = static_cast<Byte>((db & 0xF0u) | idx);
                    else db = static_cast<Byte>((db & 0x0Fu) | (idx << 4));
                }
            }
        }
    }
}

int signed_9bit(unsigned v) {
    v &= 0x1FFu;
    return (v & 0x100u) ? static_cast<int>(v) - 0x200 : static_cast<int>(v);
}

int signed_8bit_hw_y(unsigned v) {
    v &= 0xFFu;
    return v >= 192u ? static_cast<int>(v) - 256 : static_cast<int>(v);
}

// Fusion emits each body as a contiguous copy of its ROM OAM list. Only
// position and priority change. The booster echo repeats that list later.
// `a0_ignore` / `a2_mask` leave out attribute bits the caller rewrites (the
// SA-X sets the mosaic bit and adds its palette row).
bool match_body_oam(const gba::GbaBus& bus, unsigned oam_off, unsigned first_slot,
                    gba::ObjFullSpriteOverride& out, unsigned& next_slot,
                    unsigned a0_ignore = 0, unsigned a2_mask = 0xf3ffu) {
    if (!bus.rom_ptr() || !bus.oam_ptr() || oam_off + 2u > bus.rom_size()) return false;
    const Byte* frame = bus.rom_ptr() + oam_off;
    const unsigned count = read16(frame);
    if (!count || count > 32 || oam_off + 2 + count * 6 > bus.rom_size()) return false;
    for (unsigned slot = first_slot; slot + count <= 128; ++slot) {
        const Byte* obj = bus.oam_ptr() + slot * 8;
        const Byte* part = frame + 2;
        const int ax = signed_9bit(read16(obj + 2) - read16(part + 2));
        const int ay = signed_8bit_hw_y(read16(obj) - read16(part));
        unsigned i = 0;
        for (; i < count; ++i) {
            const Byte* e = obj + i * 8;
            const Byte* p = part + i * 6;
            if (((read16(e) ^ ((read16(p) & 0xff00u) | ((read16(p) + ay) & 255u))) &
                 ~a0_ignore & 0xffffu) ||
                read16(e + 2) != ((read16(p + 2) & 0xfe00u) | ((read16(p + 2) + ax) & 511u)) ||
                ((read16(e + 4) ^ read16(p + 4)) & a2_mask)) break;
        }
        if (i != count) continue;
        const unsigned a0 = read16(obj), a2 = read16(obj + 4);
        const auto mosaic = bus.io().raw()[0x4d];
        out.anchor_x = ax;
        out.anchor_y = ay;
        out.key = ((a2 >> 10) & 3u) * 256 + slot;
        out.palette_bank = a2 >> 12;
        out.obj_mode = (a0 >> 10) & 3u;
        out.mosaic_w = (a0 & 0x1000) ? (mosaic & 15) + 1 : 1;
        out.mosaic_h = (a0 & 0x1000) ? (mosaic >> 4) + 1 : 1;
        next_slot = slot + count;
        return true;
    }
    return false;
}

gba::ObjFullSpriteOverride resolve_local_full_sprite(const gba::GbaBus& bus,
                                                     const MfSkinPack& skin,
                                                     const Byte* graphics,
                                                     gba::ObjFullSpriteOverride& echo,
                                                     bool& hide_arm_cannon) {
    hide_arm_cannon = false;
    if (!skin.has_frames()) return {};
    auto rom_off = [&](unsigned at) {
        const unsigned addr = read16(graphics + at) | (read16(graphics + at + 2) << 16);
        return addr >= rom_base ? addr - rom_base : 0u;
    };
    const unsigned cur_oam = rom_off(0x00);
    // gSamusGraphicsInfo body/legs top-half pointers: several frames share
    // one OAM layout with different art, and MFS4 bindings tell them apart.
    const unsigned cur_body = rom_off(0x04);
    const unsigned cur_legs = rom_off(0x14);

    auto try_oam = [&](unsigned oam_off, unsigned body, unsigned legs,
                       bool& matched_hw) -> gba::ObjFullSpriteOverride {
        matched_hw = false;
        if (!oam_off) return {};
        MfSkinPack::ResolvedFrame rf{};
        const bool armed = (bus.iwram_ptr()[mf_samus_weapon_highlight_offset] & 1u) != 0;
        const bool bound = skin.find_frame(oam_off, rf, body, legs, armed);
        gba::ObjFullSpriteOverride out{};
        unsigned next_slot = 0;
        if (!match_body_oam(bus, oam_off, 0, out, next_slot)) return {};
        matched_hw = true;
        if (!bound) return {};
        out.pixels_4bpp = rf.pixels_4bpp;
        out.width = rf.width;
        out.height = rf.height;
        out.offset_x = rf.offset_x;
        out.offset_y = rf.offset_y;
        out.replace_tile_end = rf.replace_tile_end;
        out.hflip = rf.hflip;
        out.vflip = rf.vflip;
        hide_arm_cannon = mf_skin_hides_cannon(rf.hide_arm_cannon, rf.armed_cannon,
                                               bus.iwram_ptr());
        // During her own elevator ride the arm-cannon layer is the pad,
        // not a cannon: never blank it for a pack frame.
        if (bus.iwram_ptr()[0x1245] == 23)  // gSamusData.pose == SPOSE_USING_ELEVATOR
            hide_arm_cannon = false;
        if (bus.iwram_ptr()[0x12e4]) {  // gSamusEcho.active
            auto copy = out;
            if (match_body_oam(bus, oam_off, next_slot, copy, next_slot)) echo = copy;
        }
        return out;
    };

    bool matched_cur = false;
    auto ov = try_oam(cur_oam, cur_body, cur_legs, matched_cur);
    if (matched_cur) {
        local.prev_body_oam_offset = cur_oam;
        local.prev_body_gfx = cur_body;
        local.prev_legs_gfx = cur_legs;
        return ov;
    }
    if (local.prev_body_oam_offset && local.prev_body_oam_offset != cur_oam) {
        bool matched_prev = false;
        auto prev_ov = try_oam(local.prev_body_oam_offset, local.prev_body_gfx,
                               local.prev_legs_gfx, matched_prev);
        if (matched_prev) return prev_ov;
        hide_arm_cannon = false;
    }
    return {};
}

// Beta life bar over the HUD energy tiles, 1x and (for hi-res packs) scaled.
void draw_beta_hud(std::uint32_t key, Byte* tiles, Byte* hires, unsigned scale) {
    mf_beta_hud_draw(key, tiles);
    if (!hires || scale < 2) return;
    const std::size_t tile_bytes = 32u * scale * scale;
    for (unsigned i = 0; i < mf_beta_hud_tile_count; ++i) {
        const unsigned t = mf_beta_hud_tile(i);
        upscale_1x_tile_nearest(tiles + t * 32u, scale, hires + t * tile_bytes);
    }
}

gba::ObjPresentationView beta_hud_only_view(const Byte* vram, std::uint32_t key) {
    const auto* tiles = vram + samus_obj_base;
    if (!hud_only.valid || hud_only.key != key ||
        std::memcmp(tiles, hud_only.original_tiles.data(), hud_only.original_tiles.size())) {
        std::copy_n(tiles, hud_only.tiles.size(), hud_only.tiles.data());
        std::copy_n(tiles, hud_only.original_tiles.size(), hud_only.original_tiles.data());
        mf_beta_hud_draw(key, hud_only.tiles.data());
        hud_only.key = key;
        hud_only.valid = true;
    }
    gba::ObjPresentationView view{};
    view.tiles = hud_only.tiles.data();
    view.tile_bytes = hud_only.tiles.size();
    return view;
}

// ---- SA-X enemy (sax.mfs, else the cartridge Samus look, else vanilla) ----
// gSaXData (iwram): the SA-X's Samus-style body. +0 is on screen when > 1,
// +1 pose, +4 missiles armed, +0x14 top gfx and +0x20 OAM list pointers.
constexpr unsigned sax_data_offset = 0x1458;
// gSaXPalette (iwram): the SA-X body colours before any screen fade.
constexpr unsigned sax_palette_offset = 0x4d90;
// The Samus-layout SA-X suit bank: the colours Samus-format art is drawn in.
constexpr unsigned sax_suit_bank = 0x28dddc;

bool g_sax_enabled = false;
bool g_sax_cartridge_look = false;

struct SaxScaled {
    std::vector<Byte> pixels;
    std::uint16_t width = 0, height = 0;
};
std::unordered_map<std::uint64_t, SaxScaled> sax_scaled;
std::vector<Byte> sax_ride_pixels;
const Byte* sax_ride_key = nullptr;
unsigned sax_ride_w = 0, sax_ride_h = 0, sax_ride_scale = 0;
std::array<Byte, 512> sax_palettes{};
std::vector<Byte> sax_hires_tiles;
std::array<Byte, 128 * 32> sax_hires_source{};
unsigned sax_hires_scale = 0;

unsigned read32(const Byte* bytes) { return read16(bytes) | (read16(bytes + 2) << 16); }

// Nearest-neighbour copy of a 4bpp frame from `from` to `to` pixels per GBA
// pixel, for an SA-X pack at another scale than Samus's.
const SaxScaled& sax_rescaled(const MfSkinPack::ResolvedFrame& rf, unsigned from, unsigned to) {
    const auto key = reinterpret_cast<std::uintptr_t>(rf.pixels_4bpp) ^
                     (static_cast<std::uint64_t>(to) << 60);
    auto& s = sax_scaled[key];
    if (!s.pixels.empty()) return s;
    s.width = static_cast<std::uint16_t>(std::max(1u, (rf.width * to + from - 1) / from));
    s.height = static_cast<std::uint16_t>(std::max(1u, (rf.height * to + from - 1) / from));
    const std::size_t src_stride = (rf.width + 1u) / 2u, dst_stride = (s.width + 1u) / 2u;
    s.pixels.assign(dst_stride * s.height, 0);
    for (unsigned y = 0; y < s.height; ++y) {
        const unsigned sy = std::min<unsigned>(y * from / to, rf.height - 1u);
        for (unsigned x = 0; x < s.width; ++x) {
            const unsigned sx = std::min<unsigned>(x * from / to, rf.width - 1u);
            const Byte b = rf.pixels_4bpp[sy * src_stride + sx / 2];
            const Byte c = (sx & 1) ? (b >> 4) : (b & 15);
            s.pixels[y * dst_stride + x / 2] |= static_cast<Byte>((x & 1) ? c << 4 : c);
        }
    }
    return s;
}

// The front-facing ride art with the elevator pad composited under the
// feet. Neither the pack frames nor the cartridge body frame carry the
// pad (in game it rides in Samus's arm-cannon slot, a layer the SA-X has
// no equivalent of), so it is drawn in here from the cartridge pad tiles
// at their in-game position (-16, -1, 32x8 in 1x pixels from the origin),
// expanding the canvas where the pad sticks out past the body art. Pad
// pixels keep the indices they were drawn with for Samus's suit palette,
// which the SA-X suit bank shares. Cached single-entry.
bool sax_composite_pad(const gba::GbaBus& bus, const MfSkinPack::ResolvedFrame& rf,
                       unsigned k, unsigned scale, gba::ObjFullSpriteOverride& out) {
    unsigned tw, th;
    const Byte* src;
    int off_x, off_y;
    if (k == scale) {
        tw = rf.width; th = rf.height; src = rf.pixels_4bpp;
        off_x = rf.offset_x; off_y = rf.offset_y;
    } else {
        const auto& s = sax_rescaled(rf, k, scale);
        tw = s.width; th = s.height; src = s.pixels.data();
        off_x = rf.offset_x * static_cast<int>(scale) / static_cast<int>(k);
        off_y = rf.offset_y * static_cast<int>(scale) / static_cast<int>(k);
    }
    if (!src || !tw || !th) return false;
    const int iscale = static_cast<int>(scale);
    const int fx0 = off_x, fy0 = off_y;
    const int fx1 = fx0 + static_cast<int>(tw), fy1 = fy0 + static_cast<int>(th);
    const int nx0 = std::min(fx0, -16 * iscale), ny0 = std::min(fy0, -1 * iscale);
    const int nx1 = std::max(fx1, 16 * iscale), ny1 = std::max(fy1, 7 * iscale);
    const unsigned nw = static_cast<unsigned>(nx1 - nx0);
    const unsigned nh = static_cast<unsigned>(ny1 - ny0);
    if (sax_ride_key != src || sax_ride_w != nw || sax_ride_h != nh ||
        sax_ride_scale != scale) {
        std::vector<std::uint8_t> pad;
        if (!mf_sax_elevator_pad_pixels(bus.rom_ptr(), bus.rom_size(), pad))
            return false;
        const std::size_t stride = (nw + 1u) / 2u;
        const std::size_t src_stride = (tw + 1u) / 2u;
        sax_ride_pixels.assign(stride * nh, 0);
        for (unsigned y = 0; y < th; ++y)
            for (unsigned x = 0; x < tw; ++x) {
                const Byte b = src[y * src_stride + x / 2];
                const unsigned c = (x & 1) ? (b >> 4) : (b & 15);
                if (!c) continue;
                const unsigned dx = static_cast<unsigned>(fx0 - nx0) + x;
                const unsigned dy = static_cast<unsigned>(fy0 - ny0) + y;
                Byte& dst = sax_ride_pixels[dy * stride + dx / 2];
                dst = static_cast<Byte>((dx & 1) ? ((dst & 0x0F) | (c << 4))
                                                : ((dst & 0xF0) | c));
            }
        const int pad_x = -16 * iscale - nx0, pad_y = -1 * iscale - ny0;
        // Remap pad colours by nearest match from the Fusion suit row
        // (the palette the pad tiles were drawn for) into the SA-X suit
        // bank: indices 1-2 are black/orange there and would swallow
        // most of the pad against the dark shaft.
        std::uint8_t pad_map[16];
        for (unsigned n = 0; n < 16; ++n) pad_map[n] = static_cast<std::uint8_t>(n);
        if (bus.rom_ptr() && bus.rom_size() >= 0x28dddc + 32) {
            const Byte* from = bus.rom_ptr() + 0x28dd7c;  // Fusion suit row 0
            const Byte* to = bus.rom_ptr() + 0x28dddc;    // SA-X suit bank
            auto chan = [](const Byte* bank, unsigned i, unsigned shift) {
                return static_cast<int>(((bank[i * 2] | (bank[i * 2 + 1] << 8)) >> shift) & 31);
            };
            for (unsigned n = 1; n < 16; ++n) {
                const int r = chan(from, n, 0), g = chan(from, n, 5), b = chan(from, n, 10);
                int best = 1, best_d = 0x7fffffff;
                for (unsigned m = 1; m < 16; ++m) {
                    const int dr = chan(to, m, 0) - r, dg = chan(to, m, 5) - g,
                              db = chan(to, m, 10) - b;
                    const int d = dr * dr + dg * dg + db * db;
                    if (d < best_d) { best_d = d; best = static_cast<int>(m); }
                }
                pad_map[n] = static_cast<std::uint8_t>(best);
            }
        }
        for (int py = 0; py < 8; ++py)
            for (int px = 0; px < 32; ++px) {
                const Byte b = pad[py * 16 + px / 2];
                unsigned c = (px & 1) ? (b >> 4) : (b & 15);
                if (!c) continue;
                c = pad_map[c];
                for (int dy = 0; dy < iscale; ++dy)
                    for (int dx = 0; dx < iscale; ++dx) {
                        const int x = pad_x + px * iscale + dx;
                        const int y = pad_y + py * iscale + dy;
                        if (x < 0 || y < 0 || static_cast<unsigned>(x) >= nw ||
                            static_cast<unsigned>(y) >= nh)
                            continue;
                        Byte& dst = sax_ride_pixels[y * stride + x / 2];
                        dst = static_cast<Byte>((x & 1) ? ((dst & 0x0F) | (c << 4))
                                                       : ((dst & 0xF0) | c));
                    }
            }
        sax_ride_key = src;
        sax_ride_w = nw;
        sax_ride_h = nh;
        sax_ride_scale = scale;
    }
    out.pixels_4bpp = sax_ride_pixels.data();
    out.width = static_cast<std::uint16_t>(nw);
    out.height = static_cast<std::uint16_t>(nh);
    out.offset_x = static_cast<std::int16_t>(nx0);
    out.offset_y = static_cast<std::int16_t>(ny0);
    return true;
}

// Draws Samus-style art over the SA-X: an extra full sprite that replaces the
// SA-X body's own OAM entries, in the SA-X suit colours (the pack's, else the
// cartridge's; faded like the game's SA-X palette) at palette bank `bank`. The
// art is the SA-X pack's frame, else the cartridge Samus frame for that pose.
bool sax_full_sprite(const gba::GbaBus& bus, const Byte* obj_pal, unsigned scale,
                     gba::ObjFullSpriteOverride& out, Byte* colours, unsigned& bank) {
    const auto& pack = mf_local_sax_skin();
    const Byte* ram = bus.iwram_ptr();
    const Byte* sax = ram + sax_data_offset;
    if (sax[0] < 2) return false;
    auto rom_off = [](unsigned addr) { return addr >= rom_base ? addr - rom_base : 0u; };
    const unsigned oam = rom_off(read32(sax + 0x20));
    const unsigned gfx = rom_off(read32(sax + 0x14));
    if (!oam || !gfx) return false;
    // The game updates gSaXData before the new OAM list reaches the hardware
    // (as with Samus), so a frame that does not match yet falls back to the
    // previous one for that frame.
    static unsigned prev_oam = 0, prev_gfx = 0;
    static bool prev_armed = false;
    const bool armed = sax[4] != 0;
    // Riding an elevator in: no pack and no cartridge look still draws,
    // because the game's SA-X has no front-facing elevator frame at all.
    const bool riding = mf_sax_elevator_riding();
    if (!pack.has_frames() && !g_sax_cartridge_look && !riding) return false;
    MfSkinPack::ResolvedFrame rf{};
    unsigned next_slot = 0;
    unsigned k = 1;   // the art's pixels per GBA pixel
    auto try_frame = [&](unsigned o, unsigned g, bool a) {
        if (mf_sax_resolve_frame(pack, o, g, a, rf)) k = pack.scale();
        else if (mf_sax_cartridge_frame(bus.rom_ptr(), bus.rom_size(), o, g, rf)) k = 1;
        else return false;
        return match_body_oam(bus, o, 0, out, next_slot, 0x1000u, 0x03ffu);
    };
    if (riding) {
        // Front-facing elevator frame instead of the side-facing standing
        // frame the game's SA-X pose is showing: the SA-X pack's own
        // elevator art when it has it, else the frame baked in from the
        // author's sprite pack (mf_sax_baked_elevator_frame) — never the
        // cartridge Samus sprite. The pad is composited under the feet
        // below (neither art carries it) and the game's pad sprite is
        // hidden for the ride (mf_sax). The OAM matched (and hidden) is
        // still the SA-X's own, so the anchor and slot range come from
        // that list. Colours stay the vanilla SA-X suit's either way.
        if (pack.has_frames() && mf_sax_pack_elevator_frame(pack, rf))
            k = pack.scale();
        else if (!mf_sax_baked_elevator_frame(rf, k))
            return false;
        if (!match_body_oam(bus, oam, 0, out, next_slot, 0x1000u, 0x03ffu) &&
            (!prev_oam ||
             !match_body_oam(bus, prev_oam, 0, out, next_slot, 0x1000u, 0x03ffu)))
            return false;
        prev_oam = oam;
        prev_gfx = gfx;
        prev_armed = armed;
    } else if (try_frame(oam, gfx, armed)) {
        prev_oam = oam;
        prev_gfx = gfx;
        prev_armed = armed;
    } else if (!prev_oam || prev_oam == oam || !try_frame(prev_oam, prev_gfx, prev_armed)) {
        return false;
    }
    // Row 5 is the hit flash (the roaming SA-X can be shot): the same art in
    // the flash colours. Any other row but its own (8), the freeze, is in
    // colours meant for the vanilla sprite: keep the vanilla SA-X.
    bank = out.palette_bank;
    const bool flash = bank == 5;
    if (bank != 8 && !flash) return false;
    out.hide_oam_begin = static_cast<std::uint8_t>(out.key & 0xffu);
    out.hide_oam_end = static_cast<std::uint8_t>(next_slot);
    out.replace_tile_end = 0;
    out.hflip = rf.hflip;
    out.vflip = rf.vflip;
    if (riding) {
        if (!sax_composite_pad(bus, rf, k, scale, out)) return false;
    } else if (k == scale) {
        out.pixels_4bpp = rf.pixels_4bpp;
        out.width = rf.width;
        out.height = rf.height;
        out.offset_x = rf.offset_x;
        out.offset_y = rf.offset_y;
    } else {
        const auto& s = sax_rescaled(rf, k, scale);
        out.pixels_4bpp = s.pixels.data();
        out.width = s.width;
        out.height = s.height;
        out.offset_x = static_cast<std::int16_t>(rf.offset_x * static_cast<int>(scale) / static_cast<int>(k));
        out.offset_y = static_cast<std::int16_t>(rf.offset_y * static_cast<int>(scale) / static_cast<int>(k));
    }
    if (flash) {
        std::copy_n(obj_pal + bank * 32, 32, colours);
        return true;
    }
    // During the ride the colours are the vanilla SA-X suit's, whatever
    // pack colours the front-facing art came with.
    const Byte* suit = riding ? nullptr : pack.find(MfSkinPack::palette_key | sax_suit_bank);
    if (!suit) {
        if (bus.rom_size() < sax_suit_bank + 32) return false;
        suit = bus.rom_ptr() + sax_suit_bank;
    }
    const Byte* live = obj_pal + bank * 32;
    const Byte* unfaded = ram + sax_palette_offset;
    if (std::memcmp(unfaded, live, 32) == 0 ||
        !mf_fade_palette_like(unfaded, live, suit, colours))
        std::copy_n(suit, 32, colours);
    return true;
}

// Adds the SA-X to `view`: its art at the view's hi-res scale, else at the
// SA-X pack's own scale (1x for the cartridge Samus frames, which then draw
// natively and leave the rest of the frame as it was), with palette banks up
// to the SA-X's.
void add_sax(gba::ObjPresentationView& view, const gba::GbaBus& bus, const Byte* pal) {
    if (read16(bus.iwram_ptr() + 0xbde) != 1) return;
    const auto& pack = mf_local_sax_skin();
    const unsigned pack_scale = pack.has_frames() ? pack.scale() : 1u;
    const bool view_hires = view.hires_scale >= 2 &&
        (view.hires_tiles || view.full_sprite.pixels_4bpp);
    const unsigned scale = view_hires ? view.hires_scale : pack_scale;
    const Byte* obj_pal = pal + 0x200;
    Byte colours[32];
    unsigned bank = 0;
    gba::ObjFullSpriteOverride sax{};
    if (!sax_full_sprite(bus, obj_pal, scale, sax, colours, bank)) return;
    if (!view_hires && scale >= 2 && view.tiles && view.tile_bytes >= sax_hires_source.size()) {
        // 1x Samus tiles (a colours-only or 1x pack, or the beta life bar)
        // need hi-res copies once the SA-X is drawn hi-res.
        if (sax_hires_scale != scale ||
            std::memcmp(view.tiles, sax_hires_source.data(), sax_hires_source.size())) {
            std::copy_n(view.tiles, sax_hires_source.size(), sax_hires_source.data());
            const std::size_t tb = 32u * scale * scale;
            sax_hires_tiles.assign(128 * tb, 0);
            for (unsigned t = 0; t < 128; ++t)
                upscale_1x_tile_nearest(view.tiles + t * 32u, scale, sax_hires_tiles.data() + t * tb);
            sax_hires_scale = scale;
        }
        view.tile_bytes = sax_hires_source.size();
        view.hires_tiles = sax_hires_tiles.data();
    }
    std::copy_n(obj_pal, sax_palettes.size(), sax_palettes.data());
    if (view.palettes && view.palette_banks)
        std::copy_n(view.palettes, std::min(view.palette_banks, 16u) * 32u, sax_palettes.data());
    std::copy_n(colours, 32, sax_palettes.data() + bank * 32);
    view.palettes = sax_palettes.data();
    view.palette_banks = std::max(view.palette_banks, bank + 1);
    view.hires_scale = scale;
    sax.palette_bank = static_cast<std::uint8_t>(bank);
    view.extra_sprite = sax;
}

gba::ObjPresentationView samus_only_view(const Byte* vram, const Byte* pal);

gba::ObjPresentationView samus_obj_view(const Byte* vram, const Byte* pal) {
    auto view = samus_only_view(vram, pal);
    const auto* bus = gbarecomp::active_bus();
    if (g_sax_enabled && bus && bus->vram_ptr() == vram) add_sax(view, *bus, pal);
    return view;
}

gba::ObjPresentationView samus_only_view(const Byte* vram, const Byte* pal) {
    const auto* bus = gbarecomp::active_bus();
    if (!bus || bus->vram_ptr() != vram) return {};
    std::uint32_t hud_key = 0;
    const bool hud = mf_beta_hud_frame(*bus, hud_key);
    if (!hud) hud_key = 0;
    else if (!hud_key) hud_key = 0x80000000u;  // never 0 while drawn
    const auto* ram = bus->iwram_ptr();
    if (!g_skin_enabled || read16(ram + 0xbde) != 1 || ram[0x134a])
        return hud ? beta_hud_only_view(vram, hud_key) : gba::ObjPresentationView{};
    const auto* tiles = vram + samus_obj_base;
    const auto* palettes = pal + 0x200;
    const auto* graphics = ram + mf_samus_graphics_offset;
    const auto* unfaded = ram + mf_samus_palette_offset;
    const unsigned banks = std::max(2u, std::min(read16(ram + 0x4d88) / 32, 3u));
    const auto& skin = mf_local_skin();
    if (!local.valid || local.hires_scale != skin.scale() || local.hud_key != hud_key ||
        std::memcmp(graphics, local.graphics.data(), local.graphics.size()) ||
        std::memcmp(tiles, local.original_tiles.data(), local.original_tiles.size())) {
        mf_samus_tiles(*bus, local.tiles, skin, tiles);
        local.hires_scale = skin.scale();
        if (local.hires_scale > 1)
            mf_samus_hires_tiles(*bus, local.hires_tiles, skin, tiles);
        else
            local.hires_tiles.clear();
        std::copy_n(tiles, local.original_tiles.size(), local.original_tiles.data());
        std::copy_n(graphics, local.graphics.size(), local.graphics.data());
        if (hud_key)
            draw_beta_hud(hud_key, local.tiles.data(),
                          local.hires_scale > 1 ? local.hires_tiles.data() : nullptr,
                          local.hires_scale);
        local.hud_key = hud_key;
    }
    if (!local.valid || local.banks != banks ||
        std::memcmp(palettes, local.original_palettes.data(), banks * 32) ||
        std::memcmp(unfaded, local.original_unfaded.data(), banks * 32)) {
        mf_samus_palettes(*bus, skin, palettes, local.palettes.data(), banks, unfaded);
        std::copy_n(palettes, banks * 32, local.original_palettes.data());
        std::copy_n(unfaded, banks * 32, local.original_unfaded.data());
        local.banks = banks;
    }
    local.valid = true;
    gba::ObjFullSpriteOverride echo{};
    bool hide_arm_cannon = false;
    const auto full_sprite = resolve_local_full_sprite(*bus, skin, graphics, echo, hide_arm_cannon);
    const Byte* tiles_out = local.tiles.data();
    const Byte* hires_out = local.hires_scale > 1 ? local.hires_tiles.data() : nullptr;
    if (hide_arm_cannon && full_sprite.pixels_4bpp) {
        // The frame art already contains the cannon and its effects, so the
        // game's arm-cannon OBJs (tiles 64-79 and 96-111, 2D mapping) draw
        // nothing. The HUD tiles from 80 up are kept.
        static MfSamusTiles no_cannon;
        static std::vector<Byte> no_cannon_hires;
        no_cannon = local.tiles;
        for (unsigned row : {64u, 96u})
            std::fill_n(no_cannon.begin() + row * 32u, 16u * 32u, Byte{0});
        tiles_out = no_cannon.data();
        if (hires_out) {
            const std::size_t tb = 32u * local.hires_scale * local.hires_scale;
            no_cannon_hires = local.hires_tiles;
            for (unsigned row : {64u, 96u})
                if ((row + 16u) * tb <= no_cannon_hires.size())
                    std::fill_n(no_cannon_hires.begin() + row * tb, 16u * tb, Byte{0});
            hires_out = no_cannon_hires.data();
        }
    }
    return {
        tiles_out,
        local.tiles.size(),
        local.palettes.data(),
        banks,
        hires_out,
        local.hires_scale,
        full_sprite, echo,
    };
}
}  // namespace

void mf_skin_invalidate_cache() {
    local.valid = false;
    local.hud_key = 0;
    hud_only.valid = false;
    local.prev_slot_offset.fill(0);
    local.prev_body_oam_offset = 0;
    local.prev_body_gfx = 0;
    local.prev_legs_gfx = 0;
    local.rom_tile_index.clear();
    local.indexed_rom = nullptr;
    local.indexed_rom_size = 0;
    local.rom_tile_index_built = false;
    sax_scaled.clear();
    sax_ride_key = nullptr;
    sax_ride_pixels.clear();
    sax_ride_w = sax_ride_h = sax_ride_scale = 0;
    sax_hires_scale = 0;
}

unsigned mf_skin_rom_index_build_count() {
    return local.rom_index_builds;
}

void mf_skin_begin_rom(const Byte* rom, std::size_t size) {
    mf_skin_invalidate_cache();
    gba::clear_hires_obj_presentation();
    // Stock USA, MARS and hacks of the USA game (code AMTE). Frames are matched
    // to the pack by tile content, so a hack's redrawn Samus frames simply
    // stay as the hack drew them.
    const bool usa_based = rom && size >= 0xB0 && std::memcmp(rom + 0xAC, "AMTE", 4) == 0;
    g_skin_enabled = !mf_local_skin().empty() &&
        (mf_has_usa_coop_layout(rom, size) || mf_is_mars_rom(rom, size) || usa_based);
    // The SA-X draw runs on the USA layout the frame table is keyed on,
    // gated inside sax_full_sprite: vanilla unless a pack, the cartridge
    // Samus look, or the elevator ride (front-facing frame) asks for art.
    g_sax_enabled = mf_has_usa_coop_layout(rom, size) || usa_based;
    mf_beta_hud_set_enabled(false);
    gba::g_obj_presentation_provider =
        g_skin_enabled || g_sax_enabled ? samus_obj_view : nullptr;
}

void mf_skin_set_sax_cartridge_look(bool on) {
    g_sax_cartridge_look = on;
}

void mf_skin_set_beta_hud(bool enabled) {
    mf_beta_hud_set_enabled(enabled);
    mf_skin_invalidate_cache();
    gba::g_obj_presentation_provider =
        g_skin_enabled || g_sax_enabled || enabled ? samus_obj_view : nullptr;
}

void mf_samus_tiles(const gba::GbaBus& bus, MfSamusTiles& tiles,
                    const MfSkinPack& pack, const Byte* live_tiles) {
    if (live_tiles) std::copy_n(live_tiles, tiles.size(), tiles.begin());
    else tiles.fill(0);
    std::array<bool, 128> matched{};
    std::array<unsigned, 128> slot_hint{};
    constexpr struct Part { unsigned pointer, length, tile; } parts[] = {
        {0x04, 0x08, 0}, {0x0c, 0x10, 32}, {0x14, 0x18, 20},
        {0x1c, 0x20, 52}, {0x2c, 0x30, 64}, {0x34, 0x38, 96},
    };
    const auto* graphics = bus.iwram_ptr() + mf_samus_graphics_offset;
    for (const auto& part : parts) {
        const auto* pointer = graphics + part.pointer;
        const unsigned address = read16(pointer) | read16(pointer + 2) << 16;
        if (address < rom_base) continue;
        const unsigned offset = address - rom_base;
        const unsigned destination = part.tile * 32;
        const auto size = std::min<std::size_t>(read16(graphics + part.length), tiles.size() - destination);
        if (offset > bus.rom_size() || size > bus.rom_size() - offset) continue;
        const auto* source = bus.rom_ptr() + offset;
        if (!live_tiles) std::copy_n(source, size, tiles.data() + destination);
        if (pack.empty()) continue;
        for (unsigned tile = 0; tile + 32 <= size; tile += 32) {
            const unsigned slot = part.tile + tile / 32;
            slot_hint[slot] = offset + tile;
            const auto* replacement = pack.find_1x(offset + tile);
            if (replacement && (!live_tiles ||
                std::memcmp(source + tile, live_tiles + destination + tile, 32) == 0)) {
                std::copy_n(replacement, 32, tiles.data() + destination + tile);
                matched[slot] = true;
                if (live_tiles) local.prev_slot_offset[slot] = offset + tile;
            }
        }
    }
    if (!live_tiles || pack.empty() || !bus.rom_ptr()) return;
    // Fallback for tiles still in VRAM while gSamusGraphicsInfo already advanced
    // to the next frame before VBlank DMA (or arm cannon length reset to 0).
    for (unsigned slot = 0; slot < 128u; ++slot) {
        if (matched[slot]) continue;
        const Byte* live = live_tiles + slot * 32u;
        if (!tile32_nonzero(live)) continue;
        unsigned resolved = 0;
        const unsigned prev = local.prev_slot_offset[slot];
        if (prev >= gfx_first && prev + 32u <= bus.rom_size() &&
            std::memcmp(bus.rom_ptr() + prev, live, 32) == 0 && pack.find_1x(prev)) {
            resolved = prev;
        } else {
            resolved = find_rom_offset_by_content(bus, pack, live, slot_hint[slot]);
        }
        if (resolved) {
            if (const auto* replacement = pack.find_1x(resolved)) {
                std::copy_n(replacement, 32, tiles.data() + slot * 32u);
                local.prev_slot_offset[slot] = resolved;
            }
        }
    }
}

void mf_samus_hires_tiles(const gba::GbaBus& bus, std::vector<Byte>& hires_tiles,
                          const MfSkinPack& pack, const Byte* live_tiles) {
    const unsigned scale = pack.scale();
    if (scale <= 1 || pack.empty()) {
        hires_tiles.clear();
        return;
    }
    const std::size_t tile_bytes = 32u * scale * scale;
    hires_tiles.assign(128u * tile_bytes, 0);
    if (live_tiles) {
        for (unsigned t = 0; t < 128u; ++t) {
            upscale_1x_tile_nearest(live_tiles + t * 32u, scale, hires_tiles.data() + t * tile_bytes);
        }
    }
    std::array<bool, 128> matched{};
    std::array<unsigned, 128> slot_hint{};
    constexpr struct Part { unsigned pointer, length, tile; } parts[] = {
        {0x04, 0x08, 0}, {0x0c, 0x10, 32}, {0x14, 0x18, 20},
        {0x1c, 0x20, 52}, {0x2c, 0x30, 64}, {0x34, 0x38, 96},
    };
    const auto* graphics = bus.iwram_ptr() + mf_samus_graphics_offset;
    for (const auto& part : parts) {
        const auto* pointer = graphics + part.pointer;
        const unsigned address = read16(pointer) | read16(pointer + 2) << 16;
        if (address < rom_base) continue;
        const unsigned offset = address - rom_base;
        const unsigned destination = part.tile * 32u;
        const auto size = std::min<std::size_t>(read16(graphics + part.length), 128u * 32u - destination);
        if (offset > bus.rom_size() || size > bus.rom_size() - offset) continue;
        const auto* source = bus.rom_ptr() + offset;
        for (unsigned tile = 0; tile + 32u <= size; tile += 32u) {
            const unsigned tile_idx = part.tile + tile / 32u;
            slot_hint[tile_idx] = offset + tile;
            const auto* replacement = pack.find(offset + tile);
            if (replacement && (!live_tiles ||
                std::memcmp(source + tile, live_tiles + destination + tile, 32) == 0)) {
                std::copy_n(replacement, tile_bytes, hires_tiles.data() + tile_idx * tile_bytes);
                matched[tile_idx] = true;
                if (live_tiles) local.prev_slot_offset[tile_idx] = offset + tile;
            } else if (!live_tiles) {
                upscale_1x_tile_nearest(source + tile, scale, hires_tiles.data() + tile_idx * tile_bytes);
            }
        }
    }
    if (!live_tiles || !bus.rom_ptr()) return;
    // Sticky previous-slot + ROM content-hash fallback: prevents stock Samus frames
    // from flashing when gSamusGraphicsInfo updates mid-frame before VBlank DMA!
    for (unsigned slot = 0; slot < 128u; ++slot) {
        if (matched[slot]) continue;
        const Byte* live = live_tiles + slot * 32u;
        if (!tile32_nonzero(live)) continue;
        unsigned resolved = 0;
        const unsigned prev = local.prev_slot_offset[slot];
        if (prev >= gfx_first && prev + 32u <= bus.rom_size() &&
            std::memcmp(bus.rom_ptr() + prev, live, 32) == 0 && pack.find(prev)) {
            resolved = prev;
        } else {
            resolved = find_rom_offset_by_content(bus, pack, live, slot_hint[slot]);
        }
        if (resolved) {
            if (const auto* replacement = pack.find(resolved)) {
                std::copy_n(replacement, tile_bytes, hires_tiles.data() + slot * tile_bytes);
                local.prev_slot_offset[slot] = resolved;
            }
        }
    }
}

bool mf_fade_palette_like(const Byte* from, const Byte* to, const Byte* colours, Byte* out) {
    // The game fades every channel of every colour through the same curve, so
    // the 48 (from, to) channel pairs sample that curve; it must be consistent,
    // monotonic and move every channel the same way (toward black or white).
    int curve[32];
    std::fill(std::begin(curve), std::end(curve), -1);
    int direction = 0;
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned a = read16(from + i * 2), b = read16(to + i * 2);
        for (unsigned shift = 0; shift < 15; shift += 5) {
            const int o = (a >> shift) & 31, v = (b >> shift) & 31;
            if (v != o) {
                const int d = v < o ? -1 : 1;
                if (direction && d != direction) return false;
                direction = d;
            }
            if (curve[o] < 0) curve[o] = v;
            else if (std::abs(curve[o] - v) > 1) return false;
        }
    }
    if (!direction) return false;
    const int anchor = direction < 0 ? 0 : 31;
    if (curve[anchor] < 0) curve[anchor] = anchor;
    int previous = -1;
    for (int o = 0; o < 32; ++o) {
        if (curve[o] < 0) continue;
        if (curve[o] < previous - 1) return false;
        previous = std::max(previous, curve[o]);
    }
    // Fill the gaps: interpolate between samples, and past the last sample
    // extend the line from the anchor (black or white) through it.
    int known[32], count = 0;
    for (int o = 0; o < 32; ++o)
        if (curve[o] >= 0) known[count++] = o;
    int table[32];
    for (int o = 0; o < 32; ++o) {
        int lo = -1, hi = -1;
        for (int k = 0; k < count; ++k) {
            if (known[k] <= o) lo = known[k];
            if (known[k] >= o && hi < 0) hi = known[k];
        }
        int v;
        if (lo == o) v = curve[o];
        else if (lo >= 0 && hi >= 0)
            v = curve[lo] + ((curve[hi] - curve[lo]) * (o - lo) * 2 + (hi - lo)) / (2 * (hi - lo));
        else if (hi < 0)  // above every sample: darkening, line through (0, 0)
            v = lo ? (curve[lo] * o * 2 + lo) / (2 * lo) : 0;
        else  // below every sample: lightening, line through (31, 31)
            v = 31 - (hi < 31 ? ((31 - curve[hi]) * (31 - o) * 2 + (31 - hi)) / (2 * (31 - hi)) : 0);
        table[o] = std::clamp(v, 0, 31);
    }
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned c = read16(colours + i * 2);
        const unsigned faded = table[c & 31] | table[(c >> 5) & 31] << 5 | table[(c >> 10) & 31] << 10;
        out[i * 2] = static_cast<Byte>(faded);
        out[i * 2 + 1] = static_cast<Byte>(faded >> 8);
    }
    return true;
}

void mf_samus_palettes(const gba::GbaBus& bus, const MfSkinPack& pack,
                       const Byte* source, Byte* output, unsigned banks, const Byte* unfaded) {
    std::copy_n(source, banks * 32, output);
    if (pack.empty() || bus.rom_size() < palette_end) return;
    auto replacement_for = [&](const Byte* colours) -> const Byte* {
        for (unsigned offset = palette_first; offset < palette_end; offset += 32)
            if (std::memcmp(bus.rom_ptr() + offset, colours, 32) == 0)
                if (const auto* replacement = pack.find(MfSkinPack::palette_key | offset))
                    return replacement;
        return nullptr;
    };
    for (unsigned bank = 0; bank < banks; ++bank) {
        const Byte* live = source + bank * 32;
        if (const auto* replacement = replacement_for(live)) {
            std::copy_n(replacement, 32, output + bank * 32);
        } else if (unfaded && std::memcmp(unfaded + bank * 32, live, 32) != 0) {
            if (const auto* replacement = replacement_for(unfaded + bank * 32))
                mf_fade_palette_like(unfaded + bank * 32, live, replacement, output + bank * 32);
        }
    }
}
