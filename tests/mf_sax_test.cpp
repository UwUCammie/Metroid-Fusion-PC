// Unit tests for Roaming SA-X smart AI (sector BFS/interception, 2D raycast
// vision, in-room platforming navigation, reachability spawn selection, and
// strict Roaming-mode-only isolation).
#include "../src/mf_sax.cpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

void mf_radar_set_source(int, MfRadarSource, bool) {}
bool mf_prologue_active() { return false; }

// The difficulty module: the file's difficulty and its SA-X kill count.
int g_test_difficulty = kMfNormal;
int g_test_file_kills = -1;  // -1: no save file (the module is not active)
int mf_difficulty_current() { return g_test_difficulty; }
int mf_file_sax_kills() { return g_test_file_kills; }
void mf_file_set_sax_kills(int kills) { g_test_file_kills = kills; }

namespace {

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: CHECK FAILED: %s\n", __FILE__, __LINE__, #expr); \
    std::exit(1); \
} } while (0)

struct TestGrid {
    int w = 0, h = 0;
    std::vector<uint8_t> cells;

    TestGrid(int width, int height, uint8_t fill = mf_sax_ai::kClipAir)
        : w(width), h(height), cells(static_cast<size_t>(width * height), fill) {}

    void set(int x, int y, uint8_t v) {
        if (x >= 0 && x < w && y >= 0 && y < h) cells[static_cast<size_t>(y * w + x)] = v;
    }
    void fill_rect(int x0, int y0, int x1, int y1, uint8_t v) {
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                set(x, y, v);
    }
    uint8_t at(int x, int y) const {
        if (x < 0 || x >= w || y < 0) return mf_sax_ai::kClipSolid;
        if (y >= h) return mf_sax_ai::kClipAir;
        return cells[static_cast<size_t>(y * w + x)];
    }
    bool air(int x, int y) const { return at(x, y) == mf_sax_ai::kClipAir; }
    bool solid(int x, int y) const { return at(x, y) == mf_sax_ai::kClipSolid; }
    bool floor(int x, int y) const {
        const uint8_t t = at(x, y);
        return (t >= mf_sax_ai::kClipSolid && t <= mf_sax_ai::kClipLastSlope) ||
               t == mf_sax_ai::kClipPlatform;
    }
};

void test_sector_bfs_detour_and_intercept() {
    // Build a U-shaped sector map where a vertical void wall separates (5,5)
    // from Samus at (8,5), forcing a detour down to y=8 and back up.
    bool map[32][32] = {};
    for (int x = 5; x <= 9; ++x) map[8][x] = true;     // bottom bridge
    for (int y = 4; y <= 8; ++y) map[y][5] = true;     // left shaft
    for (int y = 4; y <= 8; ++y) map[y][9] = true;     // right shaft
    map[5][8] = true;                                  // Samus room
    map[5][7] = true;                                  // room to the left of Samus (disconnected from x=5)
    map[5][9] = true;                                  // room to the right of Samus

    auto is_room = [&](int x, int y) {
        return x >= 0 && x < 32 && y >= 0 && y < 32 && map[y][x];
    };
    const mf_sax_ai::MapRect samus_room{8, 5, 1, 1};

    // Hunter at (5,5): greedy Manhattan would fail (can't go right to (6,5)),
    // BFS routes DOWN to (5,6) around the U-bend!
    int nx = 0, ny = 0;
    CHECK(mf_sax_ai::choose_sector_step(5, 5, 5, 4, 8, 5, 0, 0, samus_room,
                                        100, 0, is_room, &nx, &ny));
    CHECK(nx == 5 && ny == 6);

    // Predictive interception: T-junction where Samus at (10,10) is heading RIGHT
    // (+1,0) into (11,10). Hunter at (10,11) should route toward (11,10)/(11,11)
    // to cut off her exit instead of stepping left toward (9,11).
    bool tmap[32][32] = {};
    for (int x = 8; x <= 13; ++x) tmap[10][x] = true;
    for (int x = 8; x <= 13; ++x) tmap[11][x] = true;
    auto is_t = [&](int x, int y) {
        return x >= 0 && x < 32 && y >= 0 && y < 32 && tmap[y][x];
    };
    const mf_sax_ai::MapRect t_room{10, 10, 1, 1};
    CHECK(mf_sax_ai::choose_sector_step(10, 11, 10, 12, 10, 10, 1, 0, t_room,
                                        100, 0, is_t, &nx, &ny));
    CHECK(nx == 11 && ny == 11);

    // Door-graph restriction: a step crossing a blocked boundary is
    // refused even though the minimap tile exists on the other side.
    {
        bool lmap[32][32] = {};
        for (int x = 0; x <= 4; ++x) lmap[3][x] = true;
        auto is_l = [&](int x, int y) {
            return x >= 0 && x < 32 && y >= 0 && y < 32 && lmap[y][x];
        };
        const mf_sax_ai::MapRect l_room{4, 3, 1, 1};
        auto no_cross = [](int x1, int y1, int x2, int y2) {
            return !(x1 == 1 && y1 == 3 && x2 == 2 && y2 == 3);
        };
        CHECK(mf_sax_ai::choose_sector_step_ex(1, 3, 0, 3, 4, 3, 0, 0, l_room,
                                               100, 0, is_l, no_cross, &nx, &ny));
        CHECK(nx == 0 && ny == 3);  // only retreat remains
        CHECK(mf_sax_ai::choose_sector_step(1, 3, 0, 3, 4, 3, 0, 0, l_room,
                                            100, 0, is_l, &nx, &ny));
        CHECK(nx == 2 && ny == 3);
    }
}

void test_2d_vision_and_aiming() {
    TestGrid g(24, 16);
    g.fill_rect(0, 14, 23, 15, mf_sax_ai::kClipSolid);  // floor
    auto solid = [&](int x, int y) { return g.solid(x, y); };

    // 1) Non-45-degree sightline (2 blocks higher, 4 blocks right): vanilla
    //    3-ray vision missed this completely; 2D raycast spots Samus cleanly!
    const int sax_x = 6 * 64 + 32, sax_y = 14 * 64;
    auto v = mf_sax_ai::evaluate_vision(sax_x, sax_y, true, false,
                                        10 * 64 + 32, 12 * 64, false, solid);
    CHECK(v.visible && v.samus_on_right && !v.samus_below);

    // 2) Solid pillar blocks line of sight completely.
    g.fill_rect(8, 9, 8, 13, mf_sax_ai::kClipSolid);
    v = mf_sax_ai::evaluate_vision(sax_x, sax_y, true, false,
                                   10 * 64 + 32, 12 * 64, false, solid);
    CHECK(!v.visible && !v.can_shoot);

    // 3) Stealth behind unalerted SA-X at 5 blocks still works; close proximity
    //    at 1.5 blocks behind triggers detection!
    v = mf_sax_ai::evaluate_vision(14 * 64, sax_y, true, false,
                                   9 * 64, sax_y, false, solid);
    CHECK(!v.visible);
    v = mf_sax_ai::evaluate_vision(14 * 64, sax_y, true, false,
                                   12 * 64 + 32, sax_y, false, solid);
    CHECK(v.visible && !v.samus_on_right);

    // 4) Clear horizontal shot sets DIAG_AIM_NONE and can_shoot = true.
    v = mf_sax_ai::evaluate_vision(12 * 64, sax_y, true, true,
                                   17 * 64, sax_y, false, solid);
    CHECK(v.visible && v.can_shoot && v.aim == mf_sax_ai::kDiagNone);
}

void test_room_platforming_brain() {
    // 1) Turnaround when Samus jumps over SA-X's head (3 blocks behind).
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 12 * 64 + 32, 12 * 64, true, 9 * 64 + 32, 12 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kTurnAround);
    }

    // 2) Drop down into a pit when Samus is below instead of jumping across!
    {
        TestGrid g(24, 16);
        g.fill_rect(0, 8, 9, 8, mf_sax_ai::kClipSolid);     // upper left ledge
        g.fill_rect(12, 8, 23, 8, mf_sax_ai::kClipSolid);   // upper right ledge
        g.fill_rect(0, 14, 23, 15, mf_sax_ai::kClipSolid);  // lower floor
        // SA-X approaching ledge edge x=9 facing right, Samus below at (11, 14).
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 9 * 64 + 40, 8 * 64, true, 11 * 64 + 32, 14 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kDropDown);

        // Same ledge, but Samus is ACROSS on the upper right ledge (15, 8) -> JUMP!
        nav = mf_sax_ai::plan_room_navigation(
            g, 9 * 64 + 40, 8 * 64, true, 15 * 64 + 32, 8 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump);
    }

    // 3) Proactive upward ledge jump on open floor (no wall directly in front!).
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);  // main floor
        g.fill_rect(12, 9, 18, 9, mf_sax_ai::kClipSolid);   // elevated platform 3 blocks up
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 10 * 64 + 32, 12 * 64, true, 15 * 64 + 32, 9 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump && nav.jump_arc == 3);
    }

    // 4) Morph Ball into a 1-block-tall floor tunnel leading to Samus!
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);  // floor
        g.fill_rect(10, 6, 14, 10, mf_sax_ai::kClipSolid);  // low overhang leaving y=11 open
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 9 * 64 + 40, 12 * 64, true, 17 * 64 + 32, 12 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kMorph);
    }

    // 5) Wall climb selects exact jump arc (5-block wall -> arc 3 high jump!).
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
        g.fill_rect(11, 7, 16, 11, mf_sax_ai::kClipSolid);  // 5-block wall
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 10 * 64 + 32, 12 * 64, true, 14 * 64 + 32, 7 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump && nav.jump_arc == 3);
    }

    // 6) NO SPINNING under a solid overhanging platform (exact scenario from screenshot):
    //    3-tile solid platform at x=10..12, y=9; Samus stands on top at (11, 8).
    //    SA-X underneath at (11, 11) facing right MUST keep running out to (13, 11)
    //    without turning back, then turn ONCE at (13, 11), then jump onto (12, 8)!
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);  // lower floor
        g.fill_rect(10, 9, 12, 9, mf_sax_ai::kClipSolid);   // 3-tile solid platform
        // Directly under Samus at x=11 facing right: continue running right!
        auto n1 = mf_sax_ai::plan_room_navigation(
            g, 11 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 9 * 64);
        CHECK(n1.reachable && n1.action == mf_sax_ai::NavAction::kContinue);
        // Still under right edge at x=12 facing right: continue running out!
        auto n2 = mf_sax_ai::plan_room_navigation(
            g, 12 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 9 * 64);
        CHECK(n2.reachable && n2.action == mf_sax_ai::NavAction::kContinue);
        // Clear of overhang at x=13 facing right: turn around ONCE to face platform!
        auto n3 = mf_sax_ai::plan_room_navigation(
            g, 13 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 9 * 64);
        CHECK(n3.reachable && n3.action == mf_sax_ai::NavAction::kTurnAround);
        // Now at x=13 facing LEFT: jump straight up onto the platform (arc 3)!
        auto n4 = mf_sax_ai::plan_room_navigation(
            g, 13 * 64 + 32, 12 * 64, false, 11 * 64 + 32, 9 * 64);
        CHECK(n4.reachable && n4.action == mf_sax_ai::NavAction::kJump &&
              n4.jump_arc == 3 && n4.land_by == 8);
    }

    // 7) Pass-through platform (CLIPDATA_TYPE_PASS_THROUGH_BOTTOM = 12):
    //    SA-X directly underneath Samus jumps straight up through it immediately!
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
        g.fill_rect(10, 10, 12, 10, mf_sax_ai::kClipPlatform);  // 2-block pass-through platform
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 11 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 10 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump &&
              nav.jump_arc == 2 && nav.land_bx == 11 && nav.land_by == 9);
    }

    // 8) Tall vertical shaft climb (> 6 blocks, Space-Jump climb):
    //    Ledge 8 blocks above SA-X -> returns NavAction::kClimb with arc 3!
    {
        TestGrid g(24, 20);
        g.fill_rect(0, 18, 23, 19, mf_sax_ai::kClipSolid);   // floor y=18 (stand y=17)
        g.fill_rect(12, 10, 20, 10, mf_sax_ai::kClipSolid);  // high ledge 8 blocks up (stand y=9)
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 11 * 64 + 32, 18 * 64, true, 15 * 64 + 32, 10 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kClimb &&
              nav.jump_arc == 3 && nav.land_by == 9);
    }
}

void test_reachable_spawn_selection() {
    // Room split by an impassable solid wall at x=12: Samus is on the left
    // (x=3), right side (x=15..20) is sealed off. Reachable spawn picker MUST
    // pick a spot on the reachable left side (x <= 10), never the sealed pocket!
    TestGrid g(24, 14);
    g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
    g.fill_rect(12, 0, 12, 12, mf_sax_ai::kClipSolid);
    int bx = 0, by = 0;
    CHECK(mf_sax_ai::choose_reachable_spawn(g, 3, 11, 6, 12345u, &bx, &by));
    CHECK(bx >= 9 && bx <= 10 && by == 11);
}

void test_roaming_isolation_and_super_missile_combo() {
    // Build a minimal fake ROM with Thumb push prologues at the verified SA-X
    // hook addresses and enough space for the SA-X GFX/PAL range.
    std::vector<uint8_t> fake_rom(0x300000u, 0);
    auto mark_thumb_push = [&](uint32_t addr) {
        const size_t off = addr - 0x08000000u;
        fake_rom[off] = 0x10;
        fake_rom[off + 1] = 0xB5;  // push {r4, lr}
    };
    for (uint32_t addr : {kSpriteLoadRoomSprites, kSpriteUpdate,
                          kSaXSeeAndLocateSamus, kSaXChaseCheck,
                          kSaXArcCheckCollisionRunning, kSaXArc,
                          kSaXArcDelayBeforeShootingBeamInit,
                          kSaXArcShootingBeamInit,
                          kEventPowerBombsDownloaded, kEventEngagedSaXArc,
                          kFadeToTrack, kElevatorPad}) {
        mark_thumb_push(addr);
    }

    // 1) When roaming=false, mf_sax_init leaves g_enabled=false and enables
    //    ZERO hooks — normal gameplay is 100% untouched.
    gba_mod_disable_all_function_hooks();
    mf_sax_init(fake_rom.data(), fake_rom.size(), false, 1, false);
    CHECK(!g_enabled);
    CHECK(!gba_mod_function_hook_enabled("mf-sax-vision"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-chase-check"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-run-col"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-ai"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-frozen-aim"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-frozen-shoot"));

    // 2) Enable Roaming SA-X mode and bind an active guest bus.
    gba::GbaBus bus;
    bus.set_rom(fake_rom.data(), fake_rom.size());
    gbarecomp::set_active_bus(&bus);
    mf_sax_init(fake_rom.data(), fake_rom.size(), true, 1, false);
    CHECK(g_enabled);
    CHECK(gba_mod_function_hook_enabled("mf-sax-vision"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-chase-check"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-run-col"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-frozen-aim"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-frozen-shoot"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-elev-pad"));

    ArmCpuState cpu{};
    cpu.R[14] = 0x08019A01u;
    cpu.R[15] = kSaXSeeAndLocateSamus;

    // 3) Scripted story SA-X (roomSlot != kMarker) MUST be completely ignored
    //    by every hook even when Roaming SA-X mode is enabled!
    w8(gCurrentSprite + kRoomSlot, 0x03);
    w8(gSaXVision + 0x02, 0xAA);
    CHECK(on_sax_vision(kSaXSeeAndLocateSamus, 1, &cpu) == 0);
    CHECK(r8(gSaXVision + 0x02) == 0xAA);
    CHECK(on_sax_chase_check(kSaXChaseCheck, 1, &cpu) == 0);
    CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 0);
    CHECK(on_sax_frozen_aim(kSaXArcDelayBeforeShootingBeamInit, 1, &cpu) == 0);
    CHECK(on_sax_frozen_shoot(kSaXArcShootingBeamInit, 1, &cpu) == 0);
    CHECK(on_sax_ai(kSaXArc, 1, &cpu) == 0);

    // 3b) Chase check hook (unk_15dd4) for roaming SA-X does NOT force a 0x39
    //     turnaround when Samus is behind (BFS handles turns without spinning!).
    w8(gCurrentSprite + kRoomSlot, kMarker);
    w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | kStatusFacingRight | kStatusDetected);
    w8(gCurrentSprite + kPose, kPoseRunning);
    w16(gCurrentSprite + kX, 12 * 64);
    w16(gCurrentSprite + kY, 12 * 64);
    w16(kSamusX, 10 * 64);
    w16(kSamusY, 9 * 64);
    w8(gSaXVision + 0x02, 1);  // inYRange
    w8(gSaXVision + 0x04, 0);  // samus behind (left)
    CHECK(on_sax_chase_check(kSaXChaseCheck, 1, &cpu) == 1);
    CHECK(cpu.R[0] == 0u);
    CHECK(r8(gCurrentSprite + kPose) == kPoseRunning);  // did NOT hijack into 0x39!

    // 4) Roaming SA-X (roomSlot == kMarker) freezing Samus on the RIGHT faces
    //    RIGHT (fixing stock SaXArc's left-only bug) and spawns a right-facing
    //    Super Missile (SSPRITE_SA_X_SUPER_MISSILE = 0x01, X_FLIP set).
    w8(gCurrentSprite + kRoomSlot, kMarker);
    w8(gCurrentSprite + kRamSlot, 0);
    w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | kStatusDetected);  // facing left initially
    w16(gCurrentSprite + kX, 6 * 64);
    w16(gCurrentSprite + kY, 12 * 64);
    w8(gCurrentSprite + kWork2, mf_sax_ai::kDiagNone);
    w16(kSamusX, 10 * 64);  // Samus is to the RIGHT!
    w16(kSamusY, 12 * 64);

    CHECK(on_sax_frozen_aim(kSaXArcDelayBeforeShootingBeamInit, 1, &cpu) == 1);
    CHECK((r16(gCurrentSprite + kStatus) & kStatusFacingRight) != 0);
    CHECK(r16(gSaXData + 0x08) == kKeyRight);
    CHECK(r8(gSaXData + 0x04) == 1);  // missilesArmed
    CHECK(r8(gCurrentSprite + kPose) == kPoseMissileDelay);

    // Clear sprite slots, then fire the Super Missile!
    std::memset(bus.iwram_ptr() + (gSpriteData - 0x03000000u), 0, kMaxSprites * kSpriteSize);
    CHECK(on_sax_frozen_shoot(kSaXArcShootingBeamInit, 1, &cpu) == 1);
    CHECK(r8(gCurrentSprite + kPose) == kPoseMissileShoot);
    CHECK((r16(gSpriteData + kStatus) & (kStatusExists | kStatusXFlip)) ==
          (kStatusExists | kStatusXFlip));
    CHECK(r8(gSpriteData + kSpriteId) == kSSpriteSaXSuperMissile);
    CHECK(r8(gSpriteData + kProperties) == kSecondarySprite);
    CHECK(r16(gSpriteData + kX) > r16(gCurrentSprite + kX));

    gba_mod_disable_all_function_hooks();
    gbarecomp::set_active_bus(nullptr);
}

void test_long_corridor_and_tall_shaft_bfs() {
    // 1) Long 70-block corridor where SA-X (x=4) and Samus (x=64) are >48 blocks
    //    apart with an overhanging wall at x=12 requiring a jump. BFS must keep
    //    SA-X inside the window and project the goal to the window edge instead
    //    of dropping out with reachable=false.
    TestGrid g(70, 14);
    for (int x = 0; x < 70; ++x) g.set(x, 12, mf_sax_ai::kClipSolid);
    // 2-block-high step wall at x=12 (y=11, y=10)
    g.set(12, 11, mf_sax_ai::kClipSolid);
    g.set(12, 10, mf_sax_ai::kClipSolid);
    auto nav = mf_sax_ai::plan_room_navigation(
        g, 11 * 64 + 32, 12 * 64, true, 64 * 64 + 32, 12 * 64);
    CHECK(nav.reachable);
    CHECK(nav.action == mf_sax_ai::NavAction::kJump);
    CHECK(nav.land_bx == 12);
    CHECK(nav.land_by == 9);

    // 2) Reverse direction: SA-X at x=64 facing right while Samus is at x=4
    //    must still use BFS and turn around toward the left edge.
    auto nav_rev = mf_sax_ai::plan_room_navigation(
        g, 64 * 64 + 32, 12 * 64, true, 4 * 64 + 32, 12 * 64);
    CHECK(nav_rev.reachable);
    CHECK(nav_rev.action == mf_sax_ai::NavAction::kTurnAround);

    // 3) Tall 44-block shaft with staggered pass-through platforms where SA-X is
    //    at bottom (y=41) and Samus is at top (y=4): >32 blocks apart vertically.
    TestGrid shaft(16, 44);
    for (int x = 0; x < 16; ++x) shaft.set(x, 42, mf_sax_ai::kClipSolid);
    for (int y = 4; y <= 40; y += 3) {
        for (int x = 4; x <= 11; ++x) shaft.set(x, y, mf_sax_ai::kClipPlatform);
    }
    auto nav_up = mf_sax_ai::plan_room_navigation(
        shaft, 7 * 64 + 32, 42 * 64, true, 7 * 64 + 32, 4 * 64);
    CHECK(nav_up.reachable);
    CHECK(nav_up.action == mf_sax_ai::NavAction::kJump ||
          nav_up.action == mf_sax_ai::NavAction::kClimb);
    CHECK(nav_up.land_by < 41);
}

}  // namespace

void test_fight_health_and_kills() {
    g_boss_health = 350;
    g_test_difficulty = kMfNormal;
    CHECK(full_health() == 350);
    g_test_difficulty = kMfEasy;
    CHECK(full_health() == 175);
    g_test_difficulty = kMfNormal;

    // Without a save file the state's own count is used.
    State s{};
    g_test_file_kills = -1;
    s.kills = 3;
    CHECK(kills(s) == 3);
    CHECK(!retired(s));

    // The save file's count wins, and kills are written back to it.
    g_test_file_kills = 7;
    CHECK(kills(s) == 7);
    add_kill(s);
    CHECK(g_test_file_kills == 8 && s.kills == 8);
    CHECK(!retired(s));
    add_kill(s);
    CHECK(g_test_file_kills == kKillsToRetire);
    CHECK(retired(s));
    // The count saturates at what the save byte can hold.
    g_test_file_kills = 15;
    add_kill(s);
    CHECK(g_test_file_kills == 15);

    // The retail game keeps it dormant until the SA-X elevator cutscene.
    gba::GbaBus bus;
    gbarecomp::set_active_bus(&bus);
    g_test_file_kills = 0;
    g_story_gate = true;
    w8(gEventCounter, kEventSaXElevatorCutsceneEnds - 1);
    CHECK(!story_ready() && dormant(s));
    w8(gEventCounter, kEventSaXElevatorCutsceneEnds);
    CHECK(story_ready() && !dormant(s));
    g_story_gate = false;  // randomizers and hacks: no story gate
    w8(gEventCounter, 0);
    CHECK(story_ready() && !dormant(s));
    g_test_file_kills = kKillsToRetire;
    CHECK(dormant(s));
    gbarecomp::set_active_bus(nullptr);

    // Losing it heals it.
    s.hp = 100;
    s.fight = kFightKnockback;
    lose(s);
    CHECK(s.hp == 0 && s.fight == kFightNone);
    g_test_file_kills = -1;
}

void test_anti_shimmy_and_run_collision_hook() {
    // 1) Anti-shimmy direction commitment: wide solid ceiling/overhang above SA-X
    //    with left ramp slightly shorter by 1 step than right ramp. Moving RIGHT
    //    still makes strict progress, so SA-X MUST stay committed right instead
    //    of oscillating left/right as Samus shifts 1 block on top!
    {
        TestGrid g(26, 14);
        g.fill_rect(0, 12, 25, 13, mf_sax_ai::kClipSolid);  // lower floor
        g.fill_rect(8, 9, 17, 9, mf_sax_ai::kClipSolid);    // 10-block solid bridge
        // SA-X at x=12 facing right; Samus slightly left-of-center at x=12 on top:
        // left escape is 5 blocks (to x=7), right escape is 6 blocks (to x=18) -> diff 1.
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 12 * 64 + 32, 12 * 64, true, 12 * 64 + 32, 9 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kContinue);
    }

    // 2) Expanded aggressive vision: sees Samus at 12 blocks (wandering) and
    //    14 blocks (alert), plus 3-block close-proximity behind detection.
    {
        TestGrid g(30, 14);
        g.fill_rect(0, 12, 29, 13, mf_sax_ai::kClipSolid);
        auto solid = [&](int x, int y) { return g.solid(x, y); };
        auto v_wander = mf_sax_ai::evaluate_vision(4 * 64, 12 * 64, true, false,
                                                   16 * 64, 12 * 64, false, solid);
        CHECK(v_wander.visible);
        auto v_alert = mf_sax_ai::evaluate_vision(4 * 64, 12 * 64, true, true,
                                                  18 * 64, 12 * 64, false, solid);
        CHECK(v_alert.visible);
        auto v_close = mf_sax_ai::evaluate_vision(10 * 64, 12 * 64, true, false,
                                                  7 * 64, 12 * 64, false, solid);
        CHECK(v_close.visible);
    }

    // 3) on_sax_run_collision hook: does NOT force stock's 1.875-block turnaround
    //    in front of a tall wall (so BFS can approach and Space-Jump-climb it!),
    //    and DOES drop cleanly into kPoseFallingInit when stepping off a ledge.
    {
        std::vector<uint8_t> fake_rom(0x300000u, 0);
        // Collision lookup table in ROM at 0x08200000: index 0=air, 1=solid.
        fake_rom[0x200000u] = 0;
        fake_rom[0x200001u] = 1;
        gba::GbaBus bus;
        bus.set_rom(fake_rom.data(), fake_rom.size());
        gbarecomp::set_active_bus(&bus);
        g_enabled = true;

        // 20x14 clipmap in EWRAM at 0x02026000: solid floor y=12 (with pit at x=14..19),
        // tall wall at x=12, y=0..11.
        constexpr uint32_t kClipAddr = 0x02026000u;
        w32(gClipDecomp, kClipAddr);
        w32(gClipCollisions, 0x08200000u);
        w32(gClipBehaviors, 0x08200000u);
        w16(gClipWidth, 20);
        w16(gClipHeight, 14);
        std::memset(bus.ewram_ptr() + 0x26000u, 0, 20 * 14 * 2);
        auto set_tile = [&](int x, int y, uint16_t v) {
            w16(kClipAddr + static_cast<uint32_t>(y * 20 + x) * 2u, v);
        };
        for (int x = 0; x <= 13; ++x) set_tile(x, 12, 1);
        for (int y = 0; y <= 11; ++y) set_tile(12, y, 1);

        ArmCpuState cpu{};
        cpu.R[14] = 0x0801977Du;

        // 1.5 blocks before tall wall (x = 10.5 blocks): stock would force 0x39
        // turnaround here; our hook keeps kPoseRunning!
        w8(gCurrentSprite + kRoomSlot, kMarker);
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | kStatusFacingRight | kStatusDetected);
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, 10 * 64 + 32);
        w16(gCurrentSprite + kY, 12 * 64);
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseRunning);

        // Directly touching wall edge (x = 11*64 + 40 -> probe at 12*64 + 12): turns!
        w16(gCurrentSprite + kX, 11 * 64 + 40);
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseTurnChaseInit);

        // Stepped off ledge over pit (x = 14*64 + 32): drops cleanly to kPoseFallingInit!
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, 14 * 64 + 32);
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseFallingInit);

        g_enabled = false;
        gbarecomp::set_active_bus(nullptr);
    }
}

void test_no_swivel_bit_constants_and_pursuit_loop() {
    // 1) Guard exact GBA SPRITE_STATUS_* and SPOSE_* bit/enum values against
    //    the Metroid Fusion decomp so constant typos can never silently break
    //    both runtime and unit tests simultaneously.
    CHECK(kStatusMosaic == (1u << 5));
    CHECK(kStatusXFlip == (1u << 6));
    CHECK(kStatusFacingRight == (1u << 9));
    CHECK(kStatusDetected == (1u << 10));
    CHECK(kStatusHidden == (1u << 13));
    CHECK(kStatusIgnoreProjectiles == (1u << 15));
    CHECK(kSamusPoseUsingElevator == 23u);

    std::vector<uint8_t> fake_rom(0x300000u, 0);
    fake_rom[0x200000u] = 0;  // air
    fake_rom[0x200001u] = 1;  // solid
    gba::GbaBus bus;
    bus.set_rom(fake_rom.data(), fake_rom.size());
    gbarecomp::set_active_bus(&bus);
    g_enabled = true;
    g_nav_cache = {};

    constexpr uint32_t kClipAddr = 0x02026000u;
    auto init_flat_room = [&](int w, int h, int floor_y) {
        w32(gClipDecomp, kClipAddr);
        w32(gClipCollisions, 0x08200000u);
        w32(gClipBehaviors, 0x08200000u);
        w16(gClipWidth, static_cast<uint16_t>(w));
        w16(gClipHeight, static_cast<uint16_t>(h));
        std::memset(bus.ewram_ptr() + 0x26000u, 0, static_cast<size_t>(w * h * 2));
        for (int x = 0; x < w; ++x)
            w16(kClipAddr + static_cast<uint32_t>(floor_y * w + x) * 2u, 1);
    };

    ArmCpuState cpu{};
    cpu.R[14] = 0x080199B5u;

    // 2) Multi-frame pursuit toward Samus on the RIGHT AND LEFT using real GBA
    //    bit 9 (0x0200 = SPRITE_STATUS_FACING_RIGHT). Previously kStatusFacingRight
    //    was 1<<6 so SA-X thought she always faced left and swiveled forever!
    for (int dir_case = 0; dir_case < 2; ++dir_case) {
        const bool samus_on_right = (dir_case == 0);
        init_flat_room(24, 14, 12);
        State s{};
        reset(s, 0);
        s.present = 1;
        s.mode = kChasing;
        save(s);

        // Start facing AWAY from Samus so she must execute exactly ONE turn,
        // then sprint straight to Samus without ever swiveling again.
        const uint16_t start_x = samus_on_right ? (4 * 64 + 32) : (19 * 64 + 32);
        const uint16_t target_x = samus_on_right ? (18 * 64 + 32) : (5 * 64 + 32);
        uint16_t init_status = kStatusExists | kStatusOnScreen | (1u << 10);  // detected
        if (!samus_on_right) init_status |= (1u << 9);  // facing right when Samus is left

        w8(gCurrentSprite + kRoomSlot, kMarker);
        w16(gCurrentSprite + kStatus, init_status);
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, start_x);
        w16(gCurrentSprite + kY, 12 * 64);
        w8(gCurrentSprite + kWork3, 0);
        w16(kSamusX, target_x);
        w16(kSamusY, 12 * 64);
        w8(kSamusPose, 0);  // standing

        int turns = 0;
        for (int frame = 0; frame < 140; ++frame) {
            w16(gFrameCounter16, static_cast<uint16_t>(frame));
            on_sax_ai(kSaXArc, 1, &cpu);
            const uint8_t pose = r8(gCurrentSprite + kPose);
            if (pose == kPoseTurnChaseInit) {
                ++turns;
                // Simulate SaXArcTurningAroundChase flipping real GBA bit 9!
                const uint16_t st = r16(gCurrentSprite + kStatus) ^ (1u << 9);
                w16(gCurrentSprite + kStatus, st);
                w8(gCurrentSprite + kPose, kPoseRunningInit);
                continue;
            }
            if (pose == kPoseRunningInit) {
                w8(gCurrentSprite + kPose, kPoseRunning);
            }
            if (r8(gCurrentSprite + kPose) == kPoseRunning) {
                on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu);
                if (r8(gCurrentSprite + kPose) == kPoseRunning) {
                    const bool fr = (r16(gCurrentSprite + kStatus) & (1u << 9)) != 0;
                    const uint16_t cur_x = r16(gCurrentSprite + kX);
                    w16(gCurrentSprite + kX, static_cast<uint16_t>(fr ? cur_x + 8 : cur_x - 8));
                }
            }
            if (std::abs(int(r16(gCurrentSprite + kX)) - int(target_x)) <= 32) break;
        }
        CHECK(turns == 1);
        CHECK(std::abs(int(r16(gCurrentSprite + kX)) - int(target_x)) <= 32);
    }

    // 3) Right-facing Super Missile spawn must set SPRITE_STATUS_X_FLIP (bit 6,
    //    0x0040) and MUST NOT set SPRITE_STATUS_MOSAIC (bit 5, 0x0020).
    {
        std::memset(bus.iwram_ptr() + (gSpriteData - 0x03000000u), 0, kMaxSprites * kSpriteSize);
        w8(gCurrentSprite + kRoomSlot, kMarker);
        w8(gCurrentSprite + kRamSlot, 2);
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | (1u << 9) | (1u << 10));
        w16(gCurrentSprite + kX, 6 * 64);
        w16(gCurrentSprite + kY, 12 * 64);
        w8(gCurrentSprite + kWork2, mf_sax_ai::kDiagNone);
        CHECK(on_sax_frozen_shoot(kSaXArcShootingBeamInit, 1, &cpu) == 1);
        const uint16_t m_status = r16(gSpriteData + kStatus);
        CHECK((m_status & (1u << 6)) != 0);   // X_FLIP set
        CHECK((m_status & (1u << 5)) == 0);   // MOSAIC not set
    }

    // 4) Blocked wall + Samus > 3.5 blocks behind wall: hitting wall sets
    //    turn_cooldown and SA-X MUST run away instead of swiveling back into wall!
    {
        init_flat_room(24, 14, 12);
        // Full-height solid wall at x=12 blocking Samus at x=18.
        for (int y = 0; y <= 11; ++y)
            w16(kClipAddr + static_cast<uint32_t>(y * 24 + 12) * 2u, 1);
        State s{};
        reset(s, 0);
        s.present = 1;
        s.mode = kChasing;
        save(s);

        w8(gCurrentSprite + kRoomSlot, kMarker);
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | (1u << 9) | (1u << 10));
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, 11 * 64 + 40);
        w16(gCurrentSprite + kY, 12 * 64);
        w16(kSamusX, 18 * 64 + 32);  // > 224 sub-px behind the wall!
        w16(kSamusY, 12 * 64);

        // Collision turns SA-X left and arms turn_cooldown = 32.
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseTurnChaseInit);
        // Complete the turn (now facing left, bit 9 = 0).
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | (1u << 10));
        w8(gCurrentSprite + kPose, kPoseRunningInit);

        // Over the next 20 frames SA-X must keep running left away from the wall
        // without swiveling back right into the wall.
        for (int f = 0; f < 20; ++f) {
            w16(gFrameCounter16, static_cast<uint16_t>(200 + f));
            on_sax_ai(kSaXArc, 1, &cpu);
            CHECK(r8(gCurrentSprite + kPose) != kPoseTurnChaseInit);
            w8(gCurrentSprite + kPose, kPoseRunning);
            w16(gCurrentSprite + kX, static_cast<uint16_t>(r16(gCurrentSprite + kX) - 8));
        }
        CHECK(r16(gCurrentSprite + kX) < 10 * 64);
    }

    // 5) kPoseRunningInit (0x17) right in front of a 2-block jumpable step:
    //    on_sax_ai must run BFS on 0x17 and jump BEFORE SaXRunningInit falls
    //    through to on_sax_run_collision!
    {
        init_flat_room(20, 14, 12);
        // 2-block step at x=10..15, y=10..11.
        for (int x = 10; x <= 15; ++x) {
            w16(kClipAddr + static_cast<uint32_t>(11 * 20 + x) * 2u, 1);
            w16(kClipAddr + static_cast<uint32_t>(10 * 20 + x) * 2u, 1);
        }
        State s{};
        reset(s, 0);
        s.present = 1;
        s.mode = kChasing;
        save(s);

        w8(gCurrentSprite + kRoomSlot, kMarker);
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | (1u << 9) | (1u << 10));
        w8(gCurrentSprite + kPose, kPoseRunningInit);
        w16(gCurrentSprite + kX, 9 * 64 + 36);
        w16(gCurrentSprite + kY, 12 * 64);
        w16(kSamusX, 13 * 64 + 32);
        w16(kSamusY, 10 * 64);
        w16(gFrameCounter16, 400);

        on_sax_ai(kSaXArc, 1, &cpu);
        CHECK(r8(gCurrentSprite + kPose) == kPoseMidAirInit);
    }

    g_enabled = false;
    gbarecomp::set_active_bus(nullptr);
}

void test_doorway_tilemap_and_slope_emergence() {
    // Reproduces the exact bug where SA-X followed Samus through a door,
    // opened the hatch (writing 0x8000 | CLIPDATA_TILEMAP_DOOR_*_OPEN into
    // pClipDecomp), and got trapped swiveling left/right inside col 1 because
    // ClipMap::at() returned 0xFF for all 0x8000 tilemap entries.
    std::vector<uint8_t> fake_rom(0x300000u, 0);
    fake_rom[0x200000u] = 0;  // air
    fake_rom[0x200001u] = 1;  // solid
    fake_rom[0x200002u] = 2;  // left steep floor slope
    fake_rom[0x200003u] = 4;  // left upper slight slope
    fake_rom[0x200004u] = 5;  // left lower slight slope
    gba::GbaBus bus;
    bus.set_rom(fake_rom.data(), fake_rom.size());
    gbarecomp::set_active_bus(&bus);
    g_enabled = true;
    g_nav_cache = {};

    constexpr uint32_t kClipAddr = 0x02026000u;
    constexpr int W = 20, H = 14;
    w32(gClipDecomp, kClipAddr);
    w32(gClipCollisions, 0x08200000u);
    w32(gClipBehaviors, 0x08200000u);
    w16(gClipWidth, W);
    w16(gClipHeight, H);
    std::memset(bus.ewram_ptr() + 0x26000u, 0, W * H * 2);
    auto set_tile = [&](int x, int y, uint16_t v) {
        w16(kClipAddr + static_cast<uint32_t>(y * W + x) * 2u, v);
    };

    // Room layout matching the Sector 2 screenshot:
    // - col 0: solid room border
    // - col 1: door tunnel (floor at y=8, ceiling at y=3)
    // - col 2: OPEN left door hatch (0x8000 | 25, 41, 57, 73 at y=4..7)
    // - col 3: flat ledge at y=8
    // - col 4..6: downward slope (y=8, 9, 10)
    // - col 7..18: lower floor at y=11
    for (int y = 0; y < H; ++y) set_tile(0, y, 1);
    for (int x = 0; x <= 3; ++x) set_tile(x, 3, 1);
    for (int x = 0; x <= 3; ++x) set_tile(x, 8, 1);
    set_tile(2, 4, 0x8000u | 25u);  // DOOR_LEFT_TOP_OPEN
    set_tile(2, 5, 0x8000u | 41u);  // DOOR_LEFT_MIDDLE_TOP_OPEN
    set_tile(2, 6, 0x8000u | 57u);  // DOOR_LEFT_MIDDLE_BOTTOM_OPEN
    set_tile(2, 7, 0x8000u | 73u);  // DOOR_LEFT_BOTTOM_OPEN
    // Broken shot block at (3, 7): 0x8000 | 0 -> must decode as AIR!
    set_tile(3, 7, 0x8000u | 0u);
    // Closed blue hatch at (18, 7) -> slot 0 (idx = 198 = 12*16 + 6 -> col 6 % 6 = 0)
    set_tile(18, 7, 0x8000u | 198u);
    // Floor slopes at col 4..6
    set_tile(4, 8, 2);
    set_tile(5, 9, 2);
    set_tile(6, 10, 2);
    for (int x = 7; x < W; ++x) set_tile(x, 11, 1);

    ClipMap m;
    CHECK(load_clip_map(m));
    CHECK(m.at(2, 6) == kClipAir && m.at(2, 7) == kClipAir);
    CHECK(m.at(3, 7) == kClipAir);
    // Closed hatch is solid when gHatchData[0].state == 0, air when state == 2.
    w8(gHatchData + 1, 0);
    CHECK(m.at(18, 7) == kClipSolid);
    w8(gHatchData + 1, 2);
    CHECK(m.at(18, 7) == kClipAir);
    w8(gHatchData + 1, 0);

    // Samus standing right on the slope at (5, 9); SA-X emerging from left door
    // tunnel at x = 1*64 + 40, y = 8*64 facing right.
    State s{};
    reset(s, 0);
    s.present = 1;
    s.mode = kChasing;
    save(s);

    ArmCpuState cpu{};
    cpu.R[14] = 0x080199B5u;
    w8(gCurrentSprite + kRoomSlot, kMarker);
    w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | (1u << 9) | (1u << 10));
    w8(gCurrentSprite + kPose, kPoseRunningInit);
    w16(gCurrentSprite + kX, 1 * 64 + 40);
    w16(gCurrentSprite + kY, 8 * 64);
    w16(kSamusX, 5 * 64 + 32);
    w16(kSamusY, 9 * 64 + 32);
    w8(kSamusPose, 0);

    // Step SA-X out of col 1 -> col 2 (open hatch) -> col 3 -> onto slope!
    // Must execute ZERO turnarounds and reach x >= 4*64 cleanly.
    for (int f = 0; f < 30; ++f) {
        w16(gFrameCounter16, static_cast<uint16_t>(500 + f));
        on_sax_ai(kSaXArc, 1, &cpu);
        CHECK(r8(gCurrentSprite + kPose) != kPoseTurnChaseInit);
        if (r8(gCurrentSprite + kPose) == kPoseRunningInit)
            w8(gCurrentSprite + kPose, kPoseRunning);
        if (r8(gCurrentSprite + kPose) == kPoseRunning) {
            on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu);
            CHECK(r8(gCurrentSprite + kPose) != kPoseTurnChaseInit);
            w16(gCurrentSprite + kX, static_cast<uint16_t>(r16(gCurrentSprite + kX) + 8));
        }
    }
    CHECK(r16(gCurrentSprite + kX) >= 4 * 64);

    // Also verify BFS reaches Samus standing directly on a slope cell!
    auto nav_slope = mf_sax_ai::plan_room_navigation(
        m, 3 * 64 + 32, 8 * 64, true, 5 * 64 + 32, 9 * 64 + 32, true);
    CHECK(nav_slope.reachable && nav_slope.action == mf_sax_ai::NavAction::kContinue);

    // Verify 1-block-wide niche never causes infinite fallback swiveling.
    TestGrid niche(16, 12);
    niche.fill_rect(0, 10, 15, 11, mf_sax_ai::kClipSolid);
    niche.fill_rect(5, 0, 5, 9, mf_sax_ai::kClipSolid);
    niche.fill_rect(7, 0, 7, 9, mf_sax_ai::kClipSolid);
    auto nav_niche = mf_sax_ai::plan_room_navigation(
        niche, 6 * 64 + 32, 10 * 64, true, 12 * 64 + 32, 10 * 64, true);
    CHECK(nav_niche.action != mf_sax_ai::NavAction::kTurnAround);

    g_enabled = false;
    gbarecomp::set_active_bus(nullptr);
}

void test_overhang_jump_clears_platform() {
    // Reproduces the Sector 2 shaft overhang screenshot:
    // - Samus stands on a 2-tile-thick solid platform (cols 2..9, rows 6..7)
    // - Open 2-block-wide shaft gap to the right (cols 10..11) + right wall col 12
    // - Lower floor at row 11 (5 blocks below Samus's platform!)
    // - SA-X starts below on the lower floor in col 11 (or col 10) facing LEFT.
    // Simulates EXACT stock SaXMidAir physics (sSaXRunningSpeed, sSaXJumpYVelocity_1..3,
    // wall probe at x+-32, ceiling bonk at y-88, landing check). SA-X MUST clear the
    // overhang without bonking her head and land squarely on top of row 6!
    std::vector<uint8_t> fake_rom(0x300000u, 0);
    fake_rom[0x200000u] = 0;  // air
    fake_rom[0x200001u] = 1;  // solid
    gba::GbaBus bus;
    bus.set_rom(fake_rom.data(), fake_rom.size());
    gbarecomp::set_active_bus(&bus);
    g_enabled = true;
    g_nav_cache = {};

    constexpr uint32_t kClipAddr = 0x02026000u;
    constexpr int W = 16, H = 14;
    w32(gClipDecomp, kClipAddr);
    w32(gClipCollisions, 0x08200000u);
    w32(gClipBehaviors, 0x08200000u);
    w16(gClipWidth, W);
    w16(gClipHeight, H);
    std::memset(bus.ewram_ptr() + 0x26000u, 0, W * H * 2);
    auto set_tile = [&](int x, int y, uint16_t v) {
        w16(kClipAddr + static_cast<uint32_t>(y * W + x) * 2u, v);
    };
    for (int y = 0; y < H; ++y) { set_tile(0, y, 1); set_tile(1, y, 1); set_tile(12, y, 1); set_tile(13, y, 1); }
    for (int x = 0; x < W; ++x) { set_tile(x, 0, 1); set_tile(x, 11, 1); set_tile(x, 12, 1); }
    // 2-tile-thick overhanging platform at cols 2..9, rows 6..7 (top surface y = 6*64 = 384)
    for (int x = 2; x <= 9; ++x) { set_tile(x, 6, 1); set_tile(x, 7, 1); }
    // Upper ceiling overhang above Samus (rows 1..2, cols 2..8) matching screenshot
    for (int x = 2; x <= 8; ++x) { set_tile(x, 1, 1); set_tile(x, 2, 1); }

    ClipMap m;
    CHECK(load_clip_map(m));

    static constexpr int kRunSpeed[8] = {4, 6, 8, 8, 8, 10, 10, 12};
    static constexpr int kJumpVel1[10] = {-8, -6, -4, 0, 4, 8, 12, 16, 16, 16};
    static constexpr int kJumpVel2[10] = {-8, -12, -12, -8, -4, 0, 4, 8, 12, 16};
    static constexpr int kJumpVel3[18] = {-8, -12, -16, -16, -16, -12, -8, -6, -4, -2, 0, 0, 0, 0, 4, 8, 12, 16};

    auto sim_midair_frame = [&]() {
        const bool fr = (r16(gCurrentSprite + kStatus) & (1u << 9)) != 0;
        const int dir = fr ? 1 : -1;
        int sx = r16(gCurrentSprite + kX);
        int sy = r16(gCurrentSprite + kY);
        const int mv = kRunSpeed[std::min<int>(7, r8(gCurrentSprite + kWork3) / 8)];
        // Stock wall check at x +- 32, y - 72 and y - 16
        const int wbx = std::clamp((sx + dir * 32) / 64, 0, W - 1);
        const int wby_hi = std::clamp((sy - 72) / 64, 0, H - 1);
        const int wby_lo = std::clamp((sy - 16) / 64, 0, H - 1);
        if (!m.solid(wbx, wby_hi) && !m.solid(wbx, wby_lo)) sx += dir * mv;

        const uint8_t w2 = r8(gCurrentSprite + kWork2);
        uint8_t w4 = r8(gCurrentSprite + kWork4);
        int yv = 0;
        if (w2 == 1) { yv = kJumpVel1[std::min<int>(9, w4 / 4)]; if (w4 < 39) ++w4; }
        else if (w2 == 2) { yv = kJumpVel2[std::min<int>(9, w4 / 4)]; if (w4 < 39) ++w4; }
        else { yv = kJumpVel3[std::min<int>(17, w4 / 4)]; if (w4 < 71) ++w4; }
        w8(gCurrentSprite + kWork4, w4);
        sy += yv;
        if (yv > 0) {
            const int fbx = std::clamp(sx / 64, 0, W - 1);
            const int fby = std::clamp(sy / 64, 0, H - 1);
            if (m.solid(fbx, fby)) {
                sy = fby * 64;
                w8(gCurrentSprite + kWork0, 1);
                w8(gSaXData + 0x01, kSaXPoseStanding);
            }
        } else if (yv < 0) {
            // Exact stock ceiling bonk check at (xPosition, yPosition - 88)!
            const int cbx = std::clamp(sx / 64, 0, W - 1);
            const int cby = std::clamp((sy - 88) / 64, 0, H - 1);
            if (m.solid(cbx, cby)) sy -= yv;
        }
        w16(gCurrentSprite + kX, static_cast<uint16_t>(sx));
        w16(gCurrentSprite + kY, static_cast<uint16_t>(sy));
    };

    // Test launching from BOTH col 10 (right next to overhang!) and col 11 (2 blocks out).
    for (int start_bx : {10, 11}) {
        State s{};
        reset(s, 0);
        s.present = 1;
        s.mode = kChasing;
        save(s);
        g_nav_cache = {};

        ArmCpuState cpu{};
        cpu.R[14] = 0x080199B5u;
        w8(gCurrentSprite + kRoomSlot, kMarker);
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | (1u << 10));  // facing left
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, static_cast<uint16_t>(start_bx * 64 + 32));
        w16(gCurrentSprite + kY, 11 * 64);
        w8(gCurrentSprite + kWork0, 0);
        w8(gCurrentSprite + kWork3, 24);
        w16(kSamusX, 7 * 64 + 32);
        w16(kSamusY, 6 * 64);
        w8(kSamusPose, 0);

        bool landed_on_platform = false;
        for (int f = 0; f < 120; ++f) {
            w16(gFrameCounter16, static_cast<uint16_t>(600 + f));
            on_sax_ai(kSaXArc, 1, &cpu);
            const uint8_t p = r8(gCurrentSprite + kPose);
            if (p == kPoseMidAirInit) {
                w8(gCurrentSprite + kPose, kPoseMidAir);
                w8(gCurrentSprite + kWork4, 0);
                w8(gCurrentSprite + kWork0, 0);
                w16(gCurrentSprite + kY, static_cast<uint16_t>(r16(gCurrentSprite + kY) - 32));
                sim_midair_frame();
            } else if (p == kPoseMidAir && r8(gCurrentSprite + kWork0) == 0) {
                sim_midair_frame();
            } else if (p == kPoseMidAir && r8(gCurrentSprite + kWork0) != 0) {
                if (r16(gCurrentSprite + kY) == 6 * 64 && r16(gCurrentSprite + kX) <= 10 * 64) {
                    landed_on_platform = true;
                    break;
                }
            } else if (p == kPoseRunning || p == kPoseRunningInit) {
                if (r16(gCurrentSprite + kY) == 6 * 64 && r16(gCurrentSprite + kX) <= 10 * 64) {
                    landed_on_platform = true;
                    break;
                }
                const bool fr = (r16(gCurrentSprite + kStatus) & (1u << 9)) != 0;
                w8(gCurrentSprite + kPose, kPoseRunning);
                w16(gCurrentSprite + kX, static_cast<uint16_t>(r16(gCurrentSprite + kX) + (fr ? 8 : -8)));
            }
        }
        CHECK(landed_on_platform);
    }

    g_enabled = false;
    gbarecomp::set_active_bus(nullptr);
}

int main() {
    test_sector_bfs_detour_and_intercept();
    test_2d_vision_and_aiming();
    test_room_platforming_brain();
    test_reachable_spawn_selection();
    test_roaming_isolation_and_super_missile_combo();
    test_long_corridor_and_tall_shaft_bfs();
    test_fight_health_and_kills();
    test_anti_shimmy_and_run_collision_hook();
    test_no_swivel_bit_constants_and_pursuit_loop();
    test_doorway_tilemap_and_slope_emergence();
    test_overhang_jump_clears_platform();
    // Pause-map helmet palette: with a real ROM the icon loads and its
    // blue dome shading is shifted to saturated red (visor stays green).
    if (const char* rom_path = std::getenv("MF_TEST_ROM"); rom_path && rom_path[0]) {
        std::FILE* f = std::fopen(rom_path, "rb");
        CHECK(f != nullptr);
        std::vector<uint8_t> rom_bytes;
        uint8_t buf[65536];
        size_t got = 0;
        while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0)
            rom_bytes.insert(rom_bytes.end(), buf, buf + got);
        std::fclose(f);
        CHECK(load_map_icon(rom_bytes.data(), rom_bytes.size()));
        auto entry = [](int i) {
            return static_cast<uint16_t>(g_helmet_pal[i * 2] |
                                         (g_helmet_pal[i * 2 + 1] << 8));
        };
        auto red_dom = [](uint16_t c) {
            const int r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;
            return r > g && r > b && r >= 14;
        };
        CHECK(red_dom(entry(9)));   // bright dome red
        CHECK(red_dom(entry(10)));  // dark dome red
        // Cheek/outline tones are red-dominant too (they read blue-grey
        // at icon size if left as-is).
        for (int idx : {13, 15}) {
            const uint16_t c = entry(idx);
            const int r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;
            CHECK(r > g && r > b);
        }
        const uint16_t visor = entry(11);
        CHECK(((visor >> 5) & 31) > ((visor >> 10) & 31) &&
              ((visor >> 5) & 31) > (visor & 31));  // visor stays green
        std::puts("mf_sax_tests: helmet palette red OK");
    }
    std::puts("mf_sax_tests PASS");
    return 0;
}
