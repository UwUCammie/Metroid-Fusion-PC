// mf_music.h - Metroid Fusion custom music and sound effect replacements.
//
// The launcher owns a per-sound list backed by music.ini next to the EXE. The
// runtime playback overlay reads the same list, decodes the selected OGG Vorbis
// or MP3 files, and mixes them over the emulated GBA stream while muting the original
// sound on its music player. Ids follow sSoundDataEntries: 0-99 are songs,
// 100-744 sound effects (see mf_sound_catalog.h for names and categories).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mf_sound_catalog.h"

#ifdef __cplusplus
extern "C" {
#endif

// Number of replaceable sounds (every sSoundDataEntries slot).
#define MF_MUSIC_TRACK_COUNT MF_SOUND_COUNT

// Launcher provider (opaque RecompLauncherCMusic*). Returns NULL only if the
// table could not be initialised.
const void* mf_music_launcher_provider(void);

// Read/refresh music.ini. Safe to call repeatedly.
void mf_music_reload(void);

int mf_music_track_count(void);
const char* mf_music_track_name(int index);
const char* mf_music_track_path(int index);

// Set (or clear, with NULL/"") a replacement and persist music.ini.
void mf_music_set_track_path(int index, const char* path);

// Master switch for the whole replacement set (music.ini [Options] enabled,
// on by default). Off plays the cartridge's own music and sound effects while
// every configured replacement stays in the list and in music.ini, ready to
// come back when it is turned on again.
int mf_music_replacements_enabled(void);
void mf_music_set_replacements_enabled(int enabled);

// Per-track replacement trim (music.ini [MusicTrim]): playback volume
// percent (100 = as recorded, clamped 0-200) and loop range in milliseconds
// (0/0 = whole file). Defaults are volume 100, loop 0/0.
void mf_music_track_trim(int index, int* volume, int* loop_start_ms,
                         int* loop_end_ms);
void mf_music_set_track_trim(int index, int volume, int loop_start_ms,
                             int loop_end_ms);

// Runtime overlay: add the active replacements to the 65536 Hz mono S16
// producer stream and keep the replaced cartridge sounds muted. Safe to call
// from the emulation thread only.
void mf_music_audio_mix(int16_t* samples, size_t frames);

// Local-only netplay overlay (zero guest RAM mutation, safe under rollback).
// `playback_active` returns non-zero only while the executing bus is the local
// player's console on a non-replaying frame.
void mf_music_netplay_begin(int (*playback_active)(void));
void mf_music_netplay_end(void);
void mf_music_netplay_mix(int16_t* samples, size_t frames);
bool mf_music_netplay_filter_active(void);
bool mf_music_netplay_read_fifo_word(uint32_t src_addr, uint32_t* out_word);
uint8_t mf_music_netplay_psg_mute_mask(void);

// Drops all overlay playback state (tests, ROM reloads).
void mf_music_reset_overlay(void);

// Separate music and sound effect levels, 0-100 (100 = as the game plays
// them). Applied to the cartridge's own sounds and to replacements. Solo play
// only, like the rest of the overlay: netplay keeps untouched guest audio.
void mf_music_set_mix_volumes(int music, int sfx);

// Sound id detected on each of the eight music players (-1 = silent), for
// the in-game Audio menu's "Now playing" readout. Copies at most
// max_players entries and returns how many were written.
int mf_music_now_playing(int* out_ids, int max_players);

#ifdef __cplusplus
}
#endif
