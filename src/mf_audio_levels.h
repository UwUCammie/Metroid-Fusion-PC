// mf_audio_levels.h - separate Music and Sound effects volume levels.
//
// Two levels (0-100, default 100) stored in config.ini [MetroidFusion] as
// music_volume / sfx_volume. The launcher's Audio page edits them before the
// game starts (mf_options.cpp); the in-game menu's Audio section changes them
// while playing. The mixing itself is mf_music_set_mix_volumes (solo only).
#pragma once

#include <cstddef>

// Called from mf_solo_rom_init: reads the saved levels and applies them.
void mf_audio_levels_init(const char* config_path);

// In-game menu entries (Audio > Now playing / Music volume / Sound effects
// volume).
const void* mf_audio_levels_menu_items(std::size_t* count);
int mf_audio_levels_ui_get(const char* key, int* value_out);
int mf_audio_levels_ui_get_text(const char* key, char* buf, std::size_t len);
int mf_audio_levels_ui_set(const char* key, int value);
int mf_audio_levels_ui_enabled(const char* key);

// config.ini access (key = music_volume / sfx_volume; missing = 100).
int mf_audio_level_read(const char* config_path, const char* key);
void mf_audio_level_write(const char* config_path, const char* key, int value);
