#include "mf_fast_load.h"
#include "mf_hooks.h"
#include "mf_infection.h"
#include "mf_music.h"
#include "mf_radar.h"
#include "mf_sax.h"
#include "mf_skin.h"
#include "mf_audio_levels.h"
#include "mf_replay.h"
#include "mf_difficulty.h"
#include "mf_language.h"
#include "mf_lighting.h"
#include "mf_extras.h"
#include "mf_qol.h"
#include "mf_tracker.h"
#include "mf_widescreen.h"
#include "mf_prologue.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm.h"
#include "runtime_bus_bridge.h"
#include "../gbarecomp/src/gba/sha1.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
constexpr uint32_t intro_compare = 0x08087770;
// NewFileIntroHandler: gSubGameMode1 runs the intro's scenes as 1..11, then
// 12 fades out and saves. Start in 1..11 rewinds to 0, whose branch after
// NewFileIntroInit then takes the stock "intro already played" exit.
constexpr uint32_t intro_handler = 0x08087708;
constexpr uint32_t gSubGameMode1 = 0x03000BE0;
constexpr uint32_t gChangedInput = 0x030011EC;
constexpr uint16_t kKeyStart = 0x0008;
constexpr int16_t kIntroFirstScene = 1, kIntroLastScene = 11;
constexpr const char* kIntroHookId = "mf-intro-start-skip";
bool intro_skip_pending = false;
bool intro_hook_registered = false;
struct CoopRomRegion { uint32_t first, end; const char* digest; };

constexpr char intro_sha1[] = "bf475af1307c1ddd15bbeb96dee33bc4a3907998";
constexpr uint32_t usa_coop_debug_offset = 485934;
constexpr uint32_t usa_coop_rom_size = 8388608;
constexpr CoopRomRegion usa_coop_regions[] = {
    {0, 160, "0314f33ffa0b05fa65086ce8efa2065a8c2c4254"},
    {172, 189, "5dcb88be2fb7f7320d8c3b628e2d5c9538d17bbc"},
    {190, 485934, "af459f83611ed00bb26b55501772214476b01ee8"},
    {485935, 8388608, "91d07cb8d1c91c38c9e5a462c6fc9eaae68bd657"},
};

constexpr uint8_t usa_original_debug_byte = 0xA5;
constexpr uint8_t usa_debug_patch_byte = 0xA3;
bool intro_supported = false;
bool skip_intro = false;
bool no_item_freeze = false;
bool roaming_sax = false;
int sax_frequency = 1;
bool sax_monitor = true;
bool sax_map_icon = true;
int infection = 0;
bool infection_radar = true;
bool fast_save_loading = false;
bool beta_life_bar = false;
bool item_tracker = false;
int difficulty = 1;
int language = 0;
MfExtrasOptions extras;
std::string config_path;

uint8_t* iwram(uint32_t addr, uint32_t len) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus || addr < 0x03000000u || addr - 0x03000000u + len > 0x8000u) return nullptr;
    return bus->iwram_ptr() + (addr - 0x03000000u);
}

// Start pressed during a scene of the new-file intro: queue the skip.
int on_intro_handler(uint32_t, int, ArmCpuState*) {
    if (!intro_supported || !skip_intro) return 0;
    uint8_t* mode = iwram(gSubGameMode1, 2);
    const uint8_t* input = iwram(gChangedInput, 2);
    if (!mode || !input) return 0;
    int16_t scene = 0;
    uint16_t pressed = 0;
    std::memcpy(&scene, mode, 2);
    std::memcpy(&pressed, input, 2);
    if (scene < kIntroFirstScene || scene > kIntroLastScene || !(pressed & kKeyStart)) return 0;
    const int16_t restart = 0;
    std::memcpy(mode, &restart, 2);
    intro_skip_pending = true;
    return 0;
}
}

bool mf_has_usa_coop_layout(const uint8_t* rom, std::size_t size) {
    if (size < usa_coop_rom_size || size > 32 * 1024 * 1024 ||
        (rom[usa_coop_debug_offset] != usa_original_debug_byte &&
         rom[usa_coop_debug_offset] != usa_debug_patch_byte))
        return false;
    if (size > usa_coop_rom_size) {
        const auto padding = rom[usa_coop_rom_size];
        if ((padding != 0 && padding != 0xFF) ||
            !std::all_of(rom + usa_coop_rom_size, rom + size, [padding](uint8_t byte) { return byte == padding; }))
            return false;
    }
    return std::all_of(std::begin(usa_coop_regions), std::end(usa_coop_regions),
        [rom](const CoopRomRegion& region) {
            return gba::sha1(rom + region.first, region.end - region.first).hex() == region.digest;
        });
}

bool mf_is_usa_debug_rom(const uint8_t* rom, std::size_t size) {
    return mf_has_usa_coop_layout(rom, size) &&
           rom[usa_coop_debug_offset] == usa_debug_patch_byte;
}

void mf_solo_rom_init(const uint8_t* rom, std::size_t size, bool, bool, const char* executable) {
    mf_widescreen_set_rom(rom, size);
    mf_skin_begin_rom(rom, size);
    mf_music_reset_overlay();
    mf_music_reload();
    config_path = (std::filesystem::path(executable).parent_path() / "config.ini").string();
    skip_intro = false;
    no_item_freeze = false;
    roaming_sax = false;
    sax_frequency = 1;
    sax_monitor = true;
    sax_map_icon = true;
    infection = 0;
    infection_radar = true;
    fast_save_loading = false;
    beta_life_bar = false;
    item_tracker = false;
    difficulty = 1;
    language = 0;
    extras = MfExtrasOptions{};
    intro_skip_pending = false;
    bool in_section = false;
    std::ifstream config(config_path);
    std::string line;
    while (std::getline(config, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        if (line.starts_with('[')) in_section = line == "[MetroidFusion]";
        if (in_section && line == "skip_new_game_intro = 1") skip_intro = true;
        if (in_section && line == "no_item_freeze = 1") no_item_freeze = true;
        if (in_section && line == "roaming_sax = 1") roaming_sax = true;
        if (in_section && line.starts_with("sax_frequency = ") && line.size() == 17 &&
            line[16] >= '0' && line[16] <= '3')
            sax_frequency = line[16] - '0';
        if (in_section && line == "sax_monitor = 0") sax_monitor = false;
        if (in_section && line == "sax_map_icon = 0") sax_map_icon = false;
        if (in_section && line.starts_with("infection = ") && line.size() == 13 &&
            line[12] >= '0' && line[12] <= '4')
            infection = line[12] - '0';
        if (in_section && line == "infection_radar = 0") infection_radar = false;
        if (in_section && line == "fast_save_loading = 1") fast_save_loading = true;
        if (in_section && line == "beta_life_bar = 1") beta_life_bar = true;
        if (in_section && line == "item_tracker = 1") item_tracker = true;
        if (in_section && line.starts_with("difficulty = ") && line.size() == 14 &&
            line[13] >= '0' && line[13] <= '2')
            difficulty = line[13] - '0';
        if (in_section && line.starts_with("language = ") && line.size() == 12 &&
            line[11] >= '0' && line[11] < '0' + kMfLangCount)
            language = line[11] - '0';
        if (in_section && line == "fast_doors = 1") extras.fast_doors = true;
        if (in_section && line == "fast_elevators = 1") extras.fast_elevators = true;
        if (in_section && line == "accurate_clock = 1") extras.accurate_clock = true;
        if (in_section && line == "no_low_health_alarm = 1") extras.no_low_health_alarm = true;
        if (in_section && line == "fast_text = 1") extras.fast_text = true;
        if (in_section && line == "map_stats = 1") extras.map_stats = true;
    }
    intro_supported = size >= 0x8777E &&
        gba::sha1(rom + 0x87760, 0x8777E - 0x87760).hex() == intro_sha1;
    mf_radar_init(rom, size);
    // Retail-layout ROMs follow the story's events; randomizers and hacks don't.
    mf_sax_init(rom, size, roaming_sax, sax_frequency, sax_monitor,
                mf_has_usa_coop_layout(rom, size), sax_map_icon);
    mf_infection_init(rom, size, infection, infection_radar);
    mf_fast_load_init(rom, size, fast_save_loading);
    mf_skin_set_beta_hud(beta_life_bar);
    mf_tracker_rom_init(rom, size, config_path.c_str(), item_tracker);
    mf_audio_levels_init(config_path.c_str());
    mf_replay_init(config_path.c_str(), rom, size);  // re-read after the launcher
    mf_extras_init(rom, size, config_path.c_str(), extras);
    mf_difficulty_init(rom, size, difficulty);
    mf_language_init(rom, size, config_path.c_str(), language);
    mf_lighting_init(config_path.c_str());  // re-read after the launcher
    {
        MfQolOptions qol = mf_qol_read(config_path.c_str());
        // Infection mode charges the beam this way instead of handing out the
        // Charge Beam (which kept the first Core-X from appearing).
        if (mf_infection_enabled()) qol.normal_beam_charge = true;
        mf_qol_init(rom, size, qol);
    }
    gba_mod_set_function_hook_enabled(kIntroHookId, 0);
    if (intro_supported && skip_intro) {
        if (!intro_hook_registered) {
            gba_mod_register_function_entry_plugin(kIntroHookId, intro_handler, 1, &on_intro_handler);
            intro_hook_registered = true;
        }
        gba_mod_set_function_hook_enabled(kIntroHookId, 1);
    }
    g_runtime_before_solo_instruction =
        intro_supported && skip_intro ? mf_before_solo_instruction : nullptr;
    g_runtime_before_solo_instruction_pc = intro_compare;
    mf_prologue_init(rom, size, intro_supported, skip_intro);
}

void mf_before_solo_instruction(uint32_t pc, int thumb) {
    // After Start (on_intro_handler), feed the existing branch after
    // NewFileIntroInit. No guest save flags are written, and the game's own
    // transition still runs.
    if (pc == intro_compare && thumb && intro_supported && skip_intro && intro_skip_pending) {
        intro_skip_pending = false;
        g_cpu.R[0] = 1;
    }
}

bool mf_solo_no_item_freeze() {
    return no_item_freeze;
}

