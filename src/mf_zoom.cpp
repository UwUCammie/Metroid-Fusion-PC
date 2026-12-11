#include "mf_zoom.h"

#include "gba_bus.h"
#include "gba_ppu.h"
#include "launcher_ini.h"
#include "mod_function_hooks.h"
#include "recomp_runtime_ui.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

// Exported by gbarecomp/src/runtime/runtime.cpp: current active widescreen margins.
extern "C" unsigned g_ws_active;
extern "C" unsigned g_ws_extra_left;
extern "C" unsigned g_ws_extra_right;

namespace {

std::string g_config_path;
std::atomic<int> g_mode{kMfZoomOff};
bool g_hooks_registered = false;

int read_mode() {
    std::ifstream file(g_config_path);
    std::string line;
    bool in_section = false;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        if (!line.empty() && line[0] == '[') {
            in_section = line == "[MetroidFusion]";
            continue;
        }
        if (in_section && line.starts_with("camera_zoom = ") && line.size() == 15 &&
            line[14] >= '0' && line[14] < '0' + kMfZoomCount)
            return line[14] - '0';
    }
    return kMfZoomOff;
}

// --- Stock USA / MARS addresses (read-only ROM verification, zero ROM writes) ---
constexpr std::uint32_t kSpriteCheckEntry     = 0x0800F568u;
constexpr std::uint32_t kProjectileCheckEntry = 0x08081BF8u;
constexpr std::uint32_t kParticleCheckEntry   = 0x08072E50u;
constexpr std::uint32_t kResetFreeOamEntry    = 0x08000ADCu;
constexpr std::uint32_t kSpriteDrawEntry      = 0x0800ECC8u;
constexpr std::uint32_t kProjectileDrawEntry  = 0x08081A38u;
constexpr std::uint32_t kParticleDrawEntry    = 0x08072EF0u;
constexpr std::uint16_t kThumbPushR4R7Lr      = 0xB5F0u;
constexpr std::uint16_t kThumbPushLr          = 0xB500u;

constexpr std::uint32_t kCurrentSprite     = 0x030006BCu;
constexpr std::uint32_t kCurrentParticle   = 0x030008B8u;
constexpr std::uint32_t kCurrentParticleOamPtr = 0x03000954u;
constexpr std::uint32_t kCurrentProjectile = 0x03000B60u;
constexpr std::uint32_t kNextOamSlot       = 0x030011EEu;
constexpr std::uint32_t kOamData           = 0x03000DE8u;  // gOamData, 128 x 8 bytes
constexpr std::uint32_t kBg1XPosition      = 0x03001228u;
constexpr std::uint32_t kBg1YPosition      = 0x0300122Au;
constexpr std::uint32_t kSamusData         = 0x03001244u;

constexpr std::uint32_t kIwramBase = 0x03000000u;

std::uint16_t rom16(const std::uint8_t* rom, std::size_t size, std::uint32_t addr) {
    if (!rom || addr < 0x08000000u) return 0;
    const std::size_t off = addr - 0x08000000u;
    if (off + 2u > size) return 0;
    std::uint16_t v = 0;
    std::memcpy(&v, rom + off, 2);
    return v;
}

std::uint32_t rom32(const std::uint8_t* rom, std::size_t size, std::uint32_t addr) {
    if (!rom || addr < 0x08000000u) return 0;
    const std::size_t off = addr - 0x08000000u;
    if (off + 4u > size) return 0;
    std::uint32_t v = 0;
    std::memcpy(&v, rom + off, 4);
    return v;
}

inline std::uint8_t* iwram_at(gba::GbaBus* b, std::uint32_t addr) {
    return b->iwram_ptr() + (addr - kIwramBase);
}
inline std::uint8_t r8(const std::uint8_t* p) { return *p; }
inline std::uint16_t r16(const std::uint8_t* p) {
    std::uint16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}
inline std::uint32_t r32(const std::uint8_t* p) {
    std::uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}
inline void w8(std::uint8_t* p, std::uint8_t v) { *p = v; }
inline void w16(std::uint8_t* p, std::uint16_t v) { std::memcpy(p, &v, 2); }

// Safe read of a 16-bit / 32-bit value from guest ROM or RAM via GbaBus.
inline bool guest_read16(const gba::GbaBus* b, std::uint32_t addr, std::uint16_t& out) {
    if (!b || (addr & 1u)) return false;
    if (addr >= 0x08000000u && b->rom_ptr()) {
        const std::size_t off = addr - 0x08000000u;
        if (off + 2u > b->rom_size()) return false;
        out = r16(b->rom_ptr() + off);
        return true;
    }
    if (addr >= 0x03000000u && addr < 0x03007FFEu) {
        out = r16(b->iwram_ptr() + (addr - 0x03000000u));
        return true;
    }
    if (addr >= 0x02000000u && addr < 0x0203FFFEu) {
        out = r16(b->ewram_ptr() + (addr - 0x02000000u));
        return true;
    }
    return false;
}

inline bool guest_read32(const gba::GbaBus* b, std::uint32_t addr, std::uint32_t& out) {
    if (!b || (addr & 3u)) return false;
    if (addr >= 0x08000000u && b->rom_ptr()) {
        const std::size_t off = addr - 0x08000000u;
        if (off + 4u > b->rom_size()) return false;
        out = r32(b->rom_ptr() + off);
        return true;
    }
    if (addr >= 0x03000000u && addr < 0x03007FFCu) {
        out = r32(b->iwram_ptr() + (addr - 0x03000000u));
        return true;
    }
    if (addr >= 0x02000000u && addr < 0x0203FFFCu) {
        out = r32(b->ewram_ptr() + (addr - 0x02000000u));
        return true;
    }
    return false;
}

// Per-OAM-slot true 16-bit screen anchor recorded natively as SpriteDraw /
// ProjectileDraw / ParticleDraw emit OAM entries, and latched on ResetFreeOam.
// Lets the PPU unwrap 8-bit OAM Y and 9-bit OAM X cleanly around the sprite's
// true world anchor so tall/off-screen sprites never wrap onto the opposite
// edge of a 1.25x zoomed (200px tall) or widescreen viewport.
//
// Anchors belong to OAM slots, and slots shift whenever the set of things
// drawn changes (projectiles are drawn before enemies, so every shot moves
// the enemies up by its part count). The OAM the screen shows can be a frame
// behind the latch, so each latched anchor also keeps the raw Y/X its slot
// held in gOamData, and the PPU only takes an anchor whose entry matches:
// otherwise an enemy part above the view could be unwrapped around another
// sprite's anchor into the bottom margin. Two generations are kept, newest
// first, for that one-frame lag.
struct OamAnchor {
    std::int16_t sx = 0;
    std::int16_t sy = 0;
    bool valid = false;
    std::uint8_t raw_y = 0;   // attr0 & 0xFF in gOamData when latched
    std::uint16_t raw_x = 0;  // attr1 & 0x1FF
};
OamAnchor g_work_anchors[128]{};
OamAnchor g_latched_anchors[2][128]{};
int g_latched_newest = 0;

void stamp_anchors(const gba::GbaBus* b, int sx, int sy, std::uint32_t frame_ptr) {
    std::uint16_t part_count = 0;
    if (!guest_read16(b, frame_ptr, part_count)) return;
    const int prev = r8(b->iwram_ptr() + (kNextOamSlot - kIwramBase));
    if (part_count == 0 || prev + static_cast<int>(part_count) > 128) return;
    const std::int16_t ax = static_cast<std::int16_t>(std::clamp(sx, -2048, 2048));
    const std::int16_t ay = static_cast<std::int16_t>(std::clamp(sy, -2048, 2048));
    for (int i = 0; i < static_cast<int>(part_count); ++i)
        g_work_anchors[prev + i] = {ax, ay, true};
}

// Observation-only entry hooks (return 0 so the native recompiled functions run).
int on_reset_free_oam(std::uint32_t, int, ArmCpuState*) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!b) return 0;
    const int used = std::min<int>(r8(iwram_at(b, kNextOamSlot)), 128);
    for (int i = used; i < 128; ++i) g_work_anchors[i].valid = false;
    const std::uint8_t* oam = iwram_at(b, kOamData);
    for (int i = 0; i < used; ++i) {
        g_work_anchors[i].raw_y = static_cast<std::uint8_t>(r16(oam + i * 8) & 0xFFu);
        g_work_anchors[i].raw_x = static_cast<std::uint16_t>(r16(oam + i * 8 + 2) & 0x1FFu);
    }
    g_latched_newest ^= 1;
    std::memcpy(g_latched_anchors[g_latched_newest], g_work_anchors, sizeof(g_work_anchors));
    std::memset(g_work_anchors, 0, sizeof(g_work_anchors));
    return 0;
}

int on_sprite_draw(std::uint32_t, int, ArmCpuState*) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!b) return 0;
    const std::uint8_t* sp = iwram_at(b, kCurrentSprite);
    const std::uint8_t props = r8(sp + 0x34u);
    if (props & 0x20u) return 0;  // SP_ABSOLUTE_POSITION: screen-space UI
    const std::uint32_t p_oam = r32(sp + 0x18u);
    const std::uint16_t anim = r16(sp + 0x16u);
    std::uint32_t p_frame = 0;
    if (!guest_read32(b, p_oam + static_cast<std::uint32_t>(anim) * 8u, p_frame)) return 0;
    const int bg_x = r16(iwram_at(b, kBg1XPosition));
    const int bg_y = r16(iwram_at(b, kBg1YPosition));
    const int sp_x = r16(sp + 0x04u);
    const int sp_y = r16(sp + 0x02u);
    stamp_anchors(b, (sp_x >> 2) - (bg_x >> 2), (sp_y >> 2) - (bg_y >> 2), p_frame);
    return 0;
}

int on_projectile_draw(std::uint32_t, int, ArmCpuState*) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!b) return 0;
    const std::uint8_t* pr = iwram_at(b, kCurrentProjectile);
    const std::uint32_t p_oam = r32(pr + 0x04u);
    const std::uint16_t anim = r16(pr + 0x0Cu);
    std::uint32_t p_frame = 0;
    if (!guest_read32(b, p_oam + static_cast<std::uint32_t>(anim) * 8u, p_frame)) return 0;
    const int bg_x = r16(iwram_at(b, kBg1XPosition));
    const int bg_y = r16(iwram_at(b, kBg1YPosition));
    const int px = r16(pr + 0x0Au);
    const int py = r16(pr + 0x08u);
    stamp_anchors(b, (px >> 2) - (bg_x >> 2), (py >> 2) - (bg_y >> 2), p_frame);
    return 0;
}

int on_particle_draw(std::uint32_t, int, ArmCpuState*) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!b) return 0;
    const std::uint8_t* pt = iwram_at(b, kCurrentParticle);
    if (r8(pt) & 0x40u) return 0;  // PARTICLE_STATUS_ABSOLUTE_POSITION
    const std::uint32_t p_frame = r32(iwram_at(b, kCurrentParticleOamPtr));
    const int bg_x = r16(iwram_at(b, kBg1XPosition));
    const int bg_y = r16(iwram_at(b, kBg1YPosition));
    const int px = r16(pt + 0x0Au);
    const int py = r16(pt + 0x08u);
    stamp_anchors(b, (px >> 2) - (bg_x >> 2), (py >> 2) - (bg_y >> 2), p_frame);
    return 0;
}

int world_obj_xy_provider(int oam_index, int raw_x, int raw_y, int* out_x, int* out_y) {
    if (oam_index < 0 || oam_index >= 128 || !out_x || !out_y) return 0;
    const OamAnchor* match = nullptr;
    for (int age = 0; age < 2 && !match; ++age) {
        const OamAnchor& c = g_latched_anchors[g_latched_newest ^ age][oam_index];
        if (c.valid && c.raw_y == (raw_y & 0xFF) && c.raw_x == (raw_x & 0x1FF)) match = &c;
    }
    if (!match) return 0;
    const OamAnchor& a = *match;
    // Unwrap 9-bit X and 8-bit Y to the exact signed coordinate nearest anchor.
    int dx9 = (raw_x - (static_cast<int>(a.sx) & 0x1FF)) & 0x1FF;
    if (dx9 >= 256) dx9 -= 512;
    const int dy8 = static_cast<int>(static_cast<std::int8_t>(
        static_cast<std::uint8_t>(raw_y - (static_cast<int>(a.sy) & 0xFF))));
    *out_x = static_cast<int>(a.sx) + dx9;
    *out_y = static_cast<int>(a.sy) + dy8;
    return 1;
}

// Extra draw-distance margins in subpixels (4 per pixel) for the active view.
inline void active_margins_subpx(int& left, int& right, int& vert) {
    const bool wide = g_ws_active != 0u;
    // +16px slack past the visible side & vertical margins so wide/tall sprites
    // and shots enter cleanly without popping in (1.25x zoom adds 20px top/bottom).
    left = (wide && g_ws_extra_left > 0u) ? static_cast<int>(g_ws_extra_left + 16u) * 4 : 0;
    right = (wide && g_ws_extra_right > 0u) ? static_cast<int>(g_ws_extra_right + 16u) * 4 : 0;
    vert = (g_mode.load(std::memory_order_relaxed) == kMfZoom125) ? ((20 + 16) * 4) : 0;
}

// Native replacement for SpriteCheckOnScreen (0x0800F568).
// Mirrors refs/mf/src/sprite.c:SpriteCheckOnScreen with dynamic wide/zoom margins.
int on_sprite_check_on_screen(std::uint32_t, int, ArmCpuState* cpu) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!cpu || !b) return 0;

    std::uint8_t* sp = iwram_at(b, kCurrentSprite);
    const std::uint8_t props = r8(sp + 0x34u);
    if (props & 0x20u) {  // SP_ABSOLUTE_POSITION
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    const int bg_y = r16(iwram_at(b, kBg1YPosition));
    const int bg_x = r16(iwram_at(b, kBg1XPosition));
    const int sp_y = r16(sp + 0x02u);
    const int sp_x = r16(sp + 0x04u);
    const int draw_top = static_cast<int>(r8(sp + 0x27u)) * 4;
    const int draw_bot = static_cast<int>(r8(sp + 0x28u)) * 4;
    const int draw_h   = static_cast<int>(r8(sp + 0x29u)) * 4;

    int extra_l = 0, extra_r = 0, extra_v = 0;
    active_margins_subpx(extra_l, extra_r, extra_v);

    // Stock: bgY - drawBottom < spY < bgY + drawTop + 0x280 (640 subpx = 160px)
    //        bgX - drawH      < spX < bgX + drawH   + 0x3C0 (960 subpx = 240px)
    const int y_min = bg_y - draw_bot - extra_v;
    const int y_max = bg_y + draw_top + 0x280 + extra_v;
    const int x_min = bg_x - draw_h - extra_l;
    const int x_max = bg_x + draw_h + 0x3C0 + extra_r;

    std::uint16_t status = r16(sp);
    if (x_min < sp_x && sp_x < x_max && y_min < sp_y && sp_y < y_max) {
        w16(sp, static_cast<std::uint16_t>(status | 0x0002u));  // SPRITE_STATUS_ONSCREEN
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    status = static_cast<std::uint16_t>(status & ~0x0002u);
    w16(sp, status);

    if (props & 0x04u) {  // SP_KILL_OFF_SCREEN
        // Stock kill box: [-9 blocks .. +19 blocks] Y, [-9 blocks .. +24 blocks] X.
        const int kill_y_min = bg_y - (9 * 64) - extra_v;
        const int kill_y_max = bg_y + (19 * 64) + extra_v;
        const int kill_x_min = bg_x - (9 * 64) - extra_l;
        const int kill_x_max = bg_x + (24 * 64) + extra_r;
        if (sp_x <= kill_x_min || sp_x >= kill_x_max ||
            sp_y <= kill_y_min || sp_y >= kill_y_max) {
            w16(sp, 0);
        }
    }

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// Native replacement for ProjectileCheckOnScreen (0x08081BF8).
// Mirrors refs/mf/src/projectile.c:ProjectileCheckOnScreen with dynamic wide/zoom margins.
int on_projectile_check_on_screen(std::uint32_t, int, ArmCpuState* cpu) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!cpu || !b) return 0;

    std::uint8_t* pr = iwram_at(b, kCurrentProjectile);
    std::uint8_t status = r8(pr);
    if (!(status & 0x01u)) {  // PROJ_STATUS_EXISTS
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    const int bg_y = r16(iwram_at(b, kBg1YPosition));
    const int bg_x = r16(iwram_at(b, kBg1XPosition));
    const int py   = r16(pr + 0x08u);
    const int px   = r16(pr + 0x0Au);
    const int dy   = static_cast<int>(r8(pr + 0x14u)) * 4;
    const int dx   = static_cast<int>(r8(pr + 0x15u)) * 4;

    int extra_l = 0, extra_r = 0, extra_v = 0;
    active_margins_subpx(extra_l, extra_r, extra_v);

    const int y_min = bg_y - dy - extra_v;
    const int y_max = bg_y + dy + 0x280 + extra_v;
    const int x_min = bg_x - dx - extra_l;
    const int x_max = bg_x + dx + 0x3C0 + extra_r;

    if (x_min < px && px < x_max && y_min < py && py < y_max) {
        w8(pr, static_cast<std::uint8_t>(status | 0x02u));  // PROJ_STATUS_ON_SCREEN
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    status = static_cast<std::uint8_t>(status & ~0x02u);
    w8(pr, status);

    if (r8(pr + 0x0Fu) > 15u) {  // PROJ_IS_BOMB_OR_FLAKE (type >= 16)
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    const std::uint8_t* samus = iwram_at(b, kSamusData);
    const int samus_x = r16(samus + 0x16u);
    const int samus_y = static_cast<std::uint16_t>(r16(samus + 0x18u) - 0x48u);
    const int dist_y = py > samus_y ? (py - samus_y) : (samus_y - py);
    const int dist_x = px > samus_x ? (px - samus_x) : (samus_x - px);

    // Stock despawn: y > 192px (0x300), x > 160px (0x280). Widen so shots can
    // cross the full widescreen/zoomed viewport before despawning.
    const int max_y = 0x300 + extra_v;
    const int max_x = 0x280 + std::max(extra_l, extra_r) * 2;
    if (dist_y > max_y || dist_x > max_x) w8(pr, 0);

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// Native replacement for ParticleCheckOnScreen (0x08072E50).
// Mirrors refs/mf/src/particle.c:ParticleCheckOnScreen with dynamic wide/zoom margins.
int on_particle_check_on_screen(std::uint32_t, int, ArmCpuState* cpu) {
    gba::GbaBus* b = gbarecomp::active_bus();
    if (!cpu || !b) return 0;

    std::uint8_t* pt = iwram_at(b, kCurrentParticle);
    const std::uint8_t status = r8(pt);
    if (status & 0x40u) {  // PARTICLE_STATUS_ABSOLUTE_POSITION
        w8(pt, static_cast<std::uint8_t>(status | 0x02u));
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    const int bg_y = r16(iwram_at(b, kBg1YPosition));
    const int bg_x = r16(iwram_at(b, kBg1XPosition));
    const int py   = r16(pt + 0x08u);
    const int px   = r16(pt + 0x0Au);

    int extra_l = 0, extra_r = 0, extra_v = 0;
    active_margins_subpx(extra_l, extra_r, extra_v);

    // Stock: [-2 blocks .. +12 blocks] Y, [-2 blocks .. +17 blocks] X.
    const int y_min = bg_y - 0x80 - extra_v;
    const int y_max = bg_y + 0x300 + extra_v;
    const int x_min = bg_x - 0x80 - extra_l;
    const int x_max = bg_x + 0x440 + extra_r;

    if (x_min < px && px < x_max && y_min < py && py < y_max) {
        w8(pt, static_cast<std::uint8_t>(status | 0x02u));
    } else if (status & 0x10u) {  // PARTICLE_STATUS_LIVE_OFF_SCREEN
        w8(pt, static_cast<std::uint8_t>(status & ~0x02u));
    } else {
        w8(pt, 0);
    }

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

}  // namespace

void mf_zoom_init(const char* config_path) {
    g_config_path = config_path ? config_path : "";
    g_mode = g_config_path.empty() ? kMfZoomOff : read_mode();
}

int mf_zoom_get() { return g_mode.load(std::memory_order_relaxed); }

void mf_zoom_set(int mode) {
    g_mode = mode >= kMfZoomOff && mode < kMfZoomCount ? mode : kMfZoomOff;
}

int mf_zoom_view_percent() {
    return g_mode.load(std::memory_order_relaxed) == kMfZoom125 ? 125 : 100;
}

void mf_zoom_install_hooks(const std::uint8_t* rom, std::size_t size) {
    if (!g_config_path.empty()) g_mode = read_mode();
    if (!rom || size < 0x100000u) return;

    const bool sprite_ok =
        rom16(rom, size, kSpriteCheckEntry) == kThumbPushR4R7Lr &&
        rom32(rom, size, 0x0800F618u) == kCurrentSprite;
    const bool proj_ok =
        rom16(rom, size, kProjectileCheckEntry) == kThumbPushR4R7Lr &&
        rom32(rom, size, 0x08081C8Cu) == kCurrentProjectile;
    const bool part_ok =
        rom16(rom, size, kParticleCheckEntry) == kThumbPushR4R7Lr &&
        rom32(rom, size, 0x08072E6Cu) == kCurrentParticle;
    const bool oam_reset_ok =
        rom16(rom, size, kResetFreeOamEntry) == kThumbPushLr &&
        rom32(rom, size, 0x08000B0Cu) == kNextOamSlot;
    const bool oam_sprite_ok =
        rom16(rom, size, kSpriteDrawEntry) == kThumbPushR4R7Lr &&
        rom32(rom, size, 0x0800EED8u) == kCurrentSprite;
    const bool oam_proj_ok =
        rom16(rom, size, kProjectileDrawEntry) == kThumbPushR4R7Lr &&
        rom32(rom, size, 0x08081BD4u) == kCurrentProjectile;
    const bool oam_part_ok =
        rom16(rom, size, kParticleDrawEntry) == kThumbPushR4R7Lr &&
        rom32(rom, size, 0x08072F34u) == kCurrentParticle;

    if (!g_hooks_registered) {
        if (sprite_ok)
            gba_mod_register_function_entry_plugin("mf-cull-sprite", kSpriteCheckEntry, 1,
                                                   &on_sprite_check_on_screen);
        if (proj_ok)
            gba_mod_register_function_entry_plugin("mf-cull-projectile", kProjectileCheckEntry, 1,
                                                   &on_projectile_check_on_screen);
        if (part_ok)
            gba_mod_register_function_entry_plugin("mf-cull-particle", kParticleCheckEntry, 1,
                                                   &on_particle_check_on_screen);
        if (oam_reset_ok)
            gba_mod_register_function_entry_plugin("mf-oam-reset", kResetFreeOamEntry, 1,
                                                   &on_reset_free_oam);
        if (oam_sprite_ok)
            gba_mod_register_function_entry_plugin("mf-oam-sprite", kSpriteDrawEntry, 1,
                                                   &on_sprite_draw);
        if (oam_proj_ok)
            gba_mod_register_function_entry_plugin("mf-oam-proj", kProjectileDrawEntry, 1,
                                                   &on_projectile_draw);
        if (oam_part_ok)
            gba_mod_register_function_entry_plugin("mf-oam-part", kParticleDrawEntry, 1,
                                                   &on_particle_draw);
        g_hooks_registered = true;
    }
    if (sprite_ok) gba_mod_set_function_hook_enabled("mf-cull-sprite", 1);
    if (proj_ok) gba_mod_set_function_hook_enabled("mf-cull-projectile", 1);
    if (part_ok) gba_mod_set_function_hook_enabled("mf-cull-particle", 1);
    if (oam_reset_ok) {
        std::memset(g_work_anchors, 0, sizeof(g_work_anchors));
        std::memset(g_latched_anchors, 0, sizeof(g_latched_anchors));
        gba_mod_set_function_hook_enabled("mf-oam-reset", 1);
        if (oam_sprite_ok) gba_mod_set_function_hook_enabled("mf-oam-sprite", 1);
        if (oam_proj_ok) gba_mod_set_function_hook_enabled("mf-oam-proj", 1);
        if (oam_part_ok) gba_mod_set_function_hook_enabled("mf-oam-part", 1);
        gba::g_ws_obj_world_xy_provider = &world_obj_xy_provider;
    }

    std::fprintf(stderr,
                 "cull hooks (native, 0 ROM writes): zoom=%s sprite=%s proj=%s particle=%s oam_unwrap=%s\n",
                 g_mode == kMfZoom125 ? "1.25x" : "off",
                 sprite_ok ? "ok" : "skipped",
                 proj_ok ? "ok" : "skipped",
                 part_ok ? "ok" : "skipped",
                 (oam_reset_ok && oam_sprite_ok) ? "ok" : "skipped");
}

// --- In-game menu (Graphics > Camera zoom) -----------------------------------
namespace {
constexpr const char* kZoomMenuItem = "fusion.camera_zoom";
constexpr const char* kZoomNames[kMfZoomCount] = {"Off", "1.25x"};
const RecompRuntimeUiItem kZoomMenuItems[] = {
    {kZoomMenuItem, "Graphics", "Camera zoom",
     "1.25x: the camera pulls back to show a quarter more of the room in "
     "every direction, with Samus still in the middle. Space the original "
     "screen never showed is filled with the room's own walls. Menus, the "
     "map and cutscenes keep the normal view. Applies live with native "
     "enemy, projectile and particle draw-distance hooks (no restart needed). "
     "Single player only. Also on the launcher's Q.O.L/Extras page.",
     RECOMP_RUNTIME_UI_CHOICE, 0, kMfZoomCount - 1, 1, kZoomNames, kMfZoomCount, nullptr},
};
}  // namespace

const void* mf_zoom_menu_items(std::size_t* count) {
    if (count) *count = std::size(kZoomMenuItems);
    return kZoomMenuItems;
}

int mf_zoom_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kZoomMenuItem) != 0) return 0;
    if (value_out) *value_out = g_mode.load(std::memory_order_relaxed);
    return 1;
}

int mf_zoom_ui_set(const char* key, int value) {
    if (!key || std::strcmp(key, kZoomMenuItem) != 0) return 0;
    if (value < kMfZoomOff || value >= kMfZoomCount) return 1;
    mf_zoom_set(value);
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", "camera_zoom",
                              std::to_string(value).c_str());
    return 1;
}
