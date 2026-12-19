// mf_prologue.h - the playable opening for a new file.
//
// When a new file would play the stock new-file intro cutscene, the game
// instead loads the original, unmodified Sector 1 room 0 (its own native X
// parasites, no injected sprites): play as Samus; as soon as any X parasite
// touches her, the screen fades out and the stock new-file intro cutscene
// plays from the start, followed by the normal save, station briefing and
// Main Deck start.
//
// Start during the prologue still skips it (and the intro) when
// skip_new_game_intro is on.
#pragma once

#include <cstddef>
#include <cstdint>

void mf_prologue_init(const std::uint8_t* rom, std::size_t size,
                      bool intro_supported, bool skip_intro);

// True while the prologue owns the current game state (including its fades
// and hand-off). Other systems (e.g. the roaming SA-X) stay dormant then.
bool mf_prologue_active();
