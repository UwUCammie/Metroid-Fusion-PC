// mf_audio_levels.cpp - separate Music and Sound effects volume levels
// (see mf_audio_levels.h).

#include "mf_audio_levels.h"

#include "launcher_ini.h"
#include "recomp_runtime_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

extern "C" void mf_music_set_mix_volumes(int music, int sfx);
extern "C" int mf_music_now_playing(int* out_ids, int max_players);
extern "C" const char* mf_music_track_name(int index);
extern "C" const char* mf_music_track_path(int index);
extern "C" int mf_music_replacements_enabled(void);
extern "C" void mf_music_set_replacements_enabled(int enabled);

namespace {

constexpr const char* kMusicKey = "music_volume";
constexpr const char* kSfxKey = "sfx_volume";
constexpr const char* kMusicItem = "fusion.music_volume";
constexpr const char* kSfxItem = "fusion.sfx_volume";
constexpr const char* kNowPlayingItem = "fusion.now_playing";
constexpr const char* kCustomMusicItem = "fusion.custom_music";

std::string g_config_path;
bool g_active = false;   // solo run (the levels only apply there)
int g_music = 100, g_sfx = 100;

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

void apply() { mf_music_set_mix_volumes(g_music, g_sfx); }

const RecompRuntimeUiItem kMenuItems[] = {
    {kNowPlayingItem, "Audio", "Now playing",
     "The song the game is playing right now, marked when your replacement "
     "is loaded for it. Read-only.",
     RECOMP_RUNTIME_UI_TEXT, 0, 0, 0, nullptr, 0, nullptr},
    {kMusicItem, "Audio", "Music volume",
     "Volume of the music, separately from sound effects. Also on the "
     "launcher's Audio page.",
     RECOMP_RUNTIME_UI_INT, 0, 100, 5, nullptr, 0, nullptr},
    {kSfxItem, "Audio", "Sound effects volume",
     "Volume of sound effects, separately from the music. Also on the "
     "launcher's Audio page.",
     RECOMP_RUNTIME_UI_INT, 0, 100, 5, nullptr, 0, nullptr},
    {kCustomMusicItem, "Audio", "Custom music",
     "Plays the replacement songs and sound effects added under Custom "
     "Music/SFX in the launcher. Unchecked, the game plays its own music "
     "and sound effects while your files stay configured, ready to come "
     "back without adding them again.",
     RECOMP_RUNTIME_UI_BOOL, 0, 0, 0, nullptr, 0, nullptr},
};

}  // namespace

int mf_audio_level_read(const char* config_path, const char* key) {
    if (!config_path || !config_path[0]) return 100;
    std::ifstream file(config_path);
    std::string line;
    bool in_section = false;
    while (std::getline(file, line)) {
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            in_section = line == "[MetroidFusion]";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos || trim(line.substr(0, eq)) != key) continue;
        const std::string value = trim(line.substr(eq + 1));
        if (value.empty()) return 100;
        return std::clamp(std::atoi(value.c_str()), 0, 100);
    }
    return 100;
}

void mf_audio_level_write(const char* config_path, const char* key, int value) {
    if (!config_path || !config_path[0]) return;
    const std::string v = std::to_string(std::clamp(value, 0, 100));
    launcher_ini_kv_write(config_path, "MetroidFusion", key, v.c_str());
}

void mf_audio_levels_init(const char* config_path) {
    g_config_path = config_path ? config_path : "";
    g_music = mf_audio_level_read(g_config_path.c_str(), kMusicKey);
    g_sfx = mf_audio_level_read(g_config_path.c_str(), kSfxKey);
    g_active = true;
    apply();
}

const void* mf_audio_levels_menu_items(std::size_t* count) {
    if (count) *count = sizeof(kMenuItems) / sizeof(kMenuItems[0]);
    return kMenuItems;
}

int mf_audio_levels_ui_get(const char* key, int* value_out) {
    if (!key) return 0;
    if (!std::strcmp(key, kCustomMusicItem)) {
        if (value_out) *value_out = mf_music_replacements_enabled() ? 1 : 0;
        return 1;
    }
    int* level = !std::strcmp(key, kMusicItem) ? &g_music
               : !std::strcmp(key, kSfxItem)   ? &g_sfx
                                               : nullptr;
    if (!level) return 0;
    if (value_out) *value_out = *level;
    return 1;
}

int mf_audio_levels_ui_get_text(const char* key, char* buf, std::size_t len) {
    if (!key || !buf || !len || std::strcmp(key, kNowPlayingItem)) return 0;
    int ids[8] = {};
    const int n = mf_music_now_playing(ids, 8);
    int id = -1;
    for (int i = 0; i < n && id < 0; ++i)
        if (ids[i] >= 0 && ids[i] < 100) id = ids[i];  // a song first
    for (int i = 0; i < n && id < 0; ++i)
        if (ids[i] >= 0) id = ids[i];  // then a sound effect/jingle
    if (id < 0) {
        std::snprintf(buf, len, "-- silence --");
        return 1;
    }
    const char* name = mf_music_track_name(id);
    const char* path = mf_music_track_path(id);
    std::snprintf(buf, len, "%s%s", name ? name : "Unknown",
                  path && path[0] ? " (custom)" : "");
    return 1;
}

int mf_audio_levels_ui_set(const char* key, int value) {
    if (!key) return 0;
    if (!std::strcmp(key, kCustomMusicItem)) {
        if (!g_active) return 1;
        mf_music_set_replacements_enabled(value != 0);
        return 1;
    }
    const bool music = !std::strcmp(key, kMusicItem);
    if (!music && std::strcmp(key, kSfxItem) != 0) return 0;
    if (!g_active) return 1;
    int& level = music ? g_music : g_sfx;
    level = std::clamp(value, 0, 100);
    mf_audio_level_write(g_config_path.c_str(), music ? kMusicKey : kSfxKey, level);
    apply();
    return 1;
}

int mf_audio_levels_ui_enabled(const char* key) {
    if (key && (!std::strcmp(key, kMusicItem) || !std::strcmp(key, kSfxItem) ||
                !std::strcmp(key, kCustomMusicItem)))
        return g_active ? 1 : 0;
    return 1;
}
