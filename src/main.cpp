#include "runtime.h"
#include "mf_hooks.h"
#include "mf_skin.h"
#include "mf_skin_pack.h"
#include "mf_text_no_freeze.h"
#include "mf_quit.h"
#include "mf_music.h"
#include "mf_sprites.h"
#include "mf_widescreen.h"
#include "mf_audio_levels.h"
#include "mf_difficulty.h"
#include "mf_extras.h"
#include "mf_language.h"
#include "mf_lighting.h"
#include "mf_hd_pack.h"
#include "mf_zoom.h"
#include "mf_replay.h"
#include "recomp_runtime_ui.h"
#include "mf_tracker.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#if defined(GBAGAME_NETPLAY)
#include "mf_coop.h"
#include "multiplayer_launch.h"
#include "gba_netplay_build_identity.h"
namespace gbarecomp_seam { void mf_download_peer_skins(); }
#endif
int game_launcher_preboot(std::vector<std::string>&, const gbarecomp::RunOptions&);
#if defined(MF_DEV_TOOLS)
int mf_dev_tcp_command(const char*, void (*)(void*, const char*, std::size_t), void*);
#endif
void game_write_launcher_setting(const char*, const char*, const char*);
int main(int argc, char** argv) {
    // Spawned local co-op peer: capture our own output to the log file
    // the host pointed us at (the host cannot redirect a GUI child's
    // std handles reliably).
    if (const char* coop_log = std::getenv("MF_LOCAL_COOP_PEER_LOG")) {
        std::freopen(coop_log, "w", stdout);
        std::freopen(coop_log, "a", stderr);
    }
    std::error_code skin_path_error;
    const auto executable = std::filesystem::absolute(argv[0], skin_path_error);
    if (!skin_path_error) {
        mf_load_local_skin(executable.parent_path() / "samus.mfs");
        mf_load_local_sax_skin(executable.parent_path() / "sax.mfs");
    }
    gbarecomp::RunOptions options;
    options.builtin_game_name = "Metroid Fusion";
    options.builtin_rom_sha1 = "ca33f4348c2c05dd330d37b97e2c5a69531dfe87";
    options.builtin_rom_crc32 = 0x2FAE9C45u;
    options.launcher_region = "USA";
    options.launcher_game_config = "game.toml";
    options.launcher_window_icon = "assets/img/icon.png";
    options.launcher_title_image = "title_logo.png";
    // Navigation Room launcher theme (cut-corner station panels, cyan grid,
    // Fusion-yellow PLAY) and the GBA-cartridge card art for the ROM panel.
    options.launcher_theme = "fusion";
    options.launcher_boxart = "assets/img/fusion_cart.png";
    options.launcher_hide_platform_subtitle = true;
    options.launcher_hide_skip_launcher = true;
    // The game window opens at 6x (1440x960) and resizes freely, so the
    // launcher's Window scale and Screen model rows are not offered.
    options.launcher_default_scale = 6;
    options.launcher_hide_window_scale = true;
    options.launcher_hide_screen_model = true;
    options.launcher_controller_panel_title = "Controller Settings";
    options.launcher_hide_pad_art = true;
    options.launcher_music = mf_music_launcher_provider();
    options.launcher_sprites = mf_sprites_launcher_provider();
    options.audio_overlay_mix = &mf_music_audio_mix;
    // 284x160 is the fixed 16:9 logical surface: 22 authentic room pixels per
    // side. Guest state stays native; only authorized HUD OAM is relocated.
    options.max_view_width = 284;
    options.launcher_expose_widescreen = true;
    options.widescreen_view_width = 284;
    // Adaptive is a separate authorization: it follows the live window aspect
    // up to 304px, the widest view every room can fill without repeating an
    // edge. Unknown scenes still fail closed.
    options.max_resize_view_width = 304;
    options.resize_driven_view = true;
    options.launcher_expose_adaptive_view = true;
    options.extended_view_init = mf_widescreen_init;
    options.extended_view_frame = mf_widescreen_frame;
#if defined(MF_DEV_TOOLS)
    options.tcp_command = mf_dev_tcp_command;
#endif
    options.freely_resizable_window = true;
    options.launcher_expose_internal_resolution = false;
    options.launcher_default_hires = 1;
    // Fast-forward/rewind are core controls for this port: expose the Assist
    // Tools page and the rebindable shortcut table in Controller Settings.
    options.expose_assist_tools = true;
    // Rewind is opt-in in the engine: a zero history silently disables the
    // capture ring even when the shortcut is bound. Dense two-frame snapshots
    // over ten seconds let a held rewind walk backward smoothly at about
    // real-time speed and stop on a specific moment.
    options.rewind_history_seconds = 10;
    options.rewind_capture_interval_frames = 2;
    options.launcher_default_frame_interp_fps = 0;
    options.allow_compatibility_roms = true;
    options.force_interpreter = true;
    // Stock pause-menu Sleep -> Quit (no-op unless the stock option is present).
    // The no-freeze option is an in-memory patch: the ROM file on disk is never
    // modified. mf_solo_rom_init() has already read the setting by this point.
    options.patch_rom = [](std::uint8_t* rom, std::size_t size) {
        mf_apply_quit_patch(rom, size, false);
        if (mf_solo_no_item_freeze()) {
            std::string error;
            if (mf_apply_text_no_freeze(rom, size, &error))
                std::fprintf(stderr, "mf_text_no_freeze: applied in memory\n");
            else if (!error.empty())
                std::fprintf(stderr, "no-freeze: %s\n", error.c_str());
        }
        // Widescreen + zoom-out draw-distance hooks are pure native C++
        // function-entry hooks (zero ROM bytes modified).
        mf_zoom_install_hooks(rom, size);
    };
    options.quit_requested = [](const std::uint8_t* iwram, std::uint64_t epoch) {
        if (!mf_quit_requested(iwram, epoch)) return false;
        mf_replay_export_now();  // leave a replay up to this point behind
        return true;
    };
    // Item tracker: its own window, toggled from the launcher option or the
    // in-game menu (Display > Item tracker window).
    options.aux_window_event = mf_tracker_window_event;
    options.aux_window_tick = [] {
        mf_tracker_tick();
        mf_replay_tick();
    };
    // Lighting (Graphics > Lighting): drawn over the picture by the host.
    mf_lighting_init((executable.parent_path() / "config.ini").string().c_str());
    options.host_overlay = mf_lighting_overlay;
    // Camera zoom-out (config.ini camera_zoom): 1.25x more world on each axis.
    mf_zoom_init((executable.parent_path() / "config.ini").string().c_str());
    options.view_zoom_percent = mf_zoom_view_percent;
    // Plus Audio > Music volume / Sound effects volume, and Cheats > Infinite
    // health / missiles / power bombs.
    {
        static std::vector<RecompRuntimeUiItem> menu_items;
        std::size_t n = 0;
        auto add = [&](const void* items) {
            const auto* first = static_cast<const RecompRuntimeUiItem*>(items);
            menu_items.insert(menu_items.end(), first, first + n);
        };
        add(mf_audio_levels_menu_items(&n));
        add(mf_replay_menu_items(&n));
        add(mf_tracker_menu_items(&n));
        add(mf_extras_menu_items(&n));
        add(mf_difficulty_menu_items(&n));
        add(mf_language_menu_items(&n));
        add(mf_lighting_menu_items(&n));
        add(mf_zoom_menu_items(&n));
        options.ui_extra_items = menu_items.data();
        options.ui_extra_item_count = menu_items.size();
    }
    options.ui_get = [](const char* key, int* value) {
        return mf_audio_levels_ui_get(key, value) || mf_replay_ui_get(key, value) ||
               mf_tracker_ui_get(key, value) ||
                       mf_extras_ui_get(key, value) || mf_difficulty_ui_get(key, value) ||
                       mf_language_ui_get(key, value) || mf_lighting_ui_get(key, value) ||
                       mf_zoom_ui_get(key, value)
                   ? 1 : 0;
    };
    options.ui_set = [](const char* key, int value) {
        return mf_audio_levels_ui_set(key, value) || mf_replay_ui_set(key, value) ||
               mf_tracker_ui_set(key, value) ||
                       mf_extras_ui_set(key, value) || mf_difficulty_ui_set(key, value) ||
                       mf_language_ui_set(key, value) || mf_lighting_ui_set(key, value) ||
                       mf_zoom_ui_set(key, value)
                   ? 1 : 0;
    };
    options.ui_get_text = [](const char* key, char* buf, std::size_t len) {
        return mf_audio_levels_ui_get_text(key, buf, len);
    };
    options.ui_action = [](const char* key) { return mf_replay_ui_action(key); };
    options.ui_enabled = [](const char* key) {
        return mf_audio_levels_ui_enabled(key) && mf_replay_ui_enabled(key) &&
               mf_tracker_ui_enabled(key) &&
                       mf_extras_ui_enabled(key) && mf_difficulty_ui_enabled(key) &&
                       mf_language_ui_enabled(key) && mf_lighting_ui_enabled(key)
                   ? 1 : 0;
    };
    options.solo_rom_init = mf_solo_rom_init;
    options.write_launcher_setting = game_write_launcher_setting;
    options.launcher_save_path = "saves/metroid_fusion_usa.sav";
    std::vector<std::string> args(argv, argv + argc);
#if defined(GBAGAME_NETPLAY)
    // Two-player co-op sessions. The launcher supplies the room's relay
    // endpoint and seat; direct --netplay-* arguments remain available for
    // diagnostics and LAN testing.
    options.netplay = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa", GBARECOMP_NETPLAY_BUILD_ID,
        "a56ce3d7f8f3f4f4d0468d421fff5dd3ee3aec99a58244377e43aae769dc3fe8");
    mf_configure_coop(*options.netplay);
    try {
        gbarecomp::parse_gba_netplay_arguments(args, *options.netplay);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "netplay: %s\n", e.what());
        return 1;
    }
#endif
    const bool player_launch = argc == 1 || (argc == 2 && std::string(argv[1]) == "--launcher");
    if (player_launch) {
        // The portable launcher/settings/assets live beside the EXE.
        std::error_code error;
        auto exe = std::filesystem::absolute(argv[0], error);
        if (!error) std::filesystem::current_path(exe.parent_path(), error);
    }
    if (game_launcher_preboot(args, options)) return 0;
    // The launcher may have installed or rebuilt samus.mfs. Reload it now so
    // the sprite pack applies to this run without restarting the application.
    {
        std::error_code error;
        const auto exe = std::filesystem::absolute(argv[0], error);
        if (!error) {
            mf_load_local_skin(exe.parent_path() / "samus.mfs");
            mf_load_local_sax_skin(exe.parent_path() / "sax.mfs");
            mf_skin_set_sax_cartridge_look(mf_extras_cheat_read(
                (exe.parent_path() / "config.ini").string().c_str(), "sax_cartridge_look"));
        }
    }
    // HD tile pack / tile dump (config.ini hd_pack, hd_dump).
    {
        std::error_code error;
        const auto exe = std::filesystem::absolute(argv[0], error);
        if (!error) mf_hd_pack_init(exe.parent_path());
    }
#if defined(GBAGAME_NETPLAY)
    // The site relay keeps a running room alive from UDP traffic. Synchronous
    // launcher status requests belong on the lobby screen, outside gameplay.
    if (options.netplay->launcher_session) {
        options.netplay->pump_lobby = {};
        gbarecomp_seam::mf_download_peer_skins();
    }
#endif
    if (player_launch) {
        args.emplace_back("--save");
        args.emplace_back(options.launcher_save_path);
        args.emplace_back("--window");
    }
    std::vector<char*> native_args;
    for (auto& arg : args) native_args.push_back(arg.data());
    return gbarecomp::run_game(static_cast<int>(native_args.size()), native_args.data(), options);
}
