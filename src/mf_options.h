#pragma once

#include "recomp_launcher.h"

#include <cstddef>
#include <cstdint>

// Launcher GAME-card Options menu entries. Call once before the launcher with
// the running executable so config.ini resolves next to it.
void mf_options_init(const char* executable);
const RecompLauncherCGameOption* mf_game_options(int* count);

// True by default; disabled when coop_pickup_notifications = 0 in config.ini.
bool mf_coop_pickup_alerts_enabled();

// Audio page levels: Music and Sound effects (config.ini music_volume /
// sfx_volume, 0-100, default 100).
const RecompLauncherCGameVolume* mf_game_volumes(int* count);

// Cheats page toggles: Infinite health / missiles / power bombs and Reveal
// map / items / blocks, Debug menu, Warp keeps progress (config.ini
// infinite_health, infinite_missiles, infinite_power_bombs, reveal_map,
// reveal_items, reveal_blocks, debug_menu, warp_keeps_progress).
const RecompLauncherCGameOption* mf_game_cheats(int* count);

// Launcher name for a ROM that is not the retail USA cartridge (and not a
// co-op capable MARS / Debug image): "US romhack", "Japanese romhack" or
// "Japanese ROM"; nullptr for anything else.
const char* mf_compatibility_rom_label(const std::uint8_t* rom, std::size_t size);
