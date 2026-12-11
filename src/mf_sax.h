// mf_sax.h - optional "Roaming SA-X" for solo play.
//
// When enabled, the game's own Sector 5 (ARC) SA-X roams the sector map and
// is met when you walk into the room it has reached. Entering its room plays
// the SA-X appearance theme; once it spots you it chases you from room to room
// through doors, and you lose it by putting enough distance (or rooms) between
// you. It never shows up on its own in boss, save, recharge or Navigation
// rooms, but it can follow you into one. An optional heart monitor on the HUD
// shows how close it is.
//
// With the Wave Beam it can be fought by the SA-X boss's rules (charged shots,
// Screw Attack / Speed Booster contact). Beaten, it kneels, turns into its
// core-X and flies away; after nine kills on a save file it stops hunting you.
#pragma once

#include <cstddef>
#include <cstdint>

// Checks the ROM layout and installs the hooks when `roaming` is on.
// `frequency`: 0 rare, 1 normal, 2 frequent, 3 relentless. `monitor` draws the
// heart monitor next to the minimap. `story_gate` (the retail game) keeps it
// away until the Main Deck elevator cutscene where the SA-X first appears.
// `map_icon` marks where it is on the pause screen map with the file select
// screen's Samus helmet.
// Solo only: the netplay runner never calls this, so co-op is unaffected.
void mf_sax_init(const std::uint8_t* rom, std::size_t size, bool roaming,
                 int frequency = 1, bool monitor = true, bool story_gate = false,
                 bool map_icon = true);

// True while the roaming SA-X is riding an elevator into Samus's room
// (the glide onto the pad after she steps off): the skin layer draws the
// front-facing elevator frame then, and the pad follows it. False when
// roaming is off or no ride is in progress.
bool mf_sax_elevator_riding();
