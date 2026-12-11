// mf_extras.h - Cheats (infinite health / missiles / power bombs, reveal
// map / items / blocks, debug menu, randomizer warp keeps progress) and
// Q.O.L/Extras options (faster doors and elevators, an accurate clock, no
// low-health alarm, instant message text) for solo play.
//
// Everything is done with function-entry hooks on stock code; no ROM bytes
// change. The netplay runner never calls mf_extras_init, so co-op is
// unaffected.
#pragma once

#include <cstddef>
#include <cstdint>

struct MfExtrasOptions {
    bool fast_doors = false;           // door/passage transitions twice as fast
    bool fast_elevators = false;       // elevator rides twice as fast
    bool accurate_clock = false;       // in-game clock: 60 frames = 1 second
    bool no_low_health_alarm = false;  // silence the low-energy beeping
    bool fast_text = false;            // message text always at full speed
    bool map_stats = false;            // map shows the clock and tank counts
};

// Called from mf_solo_rom_init. Reads the saved cheat toggles from
// config.ini and installs the hooks the options need.
void mf_extras_init(const std::uint8_t* rom, std::size_t size,
                    const char* config_path, const MfExtrasOptions& options);

// In-game menu entries (Cheats > Infinite health / missiles / power bombs,
// Reveal map / items / blocks).
const void* mf_extras_menu_items(std::size_t* count);
int mf_extras_ui_get(const char* key, int* value_out);
int mf_extras_ui_set(const char* key, int value);
int mf_extras_ui_enabled(const char* key);

// config.ini keys of the cheats (infinite_health, infinite_missiles,
// infinite_power_bombs, reveal_map, reveal_items, reveal_blocks); shared with
// the launcher's Cheats page.
bool mf_extras_cheat_read(const char* config_path, const char* key);
