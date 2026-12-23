// mf_coop_features_test.cpp - tests for co-op Healthlink, Deathlink,
// Instant pickups, Pickup alerts, independent-machines parity/speedup,
// and netplay zero-desync custom music shadow mixing.

#include "mf_audio_levels.h"
#include "mf_coop.h"
#include "mf_lighting.h"
#include "mf_music.h"
#include "mf_options.h"
#include "mf_skin.h"
#include "mf_skin_pack.h"
#include "mf_widescreen.h"
#include "mf_zoom.h"
#include "recomp_runtime_ui.h"
#include "gba_audio.h"
#include "gba_bios.h"
#include "gba_bus.h"
#include "gba_ppu.h"
#include "host_overlay.h"
#include "mod_function_hooks.h"
#include "multiplayer_launch.h"
#include "multiplayer_session.h"
#include "multiplayer_view.h"
#include "runtime_arm.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__,     \
                         (msg));                                               \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

void w16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xffu);
    p[1] = static_cast<std::uint8_t>(v >> 8);
}

void w32(std::uint8_t* p, std::uint32_t v) {
    w16(p, static_cast<std::uint16_t>(v & 0xffffu));
    w16(p + 2, static_cast<std::uint16_t>(v >> 16));
}

std::uint16_t r16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (unsigned(p[1]) << 8));
}

// Build a tiny valid GBA ROM where ARM entry loops doing ALU work (simulating
// heavy unhalted CPU load on both consoles, e.g. two simultaneous boss fights).
std::vector<std::uint8_t> make_busy_rom() {
    std::vector<std::uint8_t> rom(0x4000, 0);
    // 0x08000000: b 0x080000C0 (skip GBA header)
    w32(rom.data() + 0x000, 0xEA00002Eu);
    // 0x080000C0:
    //   mov r0, #0x03000000
    //   mov r1, #1
    // loop (0x080000C8):
    //   add r1, r1, #3
    //   eor r1, r1, r1, lsr #1
    //   str r1, [r0, #0x100]
    //   b loop
    w32(rom.data() + 0x0C0, 0xE3A00403u);  // mov r0, #0x03000000
    w32(rom.data() + 0x0C4, 0xE3A01001u);  // mov r1, #1
    w32(rom.data() + 0x0C8, 0xE2811003u);  // add r1, r1, #3
    w32(rom.data() + 0x0CC, 0xE02110A1u);  // eor r1, r1, r1, lsr #1
    w32(rom.data() + 0x0D0, 0xE5801100u);  // str r1, [r0, #0x100]
    w32(rom.data() + 0x0D4, 0xEAFFFFFBu);  // b 0x080000C8
    return rom;
}

// Build a tiny GBA ROM that immediately loops without touching RAM at 0x0000..0x2000.
std::vector<std::uint8_t> make_idle_rom() {
    std::vector<std::uint8_t> rom(0x4000, 0);
    w32(rom.data() + 0x000, 0xEA00002Eu);  // b 0x080000C0
    w32(rom.data() + 0x0C0, 0xEAFFFFFEu);  // b . (infinite tight loop)
    return rom;
}

gbarecomp::GbaSessionConfig make_two_seat_config() {
    gbarecomp::GbaSessionConfig cfg;
    cfg.links.push_back({gbarecomp::GbaLinkMedium::Cable, {0, 1}});
    cfg.machines.push_back({0, "mf-test", "0000000000000000000000000000000000000000"});
    cfg.machines.push_back({1, "mf-test", "0000000000000000000000000000000000000000"});
    cfg.input_machines = {0, 1};
    return cfg;
}

void setup_test_session(gbarecomp::GbaMultiplayerSession& sim,
                        const std::vector<std::uint8_t>& rom,
                        const gba::GbaBios& bios,
                        bool independent) {
    sim.set_native_slices(true);
    sim.set_independent_machines(independent);
    sim.set_presentation_seat(0);
    for (unsigned id = 0; id < 2; ++id) {
        auto& m = sim.machine(id);
        m.bus.set_bios(&bios);
        m.bus.set_rom(rom.data(), rom.size());
        m.execution.cpu.R[15] = 0x08000000u;
        m.execution.cpu.cpsr = 0x1Fu;  // SYS, ARM, IRQs enabled
        m.execution.interpret_missing_rom = true;
        m.execution.force_interp = [](std::uint32_t, int) { return 1; };
        m.execution.interpret_all = true;
    }
}

void init_playing_ram(gba::GbaBus& bus, std::uint16_t cur_hp, std::uint16_t max_hp,
                      std::uint8_t area = 0, std::uint8_t room = 0) {
    auto* ram = bus.iwram_ptr();
    w16(ram + 0x0bde, 1);       // mode = GAME_MODE_IN_GAME
    w16(ram + 0x0be0, 2);       // submode = SUB_GAME_MODE_PLAYING
    ram[0x002c] = area;
    ram[0x002d] = room;
    ram[0x1244 + 1] = 0;        // Samus pose = standing
    w16(ram + 0x1310 + 0, cur_hp);
    w16(ram + 0x1310 + 2, max_hp);
    std::memset(bus.ewram_ptr() + 0x37200, 0xFF, 0x800);
    std::memset(bus.ewram_ptr() + 0x36000, 0xFF, 0x1000);
}

void test_launcher_options() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "mf_coop_opt_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::string fake_exe = (dir / "MetroidFusionRecomp").string();
    mf_options_init(fake_exe.c_str());

    int count = 0;
    const RecompLauncherCGameOption* opts = mf_game_options(&count);
    CHECK(opts != nullptr && count >= 6, "mf_game_options exposes co-op pickup alerts");

    const RecompLauncherCGameOption* alerts = nullptr;
    for (int i = 0; i < count; ++i) {
        if (std::string(opts[i].key) == "fusion.coop_pickup_notifications")
            alerts = &opts[i];
    }
    CHECK(alerts != nullptr, "fusion.coop_pickup_notifications option exists");
    if (alerts) {
        CHECK(alerts->get() == 1, "co-op pickup alerts ON by default with no config.ini");
        CHECK(mf_coop_pickup_alerts_enabled(), "mf_coop_pickup_alerts_enabled() defaults true");
        alerts->set(0);
        CHECK(alerts->get() == 0, "co-op pickup alerts can be turned OFF");
        CHECK(!mf_coop_pickup_alerts_enabled(), "mf_coop_pickup_alerts_enabled() reads false");
        alerts->set(1);
        CHECK(alerts->get() == 1, "co-op pickup alerts can be turned back ON");
        CHECK(mf_coop_pickup_alerts_enabled(), "mf_coop_pickup_alerts_enabled() reads true");
    }
    fs::remove_all(dir, ec);
}

void test_independent_machines_parity_and_speed() {
    gba::GbaBios bios;
    const auto rom = make_busy_rom();
    constexpr int kFrames = 20;
    const std::array<std::uint16_t, 2> buttons{0, 0};

    gbarecomp::GbaMultiplayerSession interleaved(make_two_seat_config());
    setup_test_session(interleaved, rom, bios, false);
    const auto t0 = std::chrono::steady_clock::now();
    for (int f = 0; f < kFrames; ++f) interleaved.run_frame(buttons);
    const auto dt_interleaved = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    gbarecomp::GbaMultiplayerSession independent(make_two_seat_config());
    setup_test_session(independent, rom, bios, true);
    const auto t1 = std::chrono::steady_clock::now();
    for (int f = 0; f < kFrames; ++f) independent.run_frame(buttons);
    const auto dt_independent = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t1).count();

    CHECK(interleaved.state_hash() == independent.state_hash(),
          "independent_machines produces bit-for-bit identical state_hash");
    CHECK(interleaved.save_state() == independent.save_state(),
          "independent_machines produces bit-for-bit identical save_state");
    std::printf("independent_machines benchmark (%d busy frames): interleaved=%.2f ms independent=%.2f ms (%.2fx faster)\n",
                kFrames, dt_interleaved, dt_independent,
                dt_independent > 0.0 ? dt_interleaved / dt_independent : 0.0);
}

void test_healthlink_and_deathlink() {
    gba::GbaBios bios;
    const auto rom = make_idle_rom();
    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);
    CHECK(launch->game_rules.independent_machines, "Metroid Fusion co-op enables independent_machines");
    CHECK(launch->game_options == 0, "multiplayer game_options default to 0 (all off)");

    const std::array<std::uint16_t, 2> buttons{0, 0};

    // 1. Default (Healthlink OFF, Deathlink OFF): independent health & death.
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299);
        init_playing_ram(sim.machine(1).bus, 150, 299);
        launch->game_rules.session_init(0, 0);
        // Simulate seat 0 dropping to 0 HP (not via run_frame, just check coop_frame leaves seat 1 alone).
        w16(sim.machine(0).bus.iwram_ptr() + 0x1310, 0);
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 150,
              "with options off, seat 0 death does not affect seat 1");
        launch->game_rules.session_shutdown();
    }

    // 2. Healthlink ON: use a tiny ROM that subtracts 25 HP on seat 0 (button A)
    //    and adds 10 HP on seat 1 (button B) on each frame!
    // Build a ROM where reading KEYINPUT (0x04000130):
    //   if bit 0 == 0 (A pressed): [0x03001310] -= 25 (clamped >= 0)
    //   if bit 1 == 0 (B pressed): [0x03001310] += 10
    //   then halt/loop until VBlank.
    // Even simpler: run 1 frame where machine 0's ROM decrements [0x03001310] by 25 once
    // when [0x03005000] == 1, then sets [0x03005000] = 0!
    std::vector<std::uint8_t> hp_rom(0x4000, 0);
    w32(hp_rom.data() + 0x000, 0xEA00002Eu);  // b 0x080000C0
    // 0x080000C0:
    //   r0 = 0x03001310 (gEquipment)
    //   r2 = 0x03005000 (test command: 0=nop, 1=damage25, 2=heal10, 3=kill_hp0, 4=sr388_die, 5=pickup_charge)
    //   ldrb r3, [r2]
    //   cmp r3, #0 ; beq spin
    //   mov r4, #0 ; strb r4, [r2]
    //   ldrh r1, [r0]
    //   cmp r3, #1 ; subeq r1, r1, #25 ; strheq r1, [r0]
    //   cmp r3, #2 ; addeq r1, r1, #10 ; strheq r1, [r0]
    //   cmp r3, #3 ; moveq r1, #0 ; strheq r1, [r0]
    //   cmp r3, #4 ; moveq r4, #10 ; ldreq r5, =0x03000bde ; strheq r4, [r5]
    //   cmp r3, #5 ; moveq r4, #1 ; strbeq r4, [r0, #10] ; moveq r4, #1
    // spin: b spin
    std::uint32_t pc = 0x0C0;
    auto emit = [&](std::uint32_t w) { w32(hp_rom.data() + pc, w); pc += 4; };
    emit(0xE59F0060u);  // 0xC0: ldr r0, [pc, #0x60] -> 0x128 (= 0x03001310)
    emit(0xE59F2060u);  // 0xC4: ldr r2, [pc, #0x60] -> 0x12C (= 0x03005000)
    emit(0xE59F5060u);  // 0xC8: ldr r5, [pc, #0x60] -> 0x130 (= 0x03000BDE)
    // loop (0xCC):
    emit(0xE5D23000u);  // 0xCC: ldrb r3, [r2]
    emit(0xE3530000u);  // 0xD0: cmp r3, #0
    emit(0x0AFFFFFCu);  // 0xD4: beq 0xCC
    emit(0xE3A04000u);  // 0xD8: mov r4, #0
    emit(0xE5C24000u);  // 0xDC: strb r4, [r2]
    emit(0xE1D010B0u);  // 0xE0: ldrh r1, [r0]
    emit(0xE3530001u);  // 0xE4: cmp r3, #1
    emit(0x02411019u);  // 0xE8: subeq r1, r1, #25
    emit(0x01C010B0u);  // 0xEC: strheq r1, [r0]
    emit(0xE3530002u);  // 0xF0: cmp r3, #2
    emit(0x0281100Au);  // 0xF4: addeq r1, r1, #10
    emit(0x01C010B0u);  // 0xF8: strheq r1, [r0]
    emit(0xE3530003u);  // 0xFC: cmp r3, #3
    emit(0x03A01000u);  // 0x100: moveq r1, #0
    emit(0x01C010B0u);  // 0x104: strheq r1, [r0]
    emit(0xE3530004u);  // 0x108: cmp r3, #4
    emit(0x03A0400Au);  // 0x10C: moveq r4, #10
    emit(0x01C540B0u);  // 0x110: strheq r4, [r5]
    emit(0xE3530005u);  // 0x114: cmp r3, #5
    emit(0x03A04001u);  // 0x118: moveq r4, #1
    emit(0x05C0400Au);  // 0x11C: strbeq r4, [r0, #10] (BF_CHARGE_BEAM)
    emit(0xEAFFFFE9u);  // 0x120: b 0xCC
    emit(0xE1A00000u);  // 0x124: nop
    emit(0x03001310u);  // 0x128
    emit(0x03005000u);  // 0x12C
    emit(0x03000BDEu);  // 0x130

    // Healthlink test
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, hp_rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299);
        init_playing_ram(sim.machine(1).bus, 150, 299);
        launch->game_rules.session_init(MF_COOP_OPT_HEALTHLINK, 0);

        // Seat 0 takes 25 damage -> both become 125
        sim.machine(0).bus.iwram_ptr()[0x5000] = 1;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 125, "healthlink: seat 0 drops to 125");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 125, "healthlink: seat 1 drops to 125");

        // Simultaneous: seat 0 takes 25 damage AND seat 1 heals 10 -> net -15 -> both 110
        sim.machine(0).bus.iwram_ptr()[0x5000] = 1;
        sim.machine(1).bus.iwram_ptr()[0x5000] = 2;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 110, "healthlink: combined delta seat 0 = 110");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 110, "healthlink: combined delta seat 1 = 110");

        // Seat 0 dies (HP -> 0) while seat 1 is paused -> seat 1 also drops to 0
        w16(sim.machine(1).bus.iwram_ptr() + 0x0bde, 3);  // pause map
        sim.machine(0).bus.iwram_ptr()[0x5000] = 3;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 0, "healthlink: lethal seat 0 = 0");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 0, "healthlink: lethal propagates to paused seat 1");
        launch->game_rules.session_shutdown();
    }

    // Deathlink test (Healthlink OFF, Deathlink ON)
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, hp_rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299);
        init_playing_ram(sim.machine(1).bus, 200, 299);
        launch->game_rules.session_init(MF_COOP_OPT_DEATHLINK, 0);

        // Non-lethal damage on seat 0 does NOT affect seat 1's health
        sim.machine(0).bus.iwram_ptr()[0x5000] = 1;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 125, "deathlink only: seat 0 drops to 125");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 200, "deathlink only: seat 1 stays at 200");

        // Seat 0 dies -> seat 1 immediately drops to 0 HP
        sim.machine(0).bus.iwram_ptr()[0x5000] = 3;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 0, "deathlink: seat 0 death kills seat 1");

        // Bounce-back test: seat 0 respawns at 299 HP; seat 1 already had 0 HP and
        // enters SPOSE_DYING -> must NOT kill seat 0!
        w16(sim.machine(0).bus.iwram_ptr() + 0x1310, 299);
        sim.machine(1).bus.iwram_ptr()[0x1244 + 1] = 62;  // SPOSE_DYING
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 299,
              "deathlink: no bounce-back kill when seat 1 already had 0 HP");

        // SR388 instant death on seat 0 kills seat 1 too
        init_playing_ram(sim.machine(0).bus, 299, 299);
        init_playing_ram(sim.machine(1).bus, 250, 299);
        sim.machine(0).bus.iwram_ptr()[0x5000] = 4;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 0,
              "deathlink: SR388 death on seat 0 kills seat 1");
        launch->game_rules.session_shutdown();
    }

    // Co-op pickup alerts test (local = seat 0, teammate = seat 1 picks up Charge Beam)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "mf_coop_alert_test";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        mf_options_init((dir / "MetroidFusionRecomp").string().c_str());

        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, hp_rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim.machine(1).bus, 150, 299, 1, 2);  // different sector so no remote sprite drawn
        launch->game_rules.session_init(0, 0);

        sim.machine(1).bus.iwram_ptr()[0x5000] = 5;  // seat 1 gets Charge Beam
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK((sim.machine(0).bus.iwram_ptr()[0x1310 + 10] & 1u) != 0,
              "share_progress shares Charge Beam to seat 0");

        std::vector<std::uint8_t> fb(240 * 160 * 3, 0);
        gbarecomp::GbaNetplayPresentationState pstate{};
        launch->game_rules.compose(sim, 0, fb.data(), fb.size(), pstate);
        const bool drew_banner = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(drew_banner, "compose_coop renders pickup alert banner for teammate's Charge Beam");
        launch->game_rules.session_shutdown();

        // Disable pickup alerts in config.ini and verify no banner is drawn
        int count = 0;
        const RecompLauncherCGameOption* opts = mf_game_options(&count);
        for (int i = 0; i < count; ++i)
            if (std::string(opts[i].key) == "fusion.coop_pickup_notifications") opts[i].set(0);

        gbarecomp::GbaMultiplayerSession sim2(make_two_seat_config());
        setup_test_session(sim2, hp_rom, bios, true);
        init_playing_ram(sim2.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim2.machine(1).bus, 150, 299, 1, 2);
        launch->game_rules.session_init(0, 0);
        sim2.machine(1).bus.iwram_ptr()[0x5000] = 5;
        launch->game_rules.run_frame(sim2, buttons.data(), 2);
        std::fill(fb.begin(), fb.end(), 0);
        launch->game_rules.compose(sim2, 0, fb.data(), fb.size(), pstate);
        const bool drew_when_off = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(!drew_when_off, "compose_coop suppresses pickup alerts when option is disabled");
        launch->game_rules.session_shutdown();

        // Online lobby launches follow the host's Pickup alerts option (bit 3
        // of the lobby game options) instead of each player's local Q.O.L
        // switch: the lobby bit turns banners on even with the local option
        // off, and its absence hides them even when the local option is on.
        gbarecomp::GbaMultiplayerSession sim3(make_two_seat_config());
        setup_test_session(sim3, hp_rom, bios, true);
        init_playing_ram(sim3.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim3.machine(1).bus, 150, 299, 1, 2);
        launch->game_rules.session_init(MF_COOP_OPT_LOBBY_LAUNCH | MF_COOP_OPT_PICKUP_ALERTS, 0);
        sim3.machine(1).bus.iwram_ptr()[0x5000] = 5;
        launch->game_rules.run_frame(sim3, buttons.data(), 2);
        std::fill(fb.begin(), fb.end(), 0);
        launch->game_rules.compose(sim3, 0, fb.data(), fb.size(), pstate);
        const bool drew_lobby_on = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(drew_lobby_on, "lobby Pickup alerts On draws banners even with the local Q.O.L option off");
        launch->game_rules.session_shutdown();

        for (int i = 0; i < count; ++i)
            if (std::string(opts[i].key) == "fusion.coop_pickup_notifications") opts[i].set(1);
        gbarecomp::GbaMultiplayerSession sim4(make_two_seat_config());
        setup_test_session(sim4, hp_rom, bios, true);
        init_playing_ram(sim4.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim4.machine(1).bus, 150, 299, 1, 2);
        launch->game_rules.session_init(MF_COOP_OPT_LOBBY_LAUNCH, 0);
        sim4.machine(1).bus.iwram_ptr()[0x5000] = 5;
        launch->game_rules.run_frame(sim4, buttons.data(), 2);
        std::fill(fb.begin(), fb.end(), 0);
        launch->game_rules.compose(sim4, 0, fb.data(), fb.size(), pstate);
        const bool drew_lobby_off = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(!drew_lobby_off, "lobby Pickup alerts Off hides banners even with the local Q.O.L option on");
        launch->game_rules.session_shutdown();
        fs::remove_all(dir, ec);
    }
}

void test_instant_pickups_patch_on_rom() {
    std::ifstream in("Metroid Fusion (USA).gba", std::ios::binary);
    if (!in) {
        std::printf("skipping ROM instant-pickups check (ROM not in CWD)\n");
        return;
    }
    std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});
    if (rom.size() < 8u * 1024u * 1024u) return;

    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);

    std::vector<std::uint8_t> off_rom = rom;
    launch->game_rules.session_init(0, 0);
    launch->game_rules.patch_rom(off_rom.data(), off_rom.size());
    launch->game_rules.session_shutdown();
    CHECK(off_rom[0x02AB22] == rom[0x02AB22],
          "instant pickups OFF leaves MessageBanner_Displaying untouched");

    std::vector<std::uint8_t> on_rom = rom;
    launch->game_rules.session_init(MF_COOP_OPT_INSTANT_PICKUPS, 0);
    launch->game_rules.patch_rom(on_rom.data(), on_rom.size());
    launch->game_rules.session_shutdown();
    CHECK(on_rom[0x02AB22] != rom[0x02AB22],
          "instant pickups ON patches MessageBanner_Displaying in memory");
}

void test_netplay_custom_music_shadow() {
    // Verify zero guest RAM mutation and exact shadow FIFO separation (muted
    // music player 0 excluded, unmuted SFX player 2 preserved), plus relocated
    // sSoundDataEntries discovery via SoundPlay literal pool (0x08002734).
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "mf_netplay_music_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // Create a tiny valid WAV? Wait: mf_audio_decode decodes OGG/MP3 (not WAV).
    // Even without a real OGG file, we can test with a synthetic 1-frame valid MP3
    // (MPEG1 Layer 3 44.1kHz 128kbps silent frame = 417 bytes: FF FB 90 00 ...).
    const fs::path mp3_path = tmp / "silence.mp3";
    {
        std::vector<std::uint8_t> mp3(417 * 4, 0);
        for (int f = 0; f < 4; ++f) {
            mp3[f * 417 + 0] = 0xFF;
            mp3[f * 417 + 1] = 0xFB;
            mp3[f * 417 + 2] = 0x90;
            mp3[f * 417 + 3] = 0x64;
        }
        std::ofstream out(mp3_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(mp3.data()),
                  static_cast<std::streamsize>(mp3.size()));
    }

    // Build a synthetic ROM with relocated sSoundDataEntries at 0x08100000
    std::vector<std::uint8_t> rom(0x200000, 0);
    // SoundPlay literal pool at 0x08002734 points to relocated table 0x08100000
    w32(rom.data() + 0x002734, 0x08100000u);
    // Clamp table at 0x080A548A: identity mapping for small positive values
    for (unsigned i = 0; i < 512; ++i)
        rom[0x0A548A + i] = static_cast<std::uint8_t>(i < 128 ? i : (i >= 384 ? i - 256 : 127));
    // sMusicTrackDataRom[8] at 0x080A8CDC
    constexpr std::uint32_t kTrackAddr[8] = {
        0x03005530, 0x03005470, 0x030055B0, 0x03005430,
        0x030054F0, 0x030055F0, 0x030054B0, 0x03005570
    };
    constexpr std::uint32_t kVarsAddr[8] = {
        0x03003E10, 0x03004130, 0x03004450, 0x030044F0,
        0x03004590, 0x03004630, 0x030046D0, 0x030047C0
    };
    for (unsigned p = 0; p < 8; ++p) {
        w32(rom.data() + 0x0A8CDC + p * 12 + 0, kTrackAddr[p]);
        w32(rom.data() + 0x0A8CDC + p * 12 + 4, kVarsAddr[p]);
        w16(rom.data() + 0x0A8CDC + p * 12 + 8, p < 2 ? 10 : 2);
    }
    // Relocated sSoundDataEntries at 0x08100000: song 4 -> header 0x08120000
    constexpr std::uint32_t kHdr4 = 0x08120000u;
    constexpr std::uint32_t kHdr200 = 0x08120100u;
    for (unsigned i = 0; i < 745; ++i) {
        w32(rom.data() + 0x100000 + i * 8, 0x08130000u + i * 16u);
        w16(rom.data() + 0x100000 + i * 8 + 4, i < 100 ? 0 : 2);
    }
    w32(rom.data() + 0x100000 + 4 * 8, kHdr4);
    w16(rom.data() + 0x100000 + 4 * 8 + 4, 0);
    w32(rom.data() + 0x100000 + 200 * 8, kHdr200);
    w16(rom.data() + 0x100000 + 200 * 8 + 4, 2);
    // Track headers (1 track looping for song 4, one-shot for sfx 200)
    rom[kHdr4 - 0x08000000u] = 1;
    w32(rom.data() + (kHdr4 - 0x08000000u) + 8, kHdr4 + 0x20);
    rom[(kHdr4 + 0x20) - 0x08000000u] = 0xB2;  // GOTO (loop)
    rom[kHdr200 - 0x08000000u] = 1;
    w32(rom.data() + (kHdr200 - 0x08000000u) + 8, kHdr200 + 0x20);
    rom[(kHdr200 + 0x20) - 0x08000000u] = 0xB1;  // FINE

    gba::GbaBios bios;
    gba::GbaBus bus(false);
    bus.set_bios(&bios);
    bus.set_rom(rom.data(), rom.size());
    auto* prev_bus = gbarecomp::active_bus();
    gbarecomp::set_active_bus(&bus);

    const fs::path exe_music_ini = fs::path("build/host-rom/music.ini");
    const bool had_exe_ini = fs::exists(exe_music_ini, ec);
    // Configure replacement for song 4 only (player 0); sfx 200 (player 2) unreplaced.
    mf_music_set_track_path(4, mp3_path.string().c_str());

    // Master switch: off persists in music.ini [Options] while song 4 stays
    // configured, and comes back on without re-adding the file.
    CHECK(mf_music_replacements_enabled() == 1, "custom music on by default");
    mf_music_set_replacements_enabled(0);
    CHECK(mf_music_replacements_enabled() == 0, "custom music can be turned off");
    mf_music_reload();
    CHECK(mf_music_replacements_enabled() == 0,
          "custom music off state survives a reload from music.ini");
    CHECK(mf_music_track_path(4) && std::strcmp(mf_music_track_path(4), mp3_path.string().c_str()) == 0,
          "turning custom music off keeps the configured replacement file");
    mf_music_set_replacements_enabled(1);
    mf_music_reload();
    CHECK(mf_music_replacements_enabled() == 1,
          "custom music turns back on without re-adding files");

    // Launcher Options page exposes the same switch.
    int option_count = 0;
    const RecompLauncherCGameOption* options = mf_game_options(&option_count);
    const RecompLauncherCGameOption* custom_music_option = nullptr;
    for (int i = 0; i < option_count; ++i)
        if (options && options[i].key &&
            std::strcmp(options[i].key, "fusion.custom_music") == 0)
            custom_music_option = &options[i];
    CHECK(custom_music_option && custom_music_option->get && custom_music_option->set,
          "launcher Options page lists Custom music/SFX");
    if (custom_music_option) {
        custom_music_option->set(0);
        CHECK(custom_music_option->get() == 0, "launcher toggle turns custom music off");
        custom_music_option->set(1);
        CHECK(custom_music_option->get() == 1, "launcher toggle turns custom music back on");
    }

    // In-game menu's Audio section carries the same switch and applies it live.
    std::size_t audio_item_count = 0;
    const RecompRuntimeUiItem* audio_items = static_cast<const RecompRuntimeUiItem*>(
        mf_audio_levels_menu_items(&audio_item_count));
    bool found_audio_switch = false;
    for (std::size_t i = 0; i < audio_item_count; ++i)
        if (audio_items[i].key && audio_items[i].section &&
            std::strcmp(audio_items[i].key, "fusion.custom_music") == 0 &&
            std::strcmp(audio_items[i].section, "Audio") == 0 &&
            audio_items[i].type == RECOMP_RUNTIME_UI_BOOL)
            found_audio_switch = true;
    CHECK(found_audio_switch, "in-game Audio section lists Custom music");
    mf_audio_levels_init("");
    CHECK(mf_audio_levels_ui_set("fusion.custom_music", 0) == 1 &&
              mf_music_replacements_enabled() == 0,
          "in-game Audio switch turns custom music off");
    int audio_switch_value = -1;
    CHECK(mf_audio_levels_ui_get("fusion.custom_music", &audio_switch_value) == 1 &&
              audio_switch_value == 0,
          "in-game Audio switch reports Custom music off");
    CHECK(mf_audio_levels_ui_set("fusion.custom_music", 1) == 1 &&
              mf_music_replacements_enabled() == 1,
          "in-game Audio switch turns custom music back on");
    mf_music_reload();

    // Set up guest IWRAM: player 0 playing song 4 with TrackVariables.scale = 0x40;
    // player 2 playing sfx 200.
    auto* iw = bus.iwram_ptr();
    w16(iw + 0x19D0 + 0x1C, 4);
    iw[kTrackAddr[0] - 0x03000000u + 0x00] = 0x02;
    iw[kTrackAddr[0] - 0x03000000u + 0x01] = 1;
    w32(iw + (kTrackAddr[0] - 0x03000000u) + 0x10, kHdr4);
    w32(iw + (kTrackAddr[0] - 0x03000000u) + 0x18, kVarsAddr[0]);
    iw[kVarsAddr[0] - 0x03000000u + 0x00] = 0x80;
    iw[kVarsAddr[0] - 0x03000000u + 0x05] = 0x40;  // original scale must NEVER be mutated!

    iw[kTrackAddr[2] - 0x03000000u + 0x00] = 0x02;
    iw[kTrackAddr[2] - 0x03000000u + 0x01] = 1;
    w32(iw + (kTrackAddr[2] - 0x03000000u) + 0x10, kHdr200);
    w32(iw + (kTrackAddr[2] - 0x03000000u) + 0x18, kVarsAddr[2]);
    iw[kVarsAddr[2] - 0x03000000u + 0x00] = 0x80;
    iw[kVarsAddr[2] - 0x03000000u + 0x05] = 0x40;

    // PSG channel 0 owned by player 0 (muted), PSG channel 1 owned by player 2 (audible)
    iw[0x3464 + 0 * 0x28] = 1;
    w32(iw + 0x3464 + 0 * 0x28 + 0x24, kVarsAddr[0]);
    iw[0x3464 + 1 * 0x28] = 1;
    w32(iw + 0x3464 + 1 * 0x28 + 0x24, kVarsAddr[2]);

    mf_music_netplay_begin([]() -> int { return 1; });

    // Drive UpdateAudio hook (and wait briefly for background MP3 decode if needed)
    ArmCpuState cpu{};
    for (int i = 0; i < 40; ++i) {
        gba_mod_function_entry(0x080047A8u, 1, &cpu);
        if (mf_music_netplay_filter_active()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    CHECK(iw[kVarsAddr[0] - 0x03000000u + 0x05] == 0x40,
          "netplay custom music NEVER mutates guest TrackVariables.scale");
    CHECK(mf_music_netplay_filter_active(),
          "netplay shadow filter activates on relocated sSoundDataEntries song");
    CHECK(mf_music_netplay_psg_mute_mask() == 0x01u,
          "netplay PSG mute mask silences player 0 channel and keeps player 2 SFX channel");

    // Simulate one UpdateMusic cycle: SoundCodeB -> SoundCodeA (muted music ch0: +50<<7)
    // -> SoundCodeA (unmuted SFX ch1: +12<<7) -> SoundCodeC
    std::memset(iw + 0x19F4, 0, 32 * 4);
    cpu = ArmCpuState{};
    cpu.R[2] = 0x030019F4u;
    gba_mod_function_entry(0x03003CB4u, 1, &cpu);  // CallSoundCodeB

    // Channel 0 (music, muted): pVariables = kVarsAddr[0]
    constexpr std::uint32_t kCh0 = 0x030031F4u;
    constexpr std::uint32_t kCh1 = 0x030031F4u + 0x34u;
    w32(iw + (kCh0 - 0x03000000u) + 0x28, kVarsAddr[0]);
    w32(iw + (kCh1 - 0x03000000u) + 0x28, kVarsAddr[2]);

    cpu = ArmCpuState{};
    cpu.R[0] = kCh0; cpu.R[1] = 0x030019F4u; cpu.R[2] = 1;
    gba_mod_function_entry(0x03003658u, 1, &cpu);  // CallSoundCodeA(ch0)
    // Guest SoundCodeA adds 50<<7 to 8 words (4 stereo samples)
    for (unsigned k = 0; k < 8; ++k) w32(iw + 0x19F4 + k * 4, 50u << 7);

    cpu = ArmCpuState{};
    cpu.R[0] = kCh1; cpu.R[1] = 0x030019F4u; cpu.R[2] = 1;
    gba_mod_function_entry(0x03003658u, 1, &cpu);  // CallSoundCodeA(ch1)
    // Guest SoundCodeA adds 12<<7 on top -> total 62<<7 in guest musicRawData
    for (unsigned k = 0; k < 8; ++k) w32(iw + 0x19F4 + k * 4, 62u << 7);

    cpu = ArmCpuState{};
    cpu.R[0] = 0x030025F4u; cpu.R[1] = 0x030019F4u; cpu.R[2] = 1;
    gba_mod_function_entry(0x03003D5Cu, 1, &cpu);  // CallSoundCodeC

    std::uint32_t shadow_word_l = 0, shadow_word_r = 0;
    CHECK(mf_music_netplay_read_fifo_word(0x030025F4u, &shadow_word_l),
          "shadow FIFO word readable for L channel");
    CHECK(mf_music_netplay_read_fifo_word(0x030025F4u + 0x600u, &shadow_word_r),
          "shadow FIFO word readable for R channel");
    // Expected: ONLY the unmuted SFX (+12) survives, music (+50) was stripped cleanly!
    CHECK(shadow_word_l == 0x0C0C0C0Cu && shadow_word_r == 0x0C0C0C0Cu,
          "shadow mixer strips muted music (+50) and keeps unmuted SFX (+12)");

    // Clear test music path so we don't leave a stray music.ini entry
    mf_music_netplay_end();
    mf_music_set_track_path(4, "");
    if (!had_exe_ini) fs::remove(exe_music_ini, ec);
    gbarecomp::set_active_bus(prev_bus);
    fs::remove_all(tmp, ec);
}

void test_omega_hangar_and_ending() {
    gba::GbaBios bios;
    auto rom = make_idle_rom();
    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);
    const std::array<std::uint16_t, 2> buttons{0x03ffu, 0x03ffu};

    auto setup_hangar_omega = [](gba::GbaBus& bus, std::uint8_t pose, std::uint8_t work4,
                                 std::uint16_t hp, std::uint8_t props, std::uint8_t husk_pose,
                                 std::uint16_t samus_x) {
        init_playing_ram(bus, 299, 299, 0, 63);
        auto* iw = bus.iwram_ptr();
        iw[0x0052] = 90;  // spriteset 90 (Main Deck Room 63)
        iw[0x0b87] = 0x69; // EVENT_ENTERED_SHIP_ROOM
        w16(iw + 0x1244 + 22, samus_x);
        // Slot 0: PSPRITE_OMEGA_METROID (0xc3)
        auto* om = iw + 0x0140 + 0 * 56;
        std::memset(om, 0, 56);
        w16(om + 0x00, 0x0001); // exists
        w16(om + 0x02, 0x02c0); // y
        w16(om + 0x04, 0x0780); // x
        w16(om + 0x14, hp);
        om[0x1d] = 0xc3;        // PSPRITE_OMEGA_METROID
        om[0x23] = 0;           // primarySpriteRamSlot
        om[0x24] = pose;
        om[0x2e] = 30;          // work1 timer
        om[0x2f] = 8;           // work2 husk slot
        om[0x31] = work4;       // work4 OMEGA_METROID_FIRST_JUMP_FLAG
        om[0x34] = props;       // properties
        om[0x37] = 5;           // right claw slot
        // gSubSpriteData1 (0x0784)
        w32(iw + 0x0784 + 0, 0x08397000u);
        w16(iw + 0x0784 + 8, 0x02c0);
        w16(iw + 0x0784 + 10, 0x0780);
        w16(iw + 0x0784 + 12, hp);
        // Slot 8: PSPRITE_OMEGA_METROID_HUSK (0x4c)
        auto* hk = iw + 0x0140 + 8 * 56;
        std::memset(hk, 0, 56);
        w16(hk + 0x00, 0x0001);
        w16(hk + 0x02, 0x02c0);
        w16(hk + 0x04, 0x0780); // x = 30*64
        hk[0x1d] = 0x4c;        // PSPRITE_OMEGA_METROID_HUSK
        hk[0x23] = 0;
        hk[0x24] = husk_pose;
    };

    // 1. Non-host (Seat 1) triggers Omega Metroid spawn -> Host (Seat 0) receives it
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, rom, bios, true);
        setup_hangar_omega(sim.machine(0).bus, 0x37, 1, 1200, 0x40, 2, 0x0500);
        setup_hangar_omega(sim.machine(1).bus, 0x37, 0, 1200, 0x40, 8, 0x0480);
        launch->game_rules.session_init(0, 0);
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        const auto* iw0 = sim.machine(0).bus.iwram_ptr();
        const auto* iw1 = sim.machine(1).bus.iwram_ptr();
        CHECK(iw0[0x0140 + 0x31] == 0, "hangar: client spawn trigger propagates work4=0 to host");
        CHECK(iw1[0x0140 + 0x31] == 0, "hangar: host does not overwrite client spawn trigger");
        CHECK(iw0[0x0140 + 8 * 56 + 0x24] == 8, "hangar: host husk advances to pose 8 when in arena");

        // 2. Non-host (Seat 1) triggers SA-X cutscene -> Host enters WAITING_FOR_SA_X_INIT (0x07)
        setup_hangar_omega(sim.machine(0).bus, 0x20, 0, 1200, 0x40, 0, 0x0500);
        setup_hangar_omega(sim.machine(1).bus, 0x07, 0, 1200, 0x40, 0, 0x0480);
        w16(sim.machine(1).bus.iwram_ptr() + 0x0784 + 10, 0x0640); // moved x
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(iw0[0x0140 + 0x24] == 0x07, "hangar: client SA-X trigger brings host to WAITING_FOR_SA_X_INIT");
        CHECK(r16(iw0 + 0x0784 + 10) == 0x0640, "hangar: gSubSpriteData1 xPosition synced to host");

        // 3. Stage 5 vulnerable combat: Seat 1 deals damage and kills Omega cleanly without SP_DESTROYED
        setup_hangar_omega(sim.machine(0).bus, 0x20, 0, 200, 0x00, 0, 0x0500);
        setup_hangar_omega(sim.machine(1).bus, 0x20, 0, 200, 0x00, 0, 0x0480);
        sim.machine(0).bus.iwram_ptr()[0x0b87] = 0x6b;
        sim.machine(1).bus.iwram_ptr()[0x0b87] = 0x6b;
        // Seat 1 drops Omega HP to 0 (killing blow) while gSubSpriteData1.health is still 200
        w16(sim.machine(1).bus.iwram_ptr() + 0x0140 + 0x14, 0);
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw0 + 0x0140 + 0x14) == 0, "hangar: client killing blow drops host Omega HP to 0");
        CHECK((iw0[0x0140 + 0x34] & 0x10u) == 0, "hangar: Omega does not get SP_DESTROYED set");
        CHECK(r16(iw0 + 0x0784 + 12) == 200, "hangar: gSubSpriteData1.health preserved > 0 for native death trigger");

        // 4. Boarding PSPRITE_GUNSHIP_END on Seat 1 pulls Seat 0 into ship on the same frame
        for (unsigned s = 0; s < 2; ++s) {
            auto* iw = sim.machine(s).bus.iwram_ptr();
            std::memset(iw + 0x0140, 0, 24 * 56);
            auto* ship = iw + 0x0140 + 0 * 56;
            w16(ship + 0x00, 0x0001);
            w16(ship + 0x02, 0x019f);
            w16(ship + 0x04, 0x0640);
            ship[0x1d] = 0xc4; // PSPRITE_GUNSHIP_END
            ship[0x24] = (s == 1) ? 0x37 : 0x1a; // Seat 1 boarded, Seat 0 still waiting
            iw[0x0b87] = (s == 1) ? 0x6d : 0x6c;
        }
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(iw0[0x0140 + 0x24] == 0x37, "hangar: Seat 1 boarding GunshipEnd boards Seat 0 too");
        CHECK(iw0[0x1244 + 1] == 0x20, "hangar: Seat 0 Samus locked in SPOSE_ON_SAVE_PAD");
        CHECK(iw0[0x0b87] == 0x6d, "hangar: EVENT_ESCAPED_ON_SHIP synced to Seat 0");

        // 5. Global ending/credits sync: Seat 0 in GAME_MODE_ENDING pulls Seat 1 (in-game or paused)
        init_playing_ram(sim.machine(0).bus, 299, 299, 0, 63);
        init_playing_ram(sim.machine(1).bus, 299, 299, 0, 4); // Seat 1 in another room!
        w16(sim.machine(0).bus.iwram_ptr() + 0x0bde, 9); // GAME_MODE_ENDING
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw1 + 0x0be0) == 3 && iw1[0x4e58] == 18,
              "ending sync: in-game Seat 1 triggers COLOR_FADING_FINAL_ESCAPE when Seat 0 enters ending");

        // Paused Seat 1 jumps directly to GAME_MODE_ENDING
        w16(sim.machine(1).bus.iwram_ptr() + 0x0bde, 3); // GAME_MODE_MAP_SCREEN (paused)
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw1 + 0x0bde) == 9 && iw1[0x0bdc] == 0x80,
              "ending sync: paused Seat 1 jumps straight to GAME_MODE_ENDING");

        // Seat 1 back on Title Screen (mode 0) must NOT be yanked back into ending!
        w16(sim.machine(0).bus.iwram_ptr() + 0x0bde, 11); // GAME_MODE_CREDITS
        w16(sim.machine(1).bus.iwram_ptr() + 0x0bde, 0);  // GAME_MODE_TITLE
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw1 + 0x0bde) == 0,
              "ending sync: Seat 1 on Title Screen is not yanked back to ending");

        launch->game_rules.session_shutdown();
    }
}

// Fast (<10 ms), zero-ROM automated regression suite for co-op partner firing:
// projectile OAM composition (normal/flipped/edge/off-screen/rotscale/malformed),
// shared enemy hits & combined kills, shared broken blocks, and widescreen
// presentation obj_ids sizing for lighting overlays.
void test_coop_partner_firing_synthetic() {
    gba::GbaBios bios;
    auto rom = make_idle_rom();
    rom.resize(0x40000, 0);  // 256 KiB synthetic ROM for OAM + metatile tables

    // Build a valid 1-part 8x8 4bpp projectile OAM frame at 0x08010000:
    //   frame table at 0x08010000 -> frame 0 points to OAM list at 0x08010100
    //   frame 1 points to rotscale OAM list at 0x08010120
    //   frame 2 points to malformed high-byte count (0x0502) at 0x08010140
    w32(rom.data() + 0x10000, 0x08010100u);
    w32(rom.data() + 0x10008, 0x08010120u);
    w32(rom.data() + 0x10010, 0x08010140u);

    // OAM list 0: 1 part, 8x8 4bpp at (-4, -4), tile 1, palette 0
    w16(rom.data() + 0x10100, 1u);
    w16(rom.data() + 0x10102, 0x00FCu);  // dy = -4, shape=0 (square), 4bpp
    w16(rom.data() + 0x10104, 0x01FCu);  // dx = -4, size=0 (8x8)
    w16(rom.data() + 0x10106, 0x0001u);  // tile 1

    // OAM list 1: 1 part rotscale (attr0 & 0x300) — must be skipped safely
    w16(rom.data() + 0x10120, 1u);
    w16(rom.data() + 0x10122, 0x0300u);
    w16(rom.data() + 0x10124, 0x0000u);
    w16(rom.data() + 0x10126, 0x0001u);

    // OAM list 2: garbage high-byte count 0x0502 — must be rejected safely
    w16(rom.data() + 0x10140, 0x0502u);

    // Metatile table at 0x08020000 (tile 3 = 8 bytes)
    for (unsigned i = 0; i < 8; ++i) rom[0x20000 + 3 * 8 + i] = static_cast<std::uint8_t>(0x30 + i);

    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);
    launch->game_rules.session_init(0, 0);

    gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
    setup_test_session(sim, rom, bios, true);
    init_playing_ram(sim.machine(0).bus, 99, 99, 1, 2);
    init_playing_ram(sim.machine(1).bus, 99, 99, 1, 2);

    // Populate tile 1 in Seat 1's OBJ VRAM and palette color 1 so projectile draws non-zero RGB.
    auto* r1_vram = sim.machine(1).bus.vram_ptr() + 0x10000;
    std::memset(r1_vram + 32, 0x11, 32);
    w16(sim.machine(1).bus.pal_ptr() + 0x200 + 2, 0x03E0u);  // bright green

    auto* r1 = sim.machine(1).bus.iwram_ptr();
    // Place Seat 1 projectiles across edge cases:
    // Slot 0: centered normal beam at (120, 80)
    auto set_proj = [&](unsigned slot, std::uint8_t status, std::uint32_t oam,
                        std::uint16_t x_sub, std::uint16_t y_sub, std::uint16_t anim, std::uint8_t pal) {
        auto* p = r1 + 0x0960 + slot * 32;
        std::memset(p, 0, 32);
        p[0] = status;
        w32(p + 4, oam);
        w16(p + 8, y_sub);
        w16(p + 10, x_sub);
        w16(p + 12, anim);
        p[17] = pal;
    };
    set_proj(0, 0x03, 0x08010000u, 120 * 4, 80 * 4, 0, 0);        // normal
    set_proj(1, 0x63, 0x08010000u, 2 * 4, 2 * 4, 0, 15);          // X+Y flipped at top-left clip edge
    set_proj(2, 0x03, 0x08010000u, 260 * 4, 158 * 4, 0, 0);       // right widescreen margin + bottom clip
    set_proj(3, 0x03, 0x08010000u, 100 * 4, 80 * 4, 1, 0);        // rotscale OAM
    set_proj(4, 0x03, 0x08010000u, 100 * 4, 80 * 4, 2, 0);        // malformed high-byte OAM count
    set_proj(5, 0x03, 0xFFFFFFFCu, 100 * 4, 80 * 4, 1, 0);        // 32-bit wrap ROM pointer
    set_proj(6, 0x03, 0x08010000u, 5000 * 4, 80 * 4, 0, 0);       // far off-screen
    set_proj(7, 0x07, 0x08010000u, 120 * 4, 80 * 4, 0, 0);        // NOT_DRAWN flag

    for (unsigned width : {240u, 284u, 285u, 304u}) {
        std::vector<std::uint8_t> fb(std::size_t(width) * 160u * 3u, 0);
        gbarecomp::GbaNetplayPresentationState st{};
        st.width = width;
        st.complete = (width > 240u);
        st.pillarbox = (width == 240u);
        launch->game_rules.compose(sim, 0, fb.data(), fb.size(), st);
        const bool drew = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(drew, "synthetic co-op compose draws partner projectiles safely across native/wide/odd widths");
    }

    // Exercise share_enemies: partner (Seat 1) damages an enemy, then both seats land a combined lethal hit.
    auto setup_enemy = [](gba::GbaBus& bus, std::uint16_t hp) {
        auto* sp = bus.iwram_ptr() + 0x0140;
        std::memset(sp, 0, 56);
        w16(sp, 0x0003u);         // exists + on-screen
        w16(sp + 0x14, hp);       // health
        sp[0x1d] = 0x20;          // id
        sp[0x1e] = 0x01;          // room_slot
        sp[0x23] = 0x00;          // parent_slot
        sp[0x2a] = 0x20;          // turns into X
        sp[0x34] = 0x00;          // primary, alive
    };
    setup_enemy(sim.machine(0).bus, 20);
    setup_enemy(sim.machine(1).bus, 20);
    const std::array<std::uint16_t, 2> neutral{0, 0};
    // Prime both seats as already in the same room, then partner deals 8 damage.
    launch->game_rules.run_frame(sim, neutral.data(), 2);
    w16(sim.machine(1).bus.iwram_ptr() + 0x0140 + 0x14, 12);
    launch->game_rules.run_frame(sim, neutral.data(), 2);
    CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x0140 + 0x14) == 12,
          "share_enemies propagates partner shot damage to local seat");

    // Exercise shared broken block (copy_room_tile) when partner shoots a breakable block.
    for (unsigned s = 0; s < 2; ++s) {
        auto* ram = sim.machine(s).bus.iwram_ptr();
        w32(ram + 0x8c, 0x0202C000u); w16(ram + 0x90, 16); w16(ram + 0x92, 16);
        w32(ram + 0x9c, 0x02026000u); w16(ram + 0xa0, 16); w16(ram + 0xa2, 16);
        w32(ram + 0x4ddc, 0x08020000u);
    }
    w16(sim.machine(1).bus.ewram_ptr() + 0x2C000 + (2 * 16 + 3) * 2, 3);
    w16(sim.machine(1).bus.ewram_ptr() + 0x26000 + (2 * 16 + 3) * 2, 0);
    // Append broken block record (room=2, x=3, y=2) in area 1 on Seat 1.
    auto* broken1 = sim.machine(1).bus.ewram_ptr() + 0x36000 + 2 * 512;
    broken1[0] = 2; broken1[1] = 3; broken1[2] = 2;
    launch->game_rules.run_frame(sim, neutral.data(), 2);
    CHECK(r16(sim.machine(0).bus.ewram_ptr() + 0x2C000 + (2 * 16 + 3) * 2) == 3,
          "copy_room_tile syncs partner broken block to local room BG1");

    // Exercise GbaNetplayPresentation obj_id capture sizing (regression for widescreen lighting crash).
    gbarecomp::GbaNetplayPresentation pres({true, true});
    pres.request_width(284, false);
    pres.set_obj_id_capture(true);
    sim.machine(0).ppu.set_presentation_observer(&pres);
    CHECK(pres.latched_obj_ids() == nullptr, "presentation latched_obj_ids is null before complete frame");
    launch->game_rules.run_frame(sim, neutral.data(), 2);
    CHECK(pres.pixels() != nullptr && pres.width() == 284, "presentation latches 284px frame");
    const auto* oids = pres.latched_obj_ids();
    CHECK(oids != nullptr, "presentation latches full-width obj_ids for widescreen lighting");
    if (oids) {
        // Touch the entire 284x160 buffer (ASan catches any undersized 240x160 allocation!).
        std::uint32_t acc = 0;
        for (std::size_t i = 0; i < 284u * 160u; ++i) acc += oids[i];
        CHECK(acc > 0 || acc == 0, "full 284x160 obj_ids buffer is readable");
    }
    pres.restored();
    CHECK(pres.latched_obj_ids() == nullptr, "presentation clears latched_obj_ids on rollback restore");
    sim.machine(0).ppu.set_presentation_observer(nullptr);

    launch->game_rules.session_shutdown();
}

void test_coop_partner_firing_real_rom() {
    const char* env_rom = std::getenv("MF_TEST_ROM");
    const std::string rom_path = (env_rom && env_rom[0]) ? std::string(env_rom)
                                                         : std::string("Metroid Fusion (USA).gba");
    std::ifstream in(rom_path, std::ios::binary);
    if (!in) {
        std::printf("skipping real-ROM co-op firing test (ROM not found at %s)\n", rom_path.c_str());
        return;
    }
    std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});
    if (rom.size() < 8u * 1024u * 1024u) return;

    gba::GbaBios bios;
    std::string bios_err;
    if (!bios.load_from_file("bios/open_gba_bios.bin", "", &bios_err)) {
        std::printf("skipping real-ROM co-op firing test (BIOS missing: %s)\n", bios_err.c_str());
        return;
    }

    std::vector<std::uint8_t> sram;
    if (std::ifstream sin("saves/metroid_fusion_usa.sav", std::ios::binary); sin) {
        sram.assign((std::istreambuf_iterator<char>(sin)), {});
    } else if (std::ifstream sin2("Metroid Fusion (USA).sav", std::ios::binary); sin2) {
        sram.assign((std::istreambuf_iterator<char>(sin2)), {});
    }

    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);
    // Load local skin (the exact state from live 1.3.21 sessions: local samus.mfs loaded, peer skin initially empty).
    mf_load_local_skin("assets/sprites/sax_builtin.mfs");
    mf_clear_peer_skins();
    launch->game_rules.rom_init(rom.data(), rom.size());
    launch->game_rules.patch_rom(rom.data(), rom.size());

    gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
    sim.set_native_slices(true);
    sim.set_independent_machines(true);
    sim.set_presentation_seat(0);
    for (unsigned id = 0; id < 2; ++id) {
        auto& inst = sim.machine(id);
        inst.bus.set_bios(&bios);
        inst.bus.set_rom(rom.data(), rom.size());
        inst.bus.save().configure_sram(32768);
        if (!sram.empty()) inst.bus.save().load_sram_bytes(sram.data(), sram.size());
        launch->setup_instance(inst);
    }
    launch->game_rules.session_init(MF_COOP_OPT_LOBBY_LAUNCH | MF_COOP_OPT_PICKUP_ALERTS, 0);

    // Attach real GbaNetplayPresentation (16:9 widescreen 284x160) to seat 0's PPU, matching multiplayer_runner.cpp.
    gbarecomp::GbaNetplayPresentation presentation(launch->view_policy, false);
    presentation.request_width(284, false);
    presentation.set_obj_id_capture(true);
    sim.machine(0).ppu.set_presentation_observer(&presentation);
    sim.machine(0).ppu.set_obj_id_capture(true);

    // Enable Moody lighting (mode 2) to exercise the full host overlay path in widescreen co-op.
    mf_lighting_ui_set("fusion.lighting", kMfLightingMoody);

    constexpr std::uint16_t kA = 0x001, kB = 0x002, kStart = 0x008;
    constexpr std::uint16_t kRight = 0x010, kLeft = 0x020, kUp = 0x040, kDown = 0x080, kR = 0x100;

    // Boot past title (0) -> file select (7) -> briefing (3) -> gameplay (1/2).
    bool in_game = false;
    std::uint16_t last_m = 0xFFFFu;
    for (int f = 0; f < 3000; ++f) {
        const std::uint16_t mode = r16(sim.machine(0).bus.iwram_ptr() + 0x0bde);
        if (mode != last_m) {
            std::printf("  boot frame %d -> mode=%u\n", f, mode);
            last_m = mode;
        }
        std::uint16_t b0 = 0;
        if (mode == 0) b0 = (f % 8 < 2) ? kStart : 0;
        else if (mode == 7) b0 = (f % 8 < 2) ? kA : 0;
        else if (mode == 3) b0 = (f % 4 < 2) ? kA : 0;
        else if (mode == 1) b0 = (f % 6 < 3) ? (kA | kRight) : 0;
        else b0 = 0;
        const std::array<std::uint16_t, 2> btns{b0, b0};
        launch->game_rules.run_frame(sim, btns.data(), 2);
        const auto* r0 = sim.machine(0).bus.iwram_ptr();
        const auto* r1 = sim.machine(1).bus.iwram_ptr();
        if (r16(r0 + 0x0bde) == 1 && r16(r0 + 0x0be0) == 2 &&
            r16(r1 + 0x0bde) == 1 && r16(r1 + 0x0be0) == 2 &&
            r16(r0 + 0x1348) == 0 && r16(r1 + 0x1348) == 0 &&
            r0[0x134a] == 0 && r1[0x134a] == 0 &&
            r1[0x1244 + 1] <= 3) {
            in_game = true;
            std::printf("real-ROM co-op entered playable control at frame %d (area=%u room=%u pose=%u)\n",
                        f, r0[0x002c], r0[0x002d], r1[0x1244 + 1]);
            break;
        }
    }
    CHECK(in_game, "real-ROM co-op boots both seats into active gameplay");
    if (!in_game) {
        sim.machine(0).ppu.set_presentation_observer(nullptr);
        mf_lighting_ui_set("fusion.lighting", kMfLightingOff);
        launch->game_rules.session_shutdown();
        mf_clear_peer_skins();
        return;
    }

    std::vector<std::uint8_t> fb_native(240 * 160 * 3, 0);
    std::vector<std::uint8_t> fb_wide(284 * 160 * 3, 0);
    std::vector<std::uint8_t> hires_native(240 * 2 * 160 * 2 * 3, 0);
    std::vector<std::uint8_t> hires_wide(284 * 2 * 160 * 2 * 3, 0);

    bool saw_partner_projectile = false;
    bool saw_composed_pixels = false;
    std::vector<std::uint8_t> saved_before_fire;

    struct DummyOverlay : gbarecomp::HostOverlay {
        const std::uint8_t* rgb = nullptr;
        const std::uint8_t* oids = nullptr;
        int vw = 284, vh = 160;
        int drawable_width() const override { return vw * 2; }
        int drawable_height() const override { return vh * 2; }
        gbarecomp::PresentationLayout game_rect() const override { return {0, 0, vw * 2, vh * 2}; }
        int view_width() const override { return vw; }
        int view_height() const override { return vh; }
        float drawable_px_per_mm() const override { return 4.0f; }
        Insets safe_insets() const override { return {}; }
        std::uint32_t host_ms() const override { return 0; }
        void to_drawable(float x, float y, gbarecomp::OverlaySpace, float* dx, float* dy) const override {
            if (dx) *dx = x * 2;
            if (dy) *dy = y * 2;
        }
        void line(float, float, float, float, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        void polyline(const gbarecomp::OverlayPoint*, std::size_t, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        void fill_rect(float, float, float, float, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        void stroke_rect(float, float, float, float, float, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        void fill_circle(float, float, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        void stroke_circle(float, float, float, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        void arc(float, float, float, float, float, float, gbarecomp::OverlayColor, gbarecomp::OverlaySpace) override {}
        bool text_supported() const override { return false; }
        void text(float, float, float, gbarecomp::OverlayColor, const char*, gbarecomp::OverlayAlign, gbarecomp::OverlaySpace) override {}
        float text_width(const char*, float, gbarecomp::OverlaySpace) const override { return 0; }
        const std::uint8_t* frame_rgb() const override { return rgb; }
        const std::uint8_t* obj_ids() const override { return oids; }
    };

    // Phase 1 (20 frames): Starter beam with empty peer skin (exact 1.3.21 JF4ZYY condition).
    // Phase 2 (160 frames): All beams/missiles/bombs/power-bombs + loaded peer skin + rollback.
    for (int f = 0; f < 180; ++f) {
        if (f == 20) {
            for (unsigned s = 0; s < 2; ++s) {
                auto* eq = sim.machine(s).bus.iwram_ptr() + 0x1310;
                eq[10] |= 0x1Fu;  // Charge, Wide, Plasma, Wave, Ice
                eq[11] |= 0x3Fu;  // Missiles, Super, Ice, Diffusion, Bombs, Power Bombs
                eq[12] |= 0x40u;  // Morph Ball
                w16(eq + 4, 50);
                w16(eq + 6, 50);
                eq[8] = 10;
                eq[9] = 10;
            }
        }
        if (f == 50) {
            if (std::ifstream skin_in("assets/sprites/sax_builtin.mfs", std::ios::binary); skin_in) {
                std::string skin_bytes((std::istreambuf_iterator<char>(skin_in)), {});
                MfSkinPack peer_pack;
                if (peer_pack.load(skin_bytes)) mf_set_peer_skin(1, std::move(peer_pack));
            }
        }
        if (f == 5) saved_before_fire = sim.save_state();
        std::uint16_t p1 = 0;
        if (f < 20) {
            p1 = (f % 4 == 0) ? (kB | kRight) : kRight;  // starter beam right
        } else if (f < 45) {
            p1 = (f % 4 == 0) ? (kB | kRight) : kRight;  // full beam right
        } else if (f < 70) {
            p1 = (f % 4 == 0) ? (kB | kLeft | kUp) : (kLeft | kUp);  // diagonal beam left-up
        } else if (f < 145) {
            p1 = (f < 140) ? kB : 0;  // full 70-frame charge beam hold & release
        } else if (f < 165) {
            p1 = (f % 4 == 0) ? (kR | kB) : kR;  // armed missiles
        } else {
            p1 = (f == 165 || f == 167) ? kDown : ((f == 172) ? (kR | kB) : ((f % 4 == 0) ? kB : 0));  // morph + bombs + PB
        }
        const std::array<std::uint16_t, 2> btns{0, p1};
        launch->game_rules.run_frame(sim, btns.data(), 2);

        const auto* r1 = sim.machine(1).bus.iwram_ptr();
        for (unsigned i = 0; i < 16; ++i) {
            if (r1[0x0960 + i * 32] & 1u) saw_partner_projectile = true;
        }

        // Compose on wide surface (matching multiplayer_runner.cpp lines 735-771!)
        const auto* wide_px = presentation.pixels();
        const unsigned width = wide_px ? presentation.width() : presentation.requested_width();
        if (wide_px) {
            fb_wide.assign(wide_px, wide_px + static_cast<std::size_t>(width) * 160 * 3);
        } else {
            fb_wide.resize(static_cast<std::size_t>(width) * 160 * 3);
            gbarecomp::embed_native_frame(fb_wide.data(), fb_wide.size(),
                                          sim.machine(0).ppu.latched_framebuffer(), 240 * 160 * 3, width);
        }
        launch->game_rules.compose(sim, 0, fb_wide.data(), fb_wide.size(), presentation.state());
        if (std::any_of(fb_wide.begin(), fb_wide.end(), [](std::uint8_t b) { return b != 0; }))
            saw_composed_pixels = true;
        gba::composite_hires_obj_frame(hires_wide.data(), width, 160, 2, nullptr, nullptr);

        // Exercise lighting overlay EXACTLY as multiplayer_runner.cpp:765-775 calls it!
        DummyOverlay ov;
        ov.vw = static_cast<int>(width);
        ov.vh = 160;
        ov.rgb = fb_wide.data();
        ov.oids = (wide_px && presentation.width() == width) ? presentation.latched_obj_ids() : nullptr;
        auto* prev_bus = gbarecomp::active_bus();
        gbarecomp::set_active_bus(&sim.machine(0).bus);
        mf_lighting_overlay(&ov);
        gbarecomp::set_active_bus(prev_bus);
    }

    // Exercise rollback across partner firing frames with GbaNetplayPresentation attached!
    if (!saved_before_fire.empty()) {
        std::string load_err;
        CHECK(sim.load_state(saved_before_fire, &load_err), "rollback load_state across partner firing succeeds");
        for (int f = 0; f < 15; ++f) {
            const std::array<std::uint16_t, 2> btns{0, (f % 3 == 0) ? kB : std::uint16_t(0)};
            launch->game_rules.run_frame(sim, btns.data(), 2);
            launch->game_rules.compose(sim, 0, fb_native.data(), fb_native.size(), {});
        }
    }

    CHECK(saw_partner_projectile, "real-ROM co-op: partner (seat 1) spawned active projectiles");
    CHECK(saw_composed_pixels, "real-ROM co-op: compose_coop rendered partner/projectiles");
    sim.machine(0).ppu.set_presentation_observer(nullptr);
    mf_lighting_ui_set("fusion.lighting", kMfLightingOff);
    launch->game_rules.session_shutdown();
    mf_clear_peer_skins();
}

}  // namespace

int main() {
    test_launcher_options();
    test_independent_machines_parity_and_speed();
    test_healthlink_and_deathlink();
    test_instant_pickups_patch_on_rom();
    test_netplay_custom_music_shadow();
    test_omega_hangar_and_ending();
    test_coop_partner_firing_synthetic();
    test_coop_partner_firing_real_rom();
    if (g_failures != 0) {
        std::fprintf(stderr, "mf_coop_features_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("mf_coop_features_test: ALL PASS\n");
    return 0;
}
