#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gba { class GbaBus; }
class MfSkinPack;

inline constexpr unsigned mf_samus_graphics_offset = 0x129c;
// gSamusData.weaponHighlighted (bit 0: missiles armed, so the arm cannon is
// drawn open).
inline constexpr unsigned mf_samus_weapon_highlight_offset = 0x124c;

// Whether a full-body frame hides the game's arm cannon right now: always for
// hide_arm_cannon, except that armed_cannon frames show the game's open cannon
// while missiles are armed.
inline bool mf_skin_hides_cannon(bool hide_arm_cannon, bool armed_cannon,
                                 const unsigned char* iwram) {
    if (!hide_arm_cannon) return false;
    return !(armed_cannon && iwram && (iwram[mf_samus_weapon_highlight_offset] & 1u));
}
// gSamusPalette (iwram): the suit colours before any screen fade.
inline constexpr unsigned mf_samus_palette_offset = 0x4d28;
using MfSamusTiles = std::array<std::uint8_t, 128 * 32>;

void mf_skin_begin_rom(const std::uint8_t* rom, std::size_t size);
// The SA-X's cartridge Samus look (config.ini sax_cartridge_look): without a
// full-body sax.mfs the SA-X keeps its own sprite unless this is on, which
// draws it as the cartridge Samus in SA-X colours. Set before mf_skin_begin_rom.
void mf_skin_set_sax_cartridge_look(bool on);
void mf_skin_invalidate_cache();
// Solo: turns the beta life bar overlay on or off (after mf_skin_begin_rom).
void mf_skin_set_beta_hud(bool enabled);
unsigned mf_skin_rom_index_build_count();
void mf_samus_tiles(const gba::GbaBus& bus, MfSamusTiles& tiles,
                    const MfSkinPack& pack, const std::uint8_t* live_tiles = nullptr);
void mf_samus_hires_tiles(const gba::GbaBus& bus, std::vector<std::uint8_t>& hires_tiles,
                          const MfSkinPack& pack, const std::uint8_t* live_tiles = nullptr);
// Replaces each 16-colour bank of `source` that is a stock Samus palette with
// the pack's colours. `unfaded` is the game's own copy of the palette before
// fades (gSamusPalette); when given, banks that the game is fading (pause,
// doors, navigation rooms) get the pack's colours faded the same way.
void mf_samus_palettes(const gba::GbaBus& bus, const MfSkinPack& pack,
                       const std::uint8_t* source, std::uint8_t* output, unsigned banks,
                       const std::uint8_t* unfaded = nullptr);
// Applies the fade that turns `from` into `to` (16 colours each) to `colours`,
// writing `out`. False when `to` is not a fade of `from` toward black or white.
bool mf_fade_palette_like(const std::uint8_t* from, const std::uint8_t* to,
                          const std::uint8_t* colours, std::uint8_t* out);
