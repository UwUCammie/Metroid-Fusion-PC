// mf_options.cpp - launcher GAME-card Options menu for Metroid Fusion.
//
// The launcher owns the checkbox UI; this host owns the values and persists
// them in config.ini [MetroidFusion]. The runtime reads the same file at boot
// (mf_solo_rom_init), so changes apply when the game starts. No ROM file is
// modified.

#include "mf_options.h"

#include "launcher_ini.h"
#include "mf_music.h"
#include "../gbarecomp/src/gba/sha1.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::string g_config_path;

std::string trim(std::string s) {
    std::size_t first = 0;
    while (first < s.size() && std::isspace(static_cast<unsigned char>(s[first])))
        ++first;
    std::size_t last = s.size();
    while (last > first && std::isspace(static_cast<unsigned char>(s[last - 1])))
        --last;
    return s.substr(first, last - first);
}

bool read_option_default(const char* key, bool default_value) {
    if (g_config_path.empty()) return default_value;
    std::ifstream file(g_config_path);
    if (!file) return default_value;
    bool in_section = false;
    bool found = false;
    bool result = default_value;
    std::string line;
    while (std::getline(file, line)) {
        line = trim(line);
        // Older configs (and PowerShell writes) may carry a UTF-8 BOM.
        if (line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            const auto end = line.find(']');
            in_section = end != std::string::npos &&
                         trim(line.substr(1, end - 1)) == "MetroidFusion";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (trim(line.substr(0, eq)) == key) {
            const std::string val = trim(line.substr(eq + 1));
            found = true;
            result = (val == "1");
        }
    }
    return found ? result : default_value;
}

bool read_option(const char* key) {
    return read_option_default(key, false);
}

// An integer option (0-100), `fallback` when missing.
int read_level(const char* key, int fallback) {
    if (g_config_path.empty()) return fallback;
    std::ifstream file(g_config_path);
    if (!file) return fallback;
    bool in_section = false;
    std::string line;
    while (std::getline(file, line)) {
        line = trim(line);
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            const auto end = line.find(']');
            in_section = end != std::string::npos &&
                         trim(line.substr(1, end - 1)) == "MetroidFusion";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos || trim(line.substr(0, eq)) != key) continue;
        const std::string value = trim(line.substr(eq + 1));
        if (value.empty() || !std::isdigit(static_cast<unsigned char>(value[0]))) return fallback;
        return std::clamp(std::atoi(value.c_str()), 0, 100);
    }
    return fallback;
}

void write_level(const char* key, int value) {
    if (g_config_path.empty()) return;
    const std::string v = std::to_string(std::clamp(value, 0, 100));
    launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", key, v.c_str());
}

void write_option(const char* key, int value) {
    if (g_config_path.empty()) return;
    launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", key,
                          value ? "1" : "0");
}

// A string value, empty when missing.
std::string read_string(const char* key) {
    if (g_config_path.empty()) return {};
    std::ifstream file(g_config_path);
    if (!file) return {};
    bool in_section = false;
    std::string line, result;
    while (std::getline(file, line)) {
        line = trim(line);
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            const auto end = line.find(']');
            in_section = end != std::string::npos &&
                         trim(line.substr(1, end - 1)) == "MetroidFusion";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq != std::string::npos && trim(line.substr(0, eq)) == key)
            result = trim(line.substr(eq + 1));
    }
    return result;
}

int get_no_freeze() { return read_option("no_item_freeze") ? 1 : 0; }
void set_no_freeze(int value) { write_option("no_item_freeze", value); }
int get_skip_intro() { return read_option("skip_new_game_intro") ? 1 : 0; }
void set_skip_intro(int value) { write_option("skip_new_game_intro", value); }
int get_roaming_sax() { return read_option("roaming_sax") ? 1 : 0; }
void set_roaming_sax(int value) { write_option("roaming_sax", value); }
// The Roaming SA-X dropdown: Off, then sax_frequency 0-3 (rare, normal,
// frequent, relentless). Turning it off keeps the frequency for next time.
constexpr const char* kSaxChoices[] = {"Off", "Rare", "Normal", "Frequent", "Relentless"};
int get_sax_choice() {
    return get_roaming_sax() ? 1 + std::clamp(read_level("sax_frequency", 1), 0, 3) : 0;
}
void set_sax_choice(int value) {
    set_roaming_sax(value > 0);
    if (value > 0) write_level("sax_frequency", std::clamp(value - 1, 0, 3));
}
int get_sax_monitor() { return read_level("sax_monitor", 1) ? 1 : 0; }
void set_sax_monitor(int value) { write_option("sax_monitor", value); }
int get_sax_map_icon() { return read_level("sax_map_icon", 1) ? 1 : 0; }
void set_sax_map_icon(int value) { write_option("sax_map_icon", value); }
// The Infection dropdown: Off, Mild, Normal, Severe, Lethal (infection 0-4).
constexpr const char* kInfectionChoices[] = {"Off", "Mild", "Normal", "Severe", "Lethal"};
int get_infection() { return std::clamp(read_level("infection", 0), 0, 4); }
void set_infection(int value) { write_level("infection", std::clamp(value, 0, 4)); }
int get_infection_radar() { return read_level("infection_radar", 1) ? 1 : 0; }
void set_infection_radar(int value) { write_option("infection_radar", value); }
int get_fast_save_loading() { return read_option("fast_save_loading") ? 1 : 0; }
void set_fast_save_loading(int value) { write_option("fast_save_loading", value); }
int get_beta_life_bar() { return read_option("beta_life_bar") ? 1 : 0; }
// HD tile pack: Off, then each folder under hd_packs/ that has a pack.ini
// (mf_hd_pack.cpp reads config key hd_pack). Filled in by mf_options_init.
constexpr int kMaxHdPacks = 15;
std::string g_hd_pack_names[kMaxHdPacks];
const char* g_hd_pack_choices[kMaxHdPacks + 1] = {"Off"};
int g_hd_pack_count = 1;
int get_hd_pack() {
    const std::string name = read_string("hd_pack");
    for (int i = 1; i < g_hd_pack_count; ++i)
        if (g_hd_pack_names[i - 1] == name) return i;
    return 0;
}
void set_hd_pack(int value) {
    if (g_config_path.empty()) return;
    const char* name = value > 0 && value < g_hd_pack_count ? g_hd_pack_choices[value] : "";
    launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", "hd_pack", name);
}
// Camera zoom: config key camera_zoom (0 off, 1 = 1.25x).
constexpr const char* kZoomChoices[] = {"Off", "1.25x"};
int get_camera_zoom() { return std::clamp(read_level("camera_zoom", 0), 0, 1); }
void set_camera_zoom(int value) { write_level("camera_zoom", std::clamp(value, 0, 1)); }
// Lighting 0-3 (mf_lighting.cpp: Off, Subtle, Moody, Retro).
constexpr const char* kLightingChoices[] = {"Off", "Subtle", "Moody", "Retro"};
int get_lighting() { return std::clamp(read_level("lighting", 0), 0, 3); }
void set_lighting(int value) { write_level("lighting", std::clamp(value, 0, 3)); }
void set_beta_life_bar(int value) { write_option("beta_life_bar", value); }
int get_coop_pickup_alerts() {
    return read_option_default("coop_pickup_notifications", true) ? 1 : 0;
}
void set_coop_pickup_alerts(int value) {
    write_option("coop_pickup_notifications", value);
}
int get_item_tracker() { return read_option("item_tracker") ? 1 : 0; }
void set_item_tracker(int value) { write_option("item_tracker", value); }
int get_record_replay() { return read_option_default("record_replay", true) ? 1 : 0; }
void set_record_replay(int value) { write_option("record_replay", value); }
int get_fast_doors() { return read_option("fast_doors") ? 1 : 0; }
void set_fast_doors(int value) { write_option("fast_doors", value); }
int get_fast_elevators() { return read_option("fast_elevators") ? 1 : 0; }
void set_fast_elevators(int value) { write_option("fast_elevators", value); }
int get_fast_text() { return read_option("fast_text") ? 1 : 0; }
void set_fast_text(int value) { write_option("fast_text", value); }
// Gameplay and sound changes (mf_qol.cpp): on unless config.ini sets 0.
#define MF_QOL_OPTION(name, key)                                                  int get_##name() { return read_option_default(key, true) ? 1 : 0; }          void set_##name(int value) { write_option(key, value); }
MF_QOL_OPTION(qol_skip_adam, "qol_skip_adam")
MF_QOL_OPTION(qol_morph_ball_idle, "qol_morph_ball_idle")
MF_QOL_OPTION(qol_charge_spin, "qol_charge_spin")
MF_QOL_OPTION(qol_bomb_jump, "qol_bomb_jump")
MF_QOL_OPTION(qol_landing_momentum, "qol_landing_momentum")
MF_QOL_OPTION(qol_single_wall_jump, "qol_single_wall_jump")
MF_QOL_OPTION(qol_zazabi_weapons, "qol_zazabi_weapons")
MF_QOL_OPTION(qol_normal_beam_charge, "qol_normal_beam_charge")
MF_QOL_OPTION(qol_skip_monologue, "qol_skip_monologue")
#undef MF_QOL_OPTION
int get_accurate_clock() { return read_option("accurate_clock") ? 1 : 0; }
void set_accurate_clock(int value) { write_option("accurate_clock", value); }
int get_map_stats() { return read_option("map_stats") ? 1 : 0; }
void set_map_stats(int value) { write_option("map_stats", value); }
int get_no_low_health_alarm() { return read_option("no_low_health_alarm") ? 1 : 0; }
void set_no_low_health_alarm(int value) { write_option("no_low_health_alarm", value); }
// Custom music/SFX replacements: the master switch lives beside the list in
// music.ini ([Options] enabled), so the files never have to be removed.
int get_custom_music() { return mf_music_replacements_enabled() ? 1 : 0; }
void set_custom_music(int value) { mf_music_set_replacements_enabled(value); }

// Cheats page (also in the in-game menu's Cheats section, mf_extras.cpp).
int get_infinite_health() { return read_option("infinite_health") ? 1 : 0; }
void set_infinite_health(int value) { write_option("infinite_health", value); }
int get_infinite_missiles() { return read_option("infinite_missiles") ? 1 : 0; }
void set_infinite_missiles(int value) { write_option("infinite_missiles", value); }
int get_infinite_power_bombs() { return read_option("infinite_power_bombs") ? 1 : 0; }
void set_infinite_power_bombs(int value) { write_option("infinite_power_bombs", value); }
int get_reveal_map() { return read_option("reveal_map") ? 1 : 0; }
void set_reveal_map(int value) { write_option("reveal_map", value); }
int get_reveal_items() { return read_option("reveal_items") ? 1 : 0; }
void set_reveal_items(int value) { write_option("reveal_items", value); }
int get_reveal_blocks() { return read_option("reveal_blocks") ? 1 : 0; }
void set_reveal_blocks(int value) { write_option("reveal_blocks", value); }
int get_debug_menu() { return read_option("debug_menu") ? 1 : 0; }
void set_debug_menu(int value) { write_option("debug_menu", value); }
int get_warp_keeps_progress() { return read_option("warp_keeps_progress") ? 1 : 0; }
void set_warp_keeps_progress(int value) { write_option("warp_keeps_progress", value); }
int get_charged_shots() { return read_option("charged_shots") ? 1 : 0; }
void set_charged_shots(int value) { write_option("charged_shots", value); }

// Difficulty for new files (difficulty 0-2) and the text language (language
// 0-5, in kLanguageChoices order; mf_language.cpp maps it to the game's).
constexpr const char* kDifficultyChoices[] = {"Easy", "Normal", "Hard"};
int get_difficulty() { return std::clamp(read_level("difficulty", 1), 0, 2); }
void set_difficulty(int value) { write_level("difficulty", std::clamp(value, 0, 2)); }
constexpr const char* kLanguageChoices[] = {"English", "Japanese", "German", "French",
                                            "Italian", "Spanish"};
int get_language() { return std::clamp(read_level("language", 0), 0, 5); }
void set_language(int value) { write_level("language", std::clamp(value, 0, 5)); }

int get_music_volume() { return read_level("music_volume", 100); }
void set_music_volume(int value) { write_level("music_volume", value); }
int get_sfx_volume() { return read_level("sfx_volume", 100); }
void set_sfx_volume(int value) { write_level("sfx_volume", value); }

const RecompLauncherCGameVolume kVolumes[] = {
    {"fusion.music_volume", "Music volume",
     "Volume of the music, separately from sound effects (on top of Volume). "
     "Can also be changed in the in-game menu's Audio section. Single player "
     "only; online co-op plays everything at Volume.",
     get_music_volume, set_music_volume},
    {"fusion.sfx_volume", "Sound effects volume",
     "Volume of sound effects, separately from the music (on top of Volume). "
     "Can also be changed in the in-game menu's Audio section. Single player "
     "only; online co-op plays everything at Volume.",
     get_sfx_volume, set_sfx_volume},
};

// Not const: mf_options_init fills in the HD pack list.
RecompLauncherCGameOption kOptions[] = {
    {
        "fusion.difficulty",
        "Difficulty",
        "The Japanese release's difficulty setting. Starting an empty file "
        "asks for it, as in Japan (a Difficulty window beside START); this "
        "is where its arrow starts. A file keeps the difficulty it was "
        "started on, and files from before this option play on Normal (the "
        "only difficulty outside Japan). Easy: "
        "half damage, X give five times as much, the SA-X, Arachnus, Box and "
        "Ridley have half their health, and several bosses attack less. "
        "Hard: half again as much damage, and tanks give half as much (50 "
        "energy, 2 missiles, 1 power bomb). The in-game menu's General page "
        "shows the difficulty of the file you are playing. Single player "
        "only.",
        get_difficulty,
        set_difficulty,
        kDifficultyChoices,
        static_cast<int>(std::size(kDifficultyChoices)),
    },
    {
        "fusion.language",
        "Language",
        "Language of the game's text: messages, Navigation conversations and "
        "the story scenes, from the translations on the cartridge. The title "
        "screen, file select and pause-screen labels are pictures and stay in "
        "English. Randomizer item messages may only be changed in English. "
        "Can also be changed in the in-game menu's General page. Single "
        "player only.",
        get_language,
        set_language,
        kLanguageChoices,
        static_cast<int>(std::size(kLanguageChoices)),
    },
    {
        "fusion.no_item_freeze",
        "No item/event freeze",
        "Item and event banners no longer stop Samus; the jingle still plays. "
        "Your ROM file is never modified.",
        get_no_freeze,
        set_no_freeze,
    },
    {
        "fusion.skip_new_game_intro",
        "Skip new-game intro",
        "Press Start during the story cutscene of a new file to skip it. "
        "Without a press it plays as normal.",
        get_skip_intro,
        set_skip_intro,
    },
    {
        "fusion.fast_save_loading",
        "Fast save loading",
        "Move almost as soon as you spawn: skips the save-load glow, the "
        "ship's beam-down and the facing-the-screen pause. Your first button "
        "press takes control. Single player only.",
        get_fast_save_loading,
        set_fast_save_loading,
    },
    {
        "fusion.fast_doors",
        "Faster door transitions",
        "Doors and passages fade out and back in twice as fast. Single "
        "player only.",
        get_fast_doors,
        set_fast_doors,
    },
    {
        "fusion.fast_elevators",
        "Faster elevators",
        "Elevators travel twice as fast, including the fades between "
        "elevator rooms. Single player only.",
        get_fast_elevators,
        set_fast_elevators,
    },
    {
        "fusion.fast_text",
        "Fast message text",
        "Navigation room messages type out at full speed without holding a "
        "button, the speed you normally get by holding A. Single player only.",
        get_fast_text,
        set_fast_text,
    },
    {
        "fusion.accurate_clock",
        "Accurate in-game clock",
        "The game's clock counts a second every 60 frames instead of 64, so "
        "it no longer runs about 6% slow. Single player only.",
        get_accurate_clock,
        set_accurate_clock,
    },
    {
        "fusion.map_stats",
        "Map clock and item count",
        "The pause screen map shows the in-game time and the Energy, Missile "
        "and Power Bomb Tanks found (Select switches between the whole game "
        "and this sector) from the start, instead of only after beating the "
        "game. Your save is not changed. Single player only.",
        get_map_stats,
        set_map_stats,
    },
    {
        "fusion.no_low_health_alarm",
        "No low-health alarm",
        "Silences the beeping when energy is low. Single player only.",
        get_no_low_health_alarm,
        set_no_low_health_alarm,
    },
    {
        "fusion.custom_music",
        "Custom music/SFX",
        "Plays the replacement songs and sound effects added in Custom "
        "Music/SFX. Unchecked, the game plays its own music and sound "
        "effects while every file you added stays configured (music.ini "
        "[Options] enabled = 0), so checking it again brings them all back "
        "without adding them a second time. Can also be changed in the "
        "in-game menu's Audio section, where it applies at once.",
        get_custom_music,
        set_custom_music,
    },
    {
        "fusion.qol_skip_adam",
        "Skip ADAM with Start",
        "Press Start during a Navigation conversation (ADAM, Samus's thoughts or the Federation) to end it at once: the map's pan to the target and the rest of the text are skipped, but its music changes still happen and it counts as heard. A question takes its default answer. Single player only.",
        get_qol_skip_adam,
        set_qol_skip_adam,
    },
    {
        "fusion.qol_skip_monologue",
        "Skip monologues with Start",
        "Press Start while Samus talks to herself (the opening and ending, the elevator rides, the Federation's message) to skip to the fade-out. Single player only.",
        get_qol_skip_monologue,
        set_qol_skip_monologue,
    },
    {
        "fusion.qol_morph_ball_idle",
        "Morph Ball rests when still",
        "On the ground the Morph Ball only rolls while it moves left or right; standing still, it stops where it was instead of spinning in place. It still spins in the air, as in a ball jump. Single player only.",
        get_qol_morph_ball_idle,
        set_qol_morph_ball_idle,
    },
    {
        "fusion.qol_charge_spin",
        "Charged shots keep spin",
        "Firing a charged beam during a spin jump, wall jump, Space Jump or Screw Attack no longer drops Samus out of it; the charge is fired and the jump carries on. Single player only.",
        get_qol_charge_spin,
        set_qol_charge_spin,
    },
    {
        "fusion.qol_bomb_jump",
        "Infinite Bomb Jump",
        "A bomb that catches the falling Morph Ball in mid-air bounces it as high as one on the ground, so bombs can be chained upward as in Super Metroid and Zero Mission. Single player only.",
        get_qol_bomb_jump,
        set_qol_bomb_jump,
    },
    {
        "fusion.qol_landing_momentum",
        "Keep speed when landing",
        "Landing from a jump with a direction held keeps Samus's horizontal speed (running, or rolling in Morph Ball) instead of starting again from a standstill. Single player only.",
        get_qol_landing_momentum,
        set_qol_landing_momentum,
    },
    {
        "fusion.qol_single_wall_jump",
        "Single-wall wall jumps",
        "During a wall jump, pressing back toward the wall turns Samus around at once, so she can wall jump up a single wall as in Super Metroid and Zero Mission. Single player only.",
        get_qol_single_wall_jump,
        set_qol_single_wall_jump,
    },
    {
        "fusion.qol_zazabi_weapons",
        "Zazabi weak to all weapons",
        "Zazabi can be hurt by Super, Ice and Diffusion Missiles and by every charged beam, not only by the Missile and the charged Charge Beam. Single player only.",
        get_qol_zazabi_weapons,
        set_qol_zazabi_weapons,
    },
    {
        "fusion.qol_normal_beam_charge",
        "Chargeable Normal Beam",
        "The beam can be charged before the Charge Beam is found; a charged Normal Beam shot is fired on release. Always on in Infection mode. Single player only.",
        get_qol_normal_beam_charge,
        set_qol_normal_beam_charge,
    },
    {
        "fusion.beta_life_bar",
        "Beta life bar",
        "Replaces the energy counter and tanks with the life bar from the "
        "game's prerelease footage: a green bar that empties as you lose "
        "energy, with your current and maximum energy under it. Single "
        "player only.",
        get_beta_life_bar,
        set_beta_life_bar,
    },
    {
        "fusion.lighting",
        "Lighting",
        "Subtle: soft coloured glows around shots, explosions and X, and "
        "bloom on bright pixels; rooms keep their brightness. Moody: linear "
        "lighting with cool hue-shifted shadows, 2D wall shadows and HDR beam "
        "punch. Retro: Moody with quantized pixel-art light bands. Drawn over "
        "the picture; the game itself is unchanged, so co-op works too. Can "
        "also be changed in the in-game menu's Graphics section.",
        get_lighting,
        set_lighting,
        kLightingChoices,
        static_cast<int>(std::size(kLightingChoices)),
    },
    {
        "fusion.camera_zoom",
        "Camera zoom",
        "1.25x: the camera pulls back to show a quarter more of the room in "
        "every direction, with Samus still in the middle. Works with "
        "widescreen. Space the original screen never showed is filled with "
        "the room's own walls. Menus, the map and cutscenes keep the normal "
        "view. Can also be changed in the in-game menu's Graphics section.",
        get_camera_zoom,
        set_camera_zoom,
        kZoomChoices,
        static_cast<int>(std::size(kZoomChoices)),
    },
    {
        "fusion.hd_pack",
        "HD tile pack",
        "Draws hi-res replacement art from a pack in the hd_packs folder "
        "beside the game. Packs replace backgrounds and sprites tile by "
        "tile at your window's full resolution; anything a pack doesn't "
        "cover looks as usual. Each pack is a folder with a pack.ini; set "
        "hd_dump = 1 in config.ini to save every tile the game shows so "
        "artists can make one. Applies the next time the game starts.",
        get_hd_pack,
        set_hd_pack,
        g_hd_pack_choices,
        1,
    },
    {
        "fusion.roaming_sax",
        "Roaming SA-X",
        "The SA-X roams the station's map room by room, closing in on you, "
        "and you meet it when you walk into the room it has reached. If it "
        "spots you it chases you through doors; get far enough ahead, or a "
        "couple of rooms away, to lose it. It never appears on its own in "
        "boss, save, recharge or Navigation rooms, and your docking bay is "
        "always safe. Rare to Relentless set how long it rests between hunts "
        "and how fast and directly it comes for you. The radar is a heart "
        "monitor next to the minimap: green while it is far away or resting, "
        "turning yellow and then red as it closes in, with a faster and more "
        "irregular beat. The map icon marks where it is on the pause screen "
        "map with Samus's helmet from the file select screen (not while it "
        "rests between hunts). Made for randomizer runs. Single player only.",
        get_sax_choice,
        set_sax_choice,
        kSaxChoices,
        static_cast<int>(std::size(kSaxChoices)),
        "Radar",
        get_sax_monitor,
        set_sax_monitor,
        "Map icon",
        get_sax_map_icon,
        set_sax_map_icon,
        1,
    },
    {
        "fusion.coop_pickup_notifications",
        "Co-op pickup alerts",
        "Shows a banner on screen when a teammate picks up an item, upgrade, "
        "tank, security lock or map in local co-op. On by default. In online "
        "lobbies the host's Pickup alerts setting decides.",
        get_coop_pickup_alerts,
        set_coop_pickup_alerts,
    },
    {
        "fusion.infection",
        "Infection",
        "X freed from a destroyed enemy fly straight at Samus, and absorbing "
        "any X feeds a hidden infection instead of healing. Shoot them to "
        "freeze them for a moment. The infection wears off while you keep "
        "clear; absorb too many too quickly and Samus dies. The radar next "
        "to the minimap shows it. The beam charges from the start (Chargeable "
        "Normal Beam is forced on), and charged shots hurt anything missiles "
        "do except Gerons and missile hatches. Core-X let out no X. Mild takes about "
        "ten X in quick succession, Normal six, Severe four (faster X) and "
        "Lethal three (faster still). Single player only.",
        get_infection,
        set_infection,
        kInfectionChoices,
        static_cast<int>(std::size(kInfectionChoices)),
        "Radar",
        get_infection_radar,
        set_infection_radar,
        nullptr,
        nullptr,
        nullptr,
        1,
    },
    {
        "fusion.item_tracker",
        "Item tracker",
        "Opens a second window showing the items, security levels and tanks "
        "you have collected, drawn with the game's own font and, on randomizer "
        "seeds, the randomizer's item graphics. Randomizer seeds also show "
        "Infant Metroids against the seed's goal and tanks found out of those "
        "placed in the seed. Items you switch off in the pause screen still "
        "count as found. Drag it anywhere, resize it, or right-click it for "
        "Always on top; it can also be toggled from the in-game menu. Single "
        "player only.",
        get_item_tracker,
        set_item_tracker,
    },
    {
        "fusion.record_replay",
        "Record replay",
        "Records Samus's route through the map while playing (also in the "
        "in-game menu's Audio section). Export it any time from there, or "
        "automatically when the ending starts: replays\\replay.html next "
        "to the EXE opens in a browser as an animated replay of the run. "
        "The trace resumes after quitting; Start new replay in the Audio "
        "menu clears it for a fresh run. Single player only.",
        get_record_replay,
        set_record_replay,
    },
};

const RecompLauncherCGameOption kCheats[] = {
    {"fusion.infinite_health", "Infinite health",
     "Energy stays full and nothing can kill Samus. No Energy Tanks are "
     "given. Single player only; needs Cheats on.",
     get_infinite_health, set_infinite_health},
    {"fusion.infinite_missiles", "Infinite missiles",
     "Missiles never run out once you have them. Does not give missiles. "
     "Single player only; needs Cheats on.",
     get_infinite_missiles, set_infinite_missiles},
    {"fusion.infinite_power_bombs", "Infinite power bombs",
     "Power Bombs never run out once you have them. Does not give power "
     "bombs. Single player only; needs Cheats on.",
     get_infinite_power_bombs, set_infinite_power_bombs},
    {"fusion.reveal_map", "Reveal map",
     "Shows every room in every sector on the map, grey as if you had not "
     "been there yet, secret areas included. Items stay hidden unless Reveal "
     "items is on. Your save is not changed. Single player only; needs "
     "Cheats on.",
     get_reveal_map, set_reveal_map},
    {"fusion.reveal_items", "Reveal items",
     "With Reveal map on, also marks every item on the map, secret ones "
     "included, before you have been in the room. Single player only; needs "
     "Cheats on.",
     get_reveal_items, set_reveal_items},
    {"fusion.reveal_blocks", "Reveal blocks",
     "Breakable blocks show what they are, as if you had bombed them: shot, "
     "bomb, missile, power bomb, speed booster, screw attack and crumble "
     "blocks, and hidden tanks. They still break the usual way. Single "
     "player only; needs Cheats on.",
     get_reveal_blocks, set_reveal_blocks},
    {"fusion.debug_menu", "Debug menu",
     "The developers' debug screen, still in the game. Pause and press R: "
     "instead of the status screen you get a page where you can set energy, "
     "missiles and power bombs and their maximums, beams, bombs, suits and "
     "other abilities, security levels, maps, the story event and the "
     "in-game time, or quick save. Changes stay if you save. Can also be "
     "turned on in the in-game menu (from the next pause). Single player "
     "only; needs Cheats on.",
     get_debug_menu, set_debug_menu},
    {"fusion.warp_keeps_progress", "Warp keeps progress",
     "Randomizer seeds: the pause menu's Warp to start takes you to the "
     "starting room with your items, map and everything else since your last "
     "save kept, instead of loading that save. Nothing is written to the "
     "save file until you save; a Game Over still goes back to your last "
     "save. Single player only; needs Cheats on.",
     get_warp_keeps_progress, set_warp_keeps_progress},
    {"fusion.charged_shots", "Every shot charged",
     "Every beam shot fires as a charged attack, no need to hold B and no "
     "Charge Beam item needed. Missiles are unchanged. Single player only; "
     "needs Cheats on.",
     get_charged_shots, set_charged_shots},
};

}  // namespace

void mf_options_init(const char* executable) {
    std::filesystem::path base =
        executable && executable[0]
            ? std::filesystem::path(executable).parent_path()
            : std::filesystem::current_path();
    g_config_path = (base / "config.ini").string();
    // HD tile packs: folders under hd_packs/ with a pack.ini.
    g_hd_pack_count = 1;
    std::error_code error;
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(base / "hd_packs", error)) {
        if (!entry.is_directory(error)) continue;
        if (!std::filesystem::exists(entry.path() / "pack.ini", error)) continue;
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        if (g_hd_pack_count > kMaxHdPacks) break;
        g_hd_pack_names[g_hd_pack_count - 1] = name;
        g_hd_pack_choices[g_hd_pack_count] = g_hd_pack_names[g_hd_pack_count - 1].c_str();
        ++g_hd_pack_count;
    }
    for (auto& option : kOptions)
        if (std::strcmp(option.key, "fusion.hd_pack") == 0) option.num_choices = g_hd_pack_count;
}

const RecompLauncherCGameVolume* mf_game_volumes(int* count) {
    if (count) *count = static_cast<int>(std::size(kVolumes));
    return kVolumes;
}

const RecompLauncherCGameOption* mf_game_cheats(int* count) {
    if (count) *count = static_cast<int>(std::size(kCheats));
    return kCheats;
}

const RecompLauncherCGameOption* mf_game_options(int* count) {
    if (count) *count = static_cast<int>(std::size(kOptions));
    return kOptions;
}

bool mf_coop_pickup_alerts_enabled() {
    return read_option_default("coop_pickup_notifications", true);
}

const char* mf_compatibility_rom_label(const std::uint8_t* rom, std::size_t size) {
    if (!rom || size < 0xC0) return nullptr;
    if (std::memcmp(rom + 0xAC, "AMTE", 4) == 0) return "US romhack";
    if (std::memcmp(rom + 0xAC, "AMTJ", 4) == 0) {
        // Metroid Fusion (Japan), the retail cartridge.
        constexpr const char* kJapanSha1 = "5d21c668baa84da4a5b745be56809bb277f947a3";
        return gba::sha1(rom, size).hex() == kJapanSha1 ? "Japanese ROM" : "Japanese romhack";
    }
    return nullptr;
}
