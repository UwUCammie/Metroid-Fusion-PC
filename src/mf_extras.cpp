// mf_extras.cpp - Cheats and Q.O.L/Extras options for solo play (see
// mf_extras.h).
//
// Hooks (Metroid Fusion USA, decomp 419e87c; the randomizer leaves these
// functions untouched):
//
//   * InGameHandler: once a frame, before Samus and sprites update, the
//     infinite cheats top the CURRENT energy / missiles / power bombs up to
//     the maximum. Maximums and the Missile / Power Bomb data bits are never
//     touched, so nothing is unlocked: with no launcher there is nothing to
//     refill. While the Omega Metroid has Samus pinned (pose lock 0x80) the
//     energy is left alone so the scripted 1-energy rescue still plays.
//   * SamusSetHurtPose: the only place the game turns a hit into death. With
//     infinite health, 0 energy is refilled first, so a single large hit
//     can't kill either.
//   * InGameTimerUpdate: replaced by the same clock counting 60 frames a
//     second instead of 64 (accurate clock).
//   * SamusCheckPlayLowHealthSound: skipped (no low-health alarm).
//   * ColorFadingProcess / ColorFadingReveal: the per-frame steps of a room
//     transition (fade out, blend, slide, fade in). On a door or passage
//     transition each one first runs once more as an extra call that returns
//     to a trap in the header, then the normal call runs, so every stage
//     advances two steps a frame. If the extra step already finishes the
//     transition, its result is handed to the caller and the normal call is
//     skipped, so nothing restarts. Only the room load itself keeps its time.
//   * SamusUsingElevator: the ride moves 2 pixels a frame instead of 1, and
//     the transitions between elevator rooms are doubled as above.
//   * NavigationConversationProcessText / the pop-up text routine: the
//     per-letter timer is primed so letters appear every frame, the speed
//     you get by holding A.
//   * PauseScreenMapDrawSpecialOam (map clock and item count): the game only
//     draws the clock and tank counts once gGameCompletion.completedGame is
//     set. While this one function runs the flag reads as set, and a return
//     trap puts it back before anything else (or a save) can see it.
//   * MinimapSetVisitedTiles / MinimapSetCollectedItems (Reveal map / Reveal
//     items): the first is entered with the area's map fresh from the ROM,
//     which is kept; at the second the game has decided what to show, and
//     every room it left blank is filled in grey, as on a downloaded map,
//     secret areas included. Rooms the game shows itself are left alone. The
//     added rooms have their item dots swapped for the same tile without the
//     dot (found by comparing the map graphics in the ROM) unless Reveal
//     items is on. Nothing is written to the save: the visited-tile bits and
//     downloaded-map flags are only read.
//   * PauseScreenMapHandler (Reveal items): the stock grey map palette draws
//     the item ring (colour 6) in the room's own grey, which is why a
//     downloaded map never shows items. While the map screen is up it is
//     made white, as on explored rooms. The HUD minimap takes its colours
//     from a table in the ROM, so it keeps the rooms but not the rings.
//   * Reveal blocks: once a frame while playing, every breakable block in the
//     room has its BG1 tile set to the look the game gives a revealed block of
//     that kind (the same common tiles a bomb reveals), and the visible part
//     of the tilemap is redrawn. Only the picture changes: clipdata is left
//     alone, so blocks break exactly as before and a hidden tank still has to
//     be uncovered. BlockDestroyBombChainBlock gets the original tile back
//     first, because it draws the rubble from the tile it finds.
//   * Warp keeps progress (randomizer seeds): MARS's "Warp to start" writes
//     the starting room into the save slot's EWRAM copy and reloads it, so
//     everything since the last save is lost. Just before that reload
//     (EasySleepMenuSubroutine's `bl ReloadAtStart`) the game's own
//     Sram_QuickSave(1) runs first, returning to a header trap, so the slot
//     holds the current progress; Samus's own state (pose, speed, animation)
//     is put back as it was saved, the way the warp has always loaded her.
//     A slot that was never saved would load as a new game, so it counts as
//     saved for that one reload. The save file is only written when you save.

#include "mf_extras.h"

#include "gba_bus.h"
#include "launcher_ini.h"
#include "mod_function_hooks.h"
#include "recomp_runtime_ui.h"
#include "runtime_arm.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

extern "C" unsigned long long g_runtime_state_epoch;

namespace {

// --- Guest layout ---------------------------------------------------------------
constexpr uint32_t kInGameHandler = 0x0800DD24;
constexpr uint32_t kSamusSetHurtPose = 0x08009790;
constexpr uint32_t kInGameTimerUpdate = 0x08068660;
constexpr uint32_t kSamusCheckPlayLowHealthSound = 0x0800C134;
constexpr uint32_t kColorFadingProcess = 0x0806E4BC;  // fade out + room load (sub mode 3)
constexpr uint32_t kColorFadingReveal = 0x0806E3C0;   // fade in (sub mode 1)
// Return trap for the extra step: inside the header's logo data, never
// executed (Roaming SA-X uses 0x08000010).
constexpr uint32_t kTransitionTrap = 0x08000020;
constexpr uint32_t kSamusUsingElevator = 0x08007974;
constexpr uint32_t kPauseScreenMapDrawSpecialOam = 0x08077E40;
constexpr uint32_t kMapStatsTrap = 0x08000030;  // header logo data, like the one above
constexpr uint32_t kNavigationProcessText = 0x08079AFC;
constexpr uint32_t kPopUpProcessText = 0x0807A0FC;
constexpr uint32_t kMinimapSetVisitedTiles = 0x0807578C;
constexpr uint32_t kMinimapSetCollectedItems = 0x08075884;
constexpr uint32_t kPauseScreenMapHandler = 0x0807552C;
// PauseScreenInit's `PAUSE_SCREEN_DATA.enableDebug = FALSE` (strb r5,
// [r4, #2]; r4 = &PAUSE_SCREEN_DATA) in the USA and Japanese releases. The
// Debug ROM is the retail ROM with that store changed to write a nonzero value.
constexpr uint32_t kPauseDebugStores[] = {0x08076A2E, 0x080771EA};
constexpr uint32_t kMinimapCopyTileGfx = 0x08075368;       // literal +0x58: sMinimapTilesGfx
constexpr uint32_t kBlockDestroyBombChainBlock = 0x0806AF4C;
// Warp keeps progress. MARS replaces EasySleepMenuSubroutine's sleep code
// from 0x0807EE12 (start-warp.s); its reload step is the bl at 0x0807EE40.
constexpr uint32_t kWarpMenuCode = 0x0807EE12;
constexpr uint32_t kWarpReloadCall = 0x0807EE40;
constexpr uint32_t kSramQuickSave = 0x0807F3AC;   // (1): world data + SramWrite_ToEwram
constexpr uint32_t kSaveFilePointers = 0x0858225C;  // the 3 slots' EWRAM copies
constexpr uint32_t kWarpTrap = 0x08000090;          // header logo data, never executed
constexpr uint32_t gCurrentSaveSlot = 0x03000B8D;
constexpr uint32_t gFileInfo = 0x03000B94;          // 3 x 0x14; +0: the slot has a save
constexpr uint32_t kFileInfoSize = 0x14;
constexpr uint32_t kSaveFileSize = 0x1200;
constexpr uint32_t kSaveChecksum = 0x10;            // u32 sum, then its complement
constexpr uint32_t kSaveSamusState = 0x60;          // gSamusData .. 0x0300130F
constexpr uint32_t kSaveSamusStateSize = 0x64;      // up to gEquipment (+0xC4)
constexpr uint32_t kBlockApplyClipdataAction = 0x0806B424;  // literal +0x34: tilemap behaviors
constexpr uint32_t kBgClipSetBg1BlockValueCommon = 0x0806C6E4;  // literal +0xCC: sCommonTilemap
constexpr uint32_t kMinimapTilesGfx = 0x08561FA8;
constexpr uint32_t kClipdataTilemapBehaviors = 0x083BE3A0;
constexpr uint32_t kCommonTilemap = 0x083BE740;


constexpr uint32_t gGameCompletion = 0x03000014;   // s8 completedGame, introPlayed
constexpr uint32_t gInGameTimer = 0x03000138;      // u8 hours, minutes, seconds, frames
constexpr uint32_t gMaxInGameTimeFlag = 0x0300013C;
constexpr uint32_t gMainGameMode = 0x03000BDE;
constexpr uint32_t gSubGameMode1 = 0x03000BE0;
constexpr uint32_t gDemoState = 0x03001242;
constexpr uint32_t gPoseLock = 0x03001243;
constexpr uint32_t gSamusData = 0x03001244;
constexpr uint32_t kSamusPose = gSamusData + 0x01;
constexpr uint32_t kSamusYVelocity = gSamusData + 0x1C;
constexpr uint32_t gEquipment = 0x03001310;
constexpr uint32_t kCurrentEnergy = gEquipment + 0x0, kMaxEnergy = gEquipment + 0x2;
constexpr uint32_t kCurrentMissiles = gEquipment + 0x4, kMaxMissiles = gEquipment + 0x6;
constexpr uint32_t kCurrentPowerBombs = gEquipment + 0x8, kMaxPowerBombs = gEquipment + 0x9;
constexpr uint32_t gNonGameplayRam = 0x03001484;
constexpr uint32_t gColorFading = 0x03004E58;  // type, stage, fadeTimer
constexpr uint32_t gCurrentArea = 0x0300002C, gCurrentRoom = 0x0300002D;
constexpr uint32_t gMinimapUpdateFlag = 0x030008C6;
constexpr uint32_t gMinimapDataVisited = 0x02034000;      // 32x32 u16, as shown
constexpr uint32_t gMinimapData = 0x02034800;             // 32x32 u16, as in the ROM
constexpr uint32_t gVisitedMinimapTiles = 0x02037C00;     // 32 u32 rows per area
constexpr uint32_t gBackgroundsData = 0x03000084;         // BG0-2 {ptr, w, h}, clipdata
constexpr uint32_t kBg1Descriptor = gBackgroundsData + 8, kClipDescriptor = gBackgroundsData + 24;
constexpr uint32_t kDecompBg1Map = 0x0202C000, kDecompClipdata = 0x02026000;
constexpr uint32_t gBg1XPosition = 0x03001228, gBg1YPosition = 0x0300122A;
constexpr uint32_t kClipBehaviorsPointer = 0x03004DDC + 8;  // gTilemapAndClipPointers

constexpr uint16_t kGameModeInGame = 1;
constexpr int16_t kSubDoorTransition = 1, kSubLoadingRoom = 3;
constexpr uint8_t kPoseUsingElevator = 0x17;
constexpr uint8_t kPoseDying = 0x3E;
constexpr uint8_t kPoseHitByOmegaMetroid = 0x3F;
constexpr uint8_t kPoseLockOmega = 0x80;
constexpr uint8_t kFadeDoorWhite = 3, kFadeDoorBlack = 4;
constexpr uint8_t kFadeWhiteKeepHud = 5, kFadeBlackKeepHud = 6;
constexpr int16_t kElevatorSpeed = 4;  // one pixel a frame, in sub-pixels
constexpr int kFramesPerSecond = 60;
constexpr int16_t kSubPlaying = 2;
constexpr int kAreaCount = 7;                   // Main Deck and Sectors 1-6
constexpr int kMinimapDim = 32;
constexpr uint16_t kMinimapBackground = 0xA0;
constexpr int kMinimapTiles = 512;              // tiles in sMinimapTilesGfx
constexpr int kItemTileFirst = 384;             // item dot tiles: 384-431

// --- Options ---------------------------------------------------------------------
MfExtrasOptions g_opts;
bool g_active = false;  // solo run with the hooks installed
std::string g_config_path;
bool g_infinite_health = false, g_infinite_missiles = false, g_infinite_pbs = false;
bool g_reveal_map = false, g_reveal_items = false, g_reveal_blocks = false;
bool g_debug_menu = false;
bool g_warp_keep = false;
bool g_map_ok = false, g_blocks_ok = false, g_debug_ok = false;  // the ROM has what each needs
bool g_warp_ok = false;
// Map tile (0-1023) -> the same tile without its item dot: plain tile in
// bits 0-9, flips to XOR in bits 10-11, bit 15 set when there is one.
uint16_t g_strip_item[1024] = {};
// Effective state last applied, to notice changes (menu, Cheats switch).
bool g_map_applied = false, g_items_applied = false;
// The shown map's tiles this cheat filled in, and the ROM map kept from
// MinimapSetVisitedTiles for MinimapSetCollectedItems.
bool g_map_added[1024] = {};
uint16_t g_map_raw[1024] = {};
bool g_map_raw_pending = false;
// BG1 tiles replaced in the current room: index -> the room's own tile.
struct Revealed { uint16_t index, original; };
std::vector<Revealed> g_revealed;
uint16_t g_revealed_room = 0xFFFF;
// Extra transition step in flight (see on_transition_step).
bool g_in_extra = false;
bool g_pass_next = false;
uint32_t g_entry = 0;
ArmCpuState g_saved{};
// Map clock and item count: the caller's return address while
// PauseScreenMapDrawSpecialOam runs with the completion flag set.
uint32_t g_stats_return = 0;
bool g_stats_active = false;

constexpr const char* kHealthKey = "infinite_health";
constexpr const char* kMissilesKey = "infinite_missiles";
constexpr const char* kPowerBombsKey = "infinite_power_bombs";
constexpr const char* kRevealMapKey = "reveal_map";
constexpr const char* kRevealItemsKey = "reveal_items";
constexpr const char* kRevealBlocksKey = "reveal_blocks";
constexpr const char* kDebugMenuKey = "debug_menu";
constexpr const char* kWarpKeepKey = "warp_keeps_progress";
// "assist." keys are greyed out by the runtime while Cheats are off.
constexpr const char* kHealthItem = "assist.mf_infinite_health";
constexpr const char* kMissilesItem = "assist.mf_infinite_missiles";
constexpr const char* kPowerBombsItem = "assist.mf_infinite_power_bombs";
constexpr const char* kRevealMapItem = "assist.mf_reveal_map";
constexpr const char* kRevealItemsItem = "assist.mf_reveal_items";
constexpr const char* kRevealBlocksItem = "assist.mf_reveal_blocks";
constexpr const char* kDebugMenuItem = "assist.mf_debug_menu";
constexpr const char* kWarpKeepItem = "assist.mf_warp_keeps_progress";

const RecompRuntimeUiItem kMenuItems[] = {
    {kHealthItem, "Cheats", "Infinite health",
     "Energy stays full and nothing can kill Samus. Energy Tanks are not "
     "given.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kMissilesItem, "Cheats", "Infinite missiles",
     "Missiles never run out once you have them. Does not give missiles.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kPowerBombsItem, "Cheats", "Infinite power bombs",
     "Power Bombs never run out once you have them. Does not give power "
     "bombs.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kRevealMapItem, "Cheats", "Reveal map",
     "Shows every room in every sector on the map, grey as if you had not been "
     "there yet, secret areas included. Items stay hidden unless Reveal items "
     "is on. Your save is not changed.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kRevealItemsItem, "Cheats", "Reveal items",
     "Needs Reveal map. Marks every item on the map, secret ones included, "
     "before you have been in the room.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kRevealBlocksItem, "Cheats", "Reveal blocks",
     "Breakable blocks show what they are, as if bombed: shot, bomb, missile, "
     "power bomb, speed booster, screw attack and crumble blocks, and hidden "
     "tanks. They still break the usual way.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kDebugMenuItem, "Cheats", "Debug menu",
     "The developers' debug screen, left in the game. Pause and press R: "
     "instead of the status screen you can set energy, ammo, items, security "
     "levels, maps, the story event and the time, or quick save. Takes "
     "effect the next time you pause. Changes stay if you save.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kWarpKeepItem, "Cheats", "Warp keeps progress",
     "Randomizer seeds: Warp to start takes you to the starting room with "
     "everything you have done since your last save kept, instead of loading "
     "that save. Nothing is saved until you save.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
};

// --- Guest memory ----------------------------------------------------------------
uint8_t* ptr(uint32_t addr, uint32_t len) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    if (addr >= 0x03000000u && addr - 0x03000000u + len <= 0x8000u)
        return bus->iwram_ptr() + (addr - 0x03000000u);
    if (addr >= 0x02000000u && addr - 0x02000000u + len <= 0x40000u)
        return bus->ewram_ptr() + (addr - 0x02000000u);
    return nullptr;
}
uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a, 1); return p ? *p : 0; }
uint16_t r16(uint32_t a) {
    uint16_t v = 0;
    if (const uint8_t* p = ptr(a, 2)) std::memcpy(&v, p, 2);
    return v;
}
uint32_t r32(uint32_t a) {
    uint32_t v = 0;
    if (const uint8_t* p = ptr(a, 4)) std::memcpy(&v, p, 4);
    return v;
}
// Guest u16 from RAM or the running ROM (clip behavior tables live in either).
bool read16_any(uint32_t a, uint16_t* out) {
    if (const uint8_t* p = ptr(a, 2)) { std::memcpy(out, p, 2); return true; }
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus || a < 0x08000000u || a - 0x08000000u + 2 > bus->rom_size()) return false;
    std::memcpy(out, bus->rom_ptr() + (a - 0x08000000u), 2);
    return true;
}
void w8(uint32_t a, uint8_t v) { if (uint8_t* p = ptr(a, 1)) *p = v; }
void w16(uint32_t a, uint16_t v) { if (uint8_t* p = ptr(a, 2)) std::memcpy(p, &v, 2); }

// Owns the call: the guest function returns straight to its caller.
int return_from_guest(ArmCpuState* cpu) {
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// MF_EXTRAS_CHEATS=1: Cheats count as on even without the window's switch
// (the headless --tcp runner used by tests never sets it).
bool cheats_forced() {
    static const bool on = [] {
        const char* v = std::getenv("MF_EXTRAS_CHEATS");
        return v && v[0] == '1';
    }();
    return on;
}
bool cheats_on() { return g_active && (g_runtime_cheats_enabled != 0 || cheats_forced()); }
bool riding_elevator() { return r8(kSamusPose) == kPoseUsingElevator; }
bool in_room_transition() {
    if (r16(gMainGameMode) != kGameModeInGame) return false;
    const int16_t sub = static_cast<int16_t>(r16(gSubGameMode1));
    return sub == kSubDoorTransition || sub == kSubLoadingRoom;
}
// Doors and passages, or the fades between elevator rooms.
bool transition_doubled() {
    return riding_elevator() ? g_opts.fast_elevators : g_opts.fast_doors;
}

// MF_EXTRAS_TRACE=1: one stderr line per in-game frame, for tests.
void trace_frame() {
    static const bool on = [] {
        const char* v = std::getenv("MF_EXTRAS_TRACE");
        return v && v[0] == '1';
    }();
    if (!on) return;
    static unsigned frame = 0;
    std::fprintf(stderr,
                 "extras-trace %u sub=%d pose=%02X y=%04X vy=%d energy=%u/%u missiles=%u/%u "
                 "pbs=%u/%u clock=%u:%02u:%02u.%02u fade=%u/%u/%u cheats=%d\n",
                 frame++, static_cast<int16_t>(r16(gSubGameMode1)), r8(kSamusPose),
                 r16(gSamusData + 0x18), static_cast<int16_t>(r16(kSamusYVelocity)),
                 r16(kCurrentEnergy), r16(kMaxEnergy), r16(kCurrentMissiles), r16(kMaxMissiles),
                 r8(kCurrentPowerBombs), r8(kMaxPowerBombs), r8(gInGameTimer), r8(gInGameTimer + 1),
                 r8(gInGameTimer + 2), r8(gInGameTimer + 3), r8(gColorFading), r8(gColorFading + 1),
                 r8(gColorFading + 2), g_runtime_cheats_enabled);
}

// --- Cheats ----------------------------------------------------------------------
void update_reveals();
int on_in_game(uint32_t, int, ArmCpuState*) {
    trace_frame();
    if (g_active) update_reveals();
    if (!cheats_on() || r8(gDemoState) != 0) return 0;
    if (g_infinite_health) {
        const uint8_t pose = r8(kSamusPose);
        const bool scripted = (r8(gPoseLock) & kPoseLockOmega) != 0 ||
                              pose == kPoseHitByOmegaMetroid || pose == kPoseDying;
        const uint16_t max = r16(kMaxEnergy);
        if (!scripted && r16(kCurrentEnergy) < max) w16(kCurrentEnergy, max);
    }
    if (g_infinite_missiles) {
        const uint16_t max = r16(kMaxMissiles);
        if (r16(kCurrentMissiles) < max) w16(kCurrentMissiles, max);
    }
    if (g_infinite_pbs) {
        const uint8_t max = r8(kMaxPowerBombs);
        if (r8(kCurrentPowerBombs) < max) w8(kCurrentPowerBombs, max);
    }
    return 0;
}

int on_set_hurt_pose(uint32_t, int, ArmCpuState*) {
    if (!cheats_on() || !g_infinite_health || r8(gDemoState) != 0) return 0;
    if (r16(kCurrentEnergy) == 0) {
        const uint16_t max = r16(kMaxEnergy);
        w16(kCurrentEnergy, max ? max : 1);
    }
    return 0;
}

// --- Accurate clock -----------------------------------------------------------------
int on_timer_update(uint32_t, int, ArmCpuState* cpu) {
    if (!g_opts.accurate_clock || !cpu) return 0;
    if (r8(gMaxInGameTimeFlag)) return return_from_guest(cpu);
    uint8_t* t = ptr(gInGameTimer, 4);
    if (!t) return 0;
    uint8_t& hours = t[0];
    uint8_t& minutes = t[1];
    uint8_t& seconds = t[2];
    uint8_t& frames = t[3];
    if (++frames >= kFramesPerSecond) {
        frames = 0;
        if (++seconds >= 60) {
            seconds = 0;
            if (++minutes >= 60) {
                minutes = 0;
                if (hours < 100) ++hours;
            }
        }
    }
    if (hours > 99) {
        w8(gMaxInGameTimeFlag, 1);
        hours = 99;
        minutes = 59;
        seconds = 59;
        frames = kFramesPerSecond - 1;
    }
    return return_from_guest(cpu);
}

// --- No low-health alarm --------------------------------------------------------------
int on_low_health_sound(uint32_t, int, ArmCpuState* cpu) {
    if (!g_opts.no_low_health_alarm || !cpu) return 0;
    return return_from_guest(cpu);
}

// --- Faster doors and elevators --------------------------------------------------
// Entry of ColorFadingProcess / ColorFadingReveal. The first entry in a
// frame becomes the extra call; its return lands on the trap below.
int on_transition_step(uint32_t addr, int, ArmCpuState* cpu) {
    if (!cpu || g_in_extra) return 0;
    if (g_pass_next) {
        g_pass_next = false;
        return 0;
    }
    if (!in_room_transition() || !transition_doubled()) return 0;
    const uint8_t type = r8(gColorFading);
    if (type != kFadeDoorWhite && type != kFadeDoorBlack &&
        type != kFadeWhiteKeepHud && type != kFadeBlackKeepHud)
        return 0;
    // Run the body now as the extra call, returning to the trap.
    g_saved = *cpu;
    g_entry = addr;
    g_in_extra = true;
    cpu->R[14] = kTransitionTrap | 1u;
    cpu->R[15] = addr;
    return 1;
}

int on_transition_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!g_in_extra || !cpu) return 0;
    g_in_extra = false;
    const uint32_t result = cpu->R[0];
    std::memcpy(cpu->R, g_saved.R, sizeof(cpu->R));
    cpu->cpsr = g_saved.cpsr;
    if (result != 0) {
        // The extra step finished the transition: return its result.
        cpu->R[0] = result;
        cpu->R[15] = g_saved.R[14] & ~1u;
        return 1;
    }
    // Otherwise make the normal call, exactly as it was entered.
    cpu->R[15] = g_entry;
    g_pass_next = true;
    return 1;
}

// Elevator ride: the pose sets yVelocity to +-1 px a frame; make it 2.
int on_using_elevator(uint32_t, int, ArmCpuState*) {
    if (!g_opts.fast_elevators || !riding_elevator()) return 0;
    const int16_t v = static_cast<int16_t>(r16(kSamusYVelocity));
    if (v == kElevatorSpeed || v == -kElevatorSpeed)
        w16(kSamusYVelocity, static_cast<uint16_t>(v * 2));
    return 0;
}

// --- Map clock and item count ------------------------------------------------------
// Entered from the game: call it again ourselves, returning to the trap (as
// on_transition_step does), with the flag set until then.
int on_map_special_oam(uint32_t addr, int, ArmCpuState* cpu) {
    if (!cpu || g_stats_active || !g_opts.map_stats || r8(gGameCompletion) != 0) return 0;
    g_stats_active = true;
    g_stats_return = cpu->R[14];
    w8(gGameCompletion, 1);
    cpu->R[14] = kMapStatsTrap | 1u;
    cpu->R[15] = addr;
    return 1;
}

int on_map_stats_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !g_stats_active) return 0;
    g_stats_active = false;
    w8(gGameCompletion, 0);
    cpu->R[15] = g_stats_return & ~1u;
    return 1;
}

// --- Instant text ------------------------------------------------------------------
// Navigation conversations: per text box (index at +0x18), a halfword at
// +0x0E counts frames up to the letter delay at +0x1D; values >= 0x100 are
// control codes (page waits). Start it one short so this frame prints.
int on_navigation_text(uint32_t, int, ArmCpuState*) {
    if (!g_opts.fast_text) return 0;
    const uint8_t box = r8(gNonGameplayRam + 0x18);
    if (box > 1) return 0;
    const uint32_t slot = gNonGameplayRam + 0x0E + box * 2u;
    const uint16_t timer = r16(slot);
    const uint8_t delay = r8(gNonGameplayRam + 0x1D);
    if (timer < 0x100 && delay > 0 && timer + 1 < delay) w16(slot, delay - 1);
    return 0;
}

// Pop-up text: a byte at +0x20 counts to 8 frames per letter.
int on_popup_text(uint32_t, int, ArmCpuState*) {
    if (!g_opts.fast_text) return 0;
    if (r8(gNonGameplayRam + 0x20) < 7) w8(gNonGameplayRam + 0x20, 7);
    return 0;
}

// --- Reveal map / items ---------------------------------------------------------------
bool map_revealed() { return cheats_on() && g_map_ok && g_reveal_map && r8(gDemoState) == 0; }
bool items_revealed() { return map_revealed() && g_reveal_items; }

// A room the game leaves blank, as this cheat shows it.
uint16_t revealed_tile(uint16_t raw) {
    const uint16_t gray = raw & 0x0FFFu;
    if (items_revealed()) return gray;
    const uint16_t strip = g_strip_item[gray & 0x3FFu];
    if (!(strip & 0x8000u)) return gray;
    return static_cast<uint16_t>((gray & 0x0C00u) ^ (strip & 0x0C00u)) | (strip & 0x3FFu);
}

uint16_t* minimap(uint32_t addr) {
    return reinterpret_cast<uint16_t*>(ptr(addr, kMinimapDim * kMinimapDim * 2));
}
const uint32_t* visited_rows(int area) {
    if (area < 0 || area >= kAreaCount) return nullptr;
    return reinterpret_cast<const uint32_t*>(
        ptr(gVisitedMinimapTiles + area * kMinimapDim * 4u, kMinimapDim * 4u));
}
bool visited(const uint32_t* rows, int i) {
    return (rows[i / kMinimapDim] >> (i % kMinimapDim)) & 1u;
}

// MinimapSetVisitedTiles(area): gMinimapData_Visited holds the area's map as
// it is in the ROM. Keep it, and let the game decide what it shows.
int on_minimap_set_visited(uint32_t, int, ArmCpuState*) {
    std::memset(g_map_added, 0, sizeof(g_map_added));
    g_map_raw_pending = false;
    if (!map_revealed()) return 0;
    if (const uint16_t* map = minimap(gMinimapDataVisited)) {
        std::memcpy(g_map_raw, map, sizeof(g_map_raw));
        g_map_raw_pending = true;
    }
    return 0;
}

// MinimapSetCollectedItems(area), straight after: fill in the rooms the game
// left blank, before collected items are marked.
int on_minimap_set_collected(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !g_map_raw_pending) return 0;
    g_map_raw_pending = false;
    uint16_t* map = minimap(gMinimapDataVisited);
    const uint32_t* rows = visited_rows(static_cast<int>(cpu->R[0] & 0xFF));
    if (!map || !rows || !map_revealed()) return 0;
    for (int i = 0; i < kMinimapDim * kMinimapDim; ++i)
        if (!visited(rows, i) && map[i] == kMinimapBackground &&
            g_map_raw[i] != kMinimapBackground) {
            map[i] = revealed_tile(g_map_raw[i]);
            g_map_added[i] = true;
        }
    return 0;
}

// After a menu change: add or take away the filled-in rooms of the current
// area (using the ROM copy of its map), then redraw the HUD minimap.
void refresh_map() {
    uint16_t* shown = minimap(gMinimapDataVisited);
    const uint16_t* raw = minimap(gMinimapData);
    const uint32_t* rows = visited_rows(r8(gCurrentArea));
    if (!shown || !raw || !rows) return;
    // Only if gMinimapData really is this area's map: every visited tile
    // must be its ROM tile (or the next one, an item collected there).
    for (int i = 0; i < kMinimapDim * kMinimapDim; ++i) {
        if (!visited(rows, i)) continue;
        const unsigned a = shown[i] & 0x0FFFu, b = raw[i] & 0x0FFFu;
        if (a != b && a != b + 1) return;
    }
    const bool on = map_revealed();
    for (int i = 0; i < kMinimapDim * kMinimapDim; ++i) {
        if (visited(rows, i)) continue;
        if (!on) {
            if (g_map_added[i]) shown[i] = kMinimapBackground;
            g_map_added[i] = false;
        } else if (g_map_added[i] ||
                   (shown[i] == kMinimapBackground && raw[i] != kMinimapBackground)) {
            shown[i] = revealed_tile(raw[i]);
            g_map_added[i] = true;
        }
    }
    if (r8(gMinimapUpdateFlag) == 0) w8(gMinimapUpdateFlag, 3);
}

// Once a frame on the pause screen map: show item rings on grey rooms.
int on_pause_map(uint32_t, int, ArmCpuState*) {
    if (!items_revealed()) return 0;
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return 0;
    uint8_t* row = bus->pal_ptr();  // BG palette 0: unexplored rooms
    uint16_t fill = 0, ring = 0;
    std::memcpy(&fill, row + 3 * 2, 2);
    std::memcpy(&ring, row + 6 * 2, 2);
    if (ring == fill && fill != 0x7FFF) {
        ring = 0x7FFF;
        std::memcpy(row + 6 * 2, &ring, 2);
    }
    return 0;
}

// Item dots: the 4x4 middle of an item tile is a ring (to collect) or a dot
// (collected). For each, find the tile that is the same apart from a plain
// middle, flipped if need be.
void build_item_strip(const std::uint8_t* rom, std::size_t size) {
    std::memset(g_strip_item, 0, sizeof(g_strip_item));
    const std::size_t base = kMinimapTilesGfx - 0x08000000u;
    if (!rom || base + kMinimapTiles * 32u > size) return;
    auto pixel = [&](int tile, int x, int y, int flip) {
        if (flip & 1) x = 7 - x;
        if (flip & 2) y = 7 - y;
        const std::uint8_t b = rom[base + tile * 32u + y * 4u + x / 2u];
        return (x & 1) ? b >> 4 : b & 15;
    };
    auto middle = [](int x, int y) { return x >= 2 && x < 6 && y >= 2 && y < 6; };
    static const char* const kRing = "3663633663363663";
    static const char* const kDot = "3333366336633333";
    auto middle_is = [&](int tile, const char* want) {
        for (int i = 0; i < 16; ++i)
            if (pixel(tile, 2 + i % 4, 2 + i / 4, 0) != want[i] - '0') return false;
        return true;
    };
    int found = 0;
    for (int t = kItemTileFirst; t < kMinimapTiles; ++t) {
        if (!middle_is(t, kRing) && !middle_is(t, kDot)) continue;
        const int fill = pixel(t, 2, 2, 0);
        for (int f = 0; f < 4 && !(g_strip_item[t] & 0x8000u); ++f)
            for (int b = 0; b < kItemTileFirst; ++b) {
                bool same = true;
                for (int y = 0; y < 8 && same; ++y)
                    for (int x = 0; x < 8 && same; ++x)
                        same = middle(x, y) ? pixel(b, x, y, f) == fill
                                            : pixel(b, x, y, f) == pixel(t, x, y, 0);
                if (!same) continue;
                g_strip_item[t] = static_cast<uint16_t>(0x8000u | (f << 10) | b);
                ++found;
                break;
            }
    }
    // A collected dot on a room not yet visited never happens in play, but
    // give it its ring's plain tile anyway.
    for (int t = kItemTileFirst + 1; t < kMinimapTiles; t += 2)
        if (!(g_strip_item[t] & 0x8000u) && (g_strip_item[t - 1] & 0x8000u))
            g_strip_item[t] = g_strip_item[t - 1];
    std::fprintf(stderr, "extras: %d map item tiles\n", found);
}

// --- Reveal blocks -------------------------------------------------------------------
// The common tile a block of each clip behavior is shown as once revealed.
uint16_t revealed_look(uint16_t behavior) {
    switch (behavior) {
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:  // shot
    case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
        return 0x800C;
    case 0x16: return 0x8006;  // missile, never reforms
    case 0x1A: return 0x800D;  // missile, no reform
    case 0x17: case 0x18: return 0x8005;  // bomb
    case 0x19: return 0x8007;  // power bomb
    case 0x20: return 0x8008;  // speed booster, no reform
    case 0x21: return 0x8009;  // speed booster, reforms
    case 0x22: return 0x800A;  // screw attack
    case 0x23: return 0x800B;  // crumble
    case 0x27: return 0x801D;  // hidden energy tank
    case 0x28: return 0x801C;  // hidden missile tank
    case 0x29: return 0x801E;  // hidden power bomb tank
    default:
        if (behavior >= 0x2D && behavior <= 0x34) return 0x8005;  // bomb chains
        return 0;
    }
}

struct RoomMaps {
    uint16_t* bg1 = nullptr;
    const uint16_t* clip = nullptr;
    unsigned width = 0, height = 0;
};
bool room_maps(RoomMaps& m) {
    const unsigned w = r16(kBg1Descriptor + 4), h = r16(kBg1Descriptor + 6);
    if (!w || !h || w * h * 2u > 0x3000u || r32(kBg1Descriptor) != kDecompBg1Map ||
        r32(kClipDescriptor) != kDecompClipdata || r16(kClipDescriptor + 4) != w ||
        r16(kClipDescriptor + 6) != h)
        return false;
    m.bg1 = reinterpret_cast<uint16_t*>(ptr(kDecompBg1Map, w * h * 2u));
    m.clip = reinterpret_cast<const uint16_t*>(ptr(kDecompClipdata, w * h * 2u));
    m.width = w;
    m.height = h;
    return m.bg1 && m.clip;
}

uint16_t clip_behavior(uint16_t clip) {
    uint16_t behavior = 0;
    if (clip & 0x8000u) {
        if ((clip & 0x7FFFu) < 0x100u)
            read16_any(kClipdataTilemapBehaviors + (clip & 0x7FFFu) * 2u, &behavior);
    } else {
        read16_any(r32(kClipBehaviorsPointer) + clip * 2u, &behavior);
    }
    return behavior;
}

// Redraw one block of the BG1 tilemap if it is in the drawn area (the
// screen and 4 blocks around it), as BgClipSetBg1BlockValue does.
void redraw_block(unsigned x, unsigned y, uint16_t value) {
    const int cam_x = r16(gBg1XPosition) >> 6, cam_y = r16(gBg1YPosition) >> 6;
    if (int(x) < cam_x - 4 || int(x) > cam_x + 15 + 3) return;
    if (int(y) < cam_y - 4 || int(y) > cam_y + 10 + 3) return;
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return;
    const uint8_t* metatile = nullptr;
    if (value & 0x8000u) {
        const uint32_t off = kCommonTilemap - 0x08000000u + (value & 0x7FFFu) * 8u;
        if (off + 8 > bus->rom_size()) return;
        metatile = bus->rom_ptr() + off;
    } else {
        const uint32_t tilemap = r32(0x03004DDC);
        const uint32_t addr = tilemap + value * 8u;
        if (const uint8_t* p = ptr(addr, 8)) metatile = p;
        else if (addr >= 0x08000000u && addr - 0x08000000u + 8 <= bus->rom_size())
            metatile = bus->rom_ptr() + (addr - 0x08000000u);
        else return;
    }
    uint8_t* target = bus->vram_ptr() + 0x1000 + (x & 16) * 0x80 + (y & 15) * 128 + (x & 15) * 4;
    std::memcpy(target, metatile, 4);
    std::memcpy(target + 64, metatile + 4, 4);
}

void reveal_blocks(bool on) {
    const uint16_t room = static_cast<uint16_t>(r8(gCurrentArea) << 8 | r8(gCurrentRoom));
    if (room != g_revealed_room) {
        g_revealed.clear();
        g_revealed_room = room;
    }
    RoomMaps m;
    if (!room_maps(m)) return;
    const unsigned count = m.width * m.height;
    if (!on) {
        // Put back the room's own tiles where nothing has changed since.
        for (const Revealed& r : g_revealed) {
            if (r.index >= count) continue;
            const uint16_t look = revealed_look(clip_behavior(m.clip[r.index]));
            if (!look || m.bg1[r.index] != look) continue;
            m.bg1[r.index] = r.original;
            redraw_block(r.index % m.width, r.index / m.width, r.original);
        }
        g_revealed.clear();
        return;
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint16_t look = revealed_look(clip_behavior(m.clip[i]));
        if (!look || m.bg1[i] == look) continue;
        bool known = false;
        for (const Revealed& r : g_revealed) known = known || r.index == i;
        if (!known) g_revealed.push_back({static_cast<uint16_t>(i), m.bg1[i]});
        m.bg1[i] = look;
        redraw_block(i % m.width, i / m.width, look);
    }
}

bool blocks_revealed() {
    return cheats_on() && g_blocks_ok && g_reveal_blocks && r8(gDemoState) == 0;
}

// BlockDestroyBombChainBlock(pClipBlock) draws the rubble from the BG1 tile
// it finds (tile + 1), so hand it the room's own tile.
int on_destroy_bomb_chain(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || g_revealed.empty()) return 0;
    RoomMaps m;
    if (!room_maps(m)) return 0;
    const unsigned x = r16(cpu->R[0]), y = r16(cpu->R[0] + 2);
    if (x >= m.width || y >= m.height) return 0;
    const unsigned index = y * m.width + x;
    for (const Revealed& r : g_revealed)
        if (r.index == index) m.bg1[index] = r.original;
    return 0;
}

// Debug menu: PauseScreenInit has just cleared enableDebug; set it again so
// the rest of the init loads the debug screen and R opens it. It does not
// need the rest of this module, so it also runs on the Japanese release.
uint32_t g_debug_after = 0;  // the instruction after this ROM's store
int on_pause_debug(uint32_t pc, int, ArmCpuState* cpu) {
    if (!cpu || !g_debug_ok || pc != g_debug_after || !g_debug_menu) return 0;
    if (!(g_runtime_cheats_enabled != 0 || cheats_forced())) return 0;
    if (g_active && r8(gDemoState) != 0) return 0;  // USA addresses only
    if (uint8_t* p = ptr(cpu->R[4] + 2, 1)) *p = 1;
    return 0;
}
constexpr const char* kPauseDebugHookId = "mf-extras-pause-debug";
bool g_debug_registered = false;

// Warp keeps progress: at the warp's reload call, save to the slot's EWRAM
// copy first (Sram_QuickSave(1), returning to kWarpTrap), then let the
// reload run. Stage 1: the save is running; 2: let the reload call through.
uint32_t g_save_files[3] = {};
int g_warp_stage = 0;
unsigned long long g_warp_epoch = 0;
uint32_t g_warp_file = 0;
uint8_t g_warp_samus[kSaveSamusStateSize] = {};
ArmCpuState g_warp_saved{};
// A slot never saved loads as a new game; it is marked saved for the reload
// only, so a Game Over afterwards still starts over as before.
bool g_warp_unsaved = false;

bool warp_keeps_progress() {
    return cheats_on() && g_warp_ok && g_warp_keep && r8(gDemoState) == 0;
}
int on_warp_reload(uint32_t pc, int, ArmCpuState* cpu) {
    if (pc == kWarpReloadCall + 4) {  // the reload has loaded the slot
        if (g_warp_unsaved) w8(gFileInfo + kFileInfoSize * r8(gCurrentSaveSlot), 0);
        g_warp_unsaved = false;
        return 0;
    }
    if (!cpu || pc != kWarpReloadCall) return 0;
    if (g_warp_stage != 0 && g_warp_epoch != g_runtime_state_epoch) g_warp_stage = 0;
    if (g_warp_stage == 2) {
        g_warp_stage = 0;
        return 0;
    }
    if (g_warp_stage != 0 || !warp_keeps_progress()) return 0;
    const uint8_t slot = r8(gCurrentSaveSlot);
    if (slot >= 3) return 0;
    const uint8_t* file = ptr(g_save_files[slot], kSaveFileSize);
    if (!file) return 0;
    g_warp_file = g_save_files[slot];
    std::memcpy(g_warp_samus, file + kSaveSamusState, sizeof(g_warp_samus));
    g_warp_saved = *cpu;
    g_warp_epoch = g_runtime_state_epoch;
    g_warp_stage = 1;
    cpu->R[0] = 1;
    cpu->R[14] = kWarpTrap | 1u;
    cpu->R[15] = kSramQuickSave;
    return 1;
}
int on_warp_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || g_warp_stage != 1) return 0;
    if (uint8_t* file = ptr(g_warp_file, kSaveFileSize)) {
        // Samus herself as last saved (the reload starts her on a save pad
        // pose either way), then the slot's checksum as SramWrite_ToEwram
        // computes it.
        std::memcpy(file + kSaveSamusState, g_warp_samus, sizeof(g_warp_samus));
        uint32_t sum = 0, word = 0, zero = 0, ones = ~0u;
        std::memcpy(file + kSaveChecksum, &zero, 4);
        std::memcpy(file + kSaveChecksum + 4, &ones, 4);
        for (uint32_t i = 0; i < kSaveFileSize; i += 4) {
            std::memcpy(&word, file + i, 4);
            sum += word;
        }
        const uint32_t inverse = ~sum;
        std::memcpy(file + kSaveChecksum, &sum, 4);
        std::memcpy(file + kSaveChecksum + 4, &inverse, 4);
    }
    const uint32_t info = gFileInfo + kFileInfoSize * r8(gCurrentSaveSlot);
    g_warp_unsaved = r8(info) == 0;
    if (g_warp_unsaved) w8(info, 1);
    std::memcpy(cpu->R, g_warp_saved.R, sizeof(cpu->R));
    cpu->cpsr = g_warp_saved.cpsr;
    cpu->R[15] = kWarpReloadCall;
    g_warp_stage = 2;
    std::fprintf(stderr, "extras: warp keeps progress\n");
    return 1;
}
constexpr const char* kWarpHookId = "mf-extras-warp";
bool g_warp_registered = false;

// Once a frame from InGameHandler.
void update_reveals() {
    if (r16(gMainGameMode) != kGameModeInGame) return;
    if (static_cast<int16_t>(r16(gSubGameMode1)) != kSubPlaying) return;
    const bool map = map_revealed(), items = items_revealed();
    if (map != g_map_applied || items != g_items_applied) {
        g_map_applied = map;
        g_items_applied = items;
        refresh_map();
    }
    const bool blocks = blocks_revealed();
    if (blocks || !g_revealed.empty()) reveal_blocks(blocks);
}

// --- Registration ------------------------------------------------------------------
struct Hook {
    const char* id;
    uint32_t addr;
    GBAModFunctionEntryCallback fn;
};
constexpr Hook kHooks[] = {
    {"mf-extras-in-game", kInGameHandler, &on_in_game},
    {"mf-extras-hurt-pose", kSamusSetHurtPose, &on_set_hurt_pose},
    {"mf-extras-timer", kInGameTimerUpdate, &on_timer_update},
    {"mf-extras-low-health", kSamusCheckPlayLowHealthSound, &on_low_health_sound},
    {"mf-extras-fade-out", kColorFadingProcess, &on_transition_step},
    {"mf-extras-fade-in", kColorFadingReveal, &on_transition_step},
    {"mf-extras-trap", kTransitionTrap, &on_transition_trap},
    {"mf-extras-elevator", kSamusUsingElevator, &on_using_elevator},
    {"mf-extras-nav-text", kNavigationProcessText, &on_navigation_text},
    {"mf-extras-popup-text", kPopUpProcessText, &on_popup_text},
    {"mf-extras-map-stats", kPauseScreenMapDrawSpecialOam, &on_map_special_oam},
    {"mf-extras-map-stats-trap", kMapStatsTrap, &on_map_stats_trap},
    {"mf-extras-minimap", kMinimapSetVisitedTiles, &on_minimap_set_visited},
    {"mf-extras-minimap-items", kMinimapSetCollectedItems, &on_minimap_set_collected},
    {"mf-extras-pause-map", kPauseScreenMapHandler, &on_pause_map},
    {"mf-extras-bomb-chain", kBlockDestroyBombChainBlock, &on_destroy_bomb_chain},
};

// First bytes of each hooked function (push ...), identical in the retail
// ROM and randomizer seeds.
struct Signature {
    uint32_t addr;
    uint8_t bytes[4];
};
constexpr Signature kSignatures[] = {
    {kInGameHandler, {0x10, 0xB5, 0x00, 0xF0}},
    {kSamusSetHurtPose, {0x00, 0xB5, 0x07, 0x48}},
    {kInGameTimerUpdate, {0x10, 0xB5, 0x1D, 0x48}},
    {kSamusCheckPlayLowHealthSound, {0x00, 0xB5, 0x0B, 0x48}},
    {kColorFadingProcess, {0x30, 0xB5, 0x00, 0x25}},
    {kColorFadingReveal, {0x10, 0xB5, 0x00, 0x24}},
    {kSamusUsingElevator, {0x30, 0xB5, 0x17, 0x4A}},
    {kNavigationProcessText, {0xF0, 0xB5, 0x47, 0x46}},
    {kPopUpProcessText, {0xF0, 0xB5, 0x57, 0x46}},
    {kPauseScreenMapDrawSpecialOam, {0xF0, 0xB5, 0x57, 0x46}},
};

bool layout_ok(const std::uint8_t* rom, std::size_t size) {
    if (!rom) return false;
    for (const Signature& s : kSignatures) {
        const std::size_t off = s.addr - 0x08000000u;
        const std::size_t len = sizeof(s.bytes);
        if (off + len > size || std::memcmp(rom + off, s.bytes, len) != 0) {
            std::fprintf(stderr, "extras: ROM layout not recognized at 0x%08X; disabled\n",
                         static_cast<unsigned>(s.addr));
            return false;
        }
    }
    return true;
}

bool rom_word(const std::uint8_t* rom, std::size_t size, uint32_t addr, uint32_t want) {
    const std::size_t off = addr - 0x08000000u;
    uint32_t v = 0;
    if (!rom || off + 4 > size) return false;
    std::memcpy(&v, rom + off, 4);
    return v == want;
}
bool rom_bytes(const std::uint8_t* rom, std::size_t size, uint32_t addr,
               std::initializer_list<uint8_t> want) {
    const std::size_t off = addr - 0x08000000u;
    if (!rom || off + want.size() > size) return false;
    return std::memcmp(rom + off, want.begin(), want.size()) == 0;
}

// MARS's Warp to start (start-warp.s): the sleep menu code it writes, a bl
// at 0x0807EE40 to a ReloadAtStart that starts `push {r4, r5, lr}` and
// writes the slot's area (`strb r0, [r1, #0x1D]`), the stock
// Sram_QuickSave, and save slots in EWRAM.
bool warp_layout(const std::uint8_t* rom, std::size_t size) {
    if (!rom_bytes(rom, size, kWarpMenuCode,
                   {0x0D, 0x4C, 0xA3, 0x78, 0x01, 0x2B, 0x09, 0xDC, 0x0C, 0x4A, 0x10, 0x88,
                    0x0C, 0x49, 0x08, 0x40, 0x10, 0x80, 0x01, 0x20, 0x00, 0x21, 0xF5, 0xF7,
                    0x20, 0xFD, 0x29, 0xE0, 0x08, 0x2B, 0x06, 0xDA, 0x5B, 0x08, 0x25, 0xD3,
                    0x07, 0x49, 0x08, 0x88, 0x01, 0x30, 0x08, 0x80, 0x20, 0xE0}) ||
        !rom_bytes(rom, size, kWarpReloadCall + 4, {0x1D, 0xE0}) ||
        !rom_bytes(rom, size, kSramQuickSave, {0x00, 0xB5, 0x81, 0xB0, 0x00, 0x06, 0x00, 0x0E}))
        return false;
    const std::size_t call = kWarpReloadCall - 0x08000000u;
    if (call + 4 > size) return false;
    const uint16_t hi = static_cast<uint16_t>(rom[call] | rom[call + 1] << 8);
    const uint16_t lo = static_cast<uint16_t>(rom[call + 2] | rom[call + 3] << 8);
    if ((hi & 0xF800) != 0xF000 || (lo & 0xF800) != 0xF800) return false;
    int32_t offset = static_cast<int32_t>((hi & 0x7FFu) << 12 | (lo & 0x7FFu) << 1);
    if (offset & 0x400000) offset -= 0x800000;
    const uint32_t reload = kWarpReloadCall + 4 + static_cast<uint32_t>(offset);
    if (!rom_bytes(rom, size, reload, {0x30, 0xB5}) ||
        !rom_bytes(rom, size, reload + 0x10, {0x48, 0x77}))
        return false;
    for (int slot = 0; slot < 3; ++slot) {
        const std::size_t off = kSaveFilePointers - 0x08000000u + 4u * slot;
        if (off + 4 > size) return false;
        std::memcpy(&g_save_files[slot], rom + off, 4);
        if (g_save_files[slot] < 0x02000000u ||
            g_save_files[slot] - 0x02000000u + kSaveFileSize > 0x40000u)
            return false;
    }
    return true;
}

bool registered = false;

struct Cheat {
    const char* item;
    const char* key;
    bool* flag;
};
const Cheat kCheatList[] = {
    {kHealthItem, kHealthKey, &g_infinite_health},
    {kMissilesItem, kMissilesKey, &g_infinite_missiles},
    {kPowerBombsItem, kPowerBombsKey, &g_infinite_pbs},
    {kRevealMapItem, kRevealMapKey, &g_reveal_map},
    {kRevealItemsItem, kRevealItemsKey, &g_reveal_items},
    {kRevealBlocksItem, kRevealBlocksKey, &g_reveal_blocks},
    {kDebugMenuItem, kDebugMenuKey, &g_debug_menu},
    {kWarpKeepItem, kWarpKeepKey, &g_warp_keep},
};
const Cheat* find_cheat(const char* item) {
    if (!item) return nullptr;
    for (const Cheat& c : kCheatList)
        if (!std::strcmp(item, c.item)) return &c;
    return nullptr;
}
bool* cheat_flag(const char* item) {
    const Cheat* c = find_cheat(item);
    return c ? c->flag : nullptr;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

}  // namespace

bool mf_extras_cheat_read(const char* config_path, const char* key) {
    if (!config_path || !config_path[0] || !key) return false;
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
        return trim(line.substr(eq + 1)) == "1";
    }
    return false;
}

void mf_extras_init(const std::uint8_t* rom, std::size_t size, const char* config_path,
                    const MfExtrasOptions& options) {
    g_active = false;
    g_opts = MfExtrasOptions{};
    g_in_extra = g_pass_next = false;
    g_stats_active = false;
    for (const Hook& h : kHooks) gba_mod_set_function_hook_enabled(h.id, 0);
    g_config_path = config_path ? config_path : "";
    g_infinite_health = mf_extras_cheat_read(g_config_path.c_str(), kHealthKey);
    g_infinite_missiles = mf_extras_cheat_read(g_config_path.c_str(), kMissilesKey);
    g_infinite_pbs = mf_extras_cheat_read(g_config_path.c_str(), kPowerBombsKey);
    g_reveal_map = mf_extras_cheat_read(g_config_path.c_str(), kRevealMapKey);
    g_reveal_items = mf_extras_cheat_read(g_config_path.c_str(), kRevealItemsKey);
    g_reveal_blocks = mf_extras_cheat_read(g_config_path.c_str(), kRevealBlocksKey);
    g_debug_menu = mf_extras_cheat_read(g_config_path.c_str(), kDebugMenuKey);
    g_warp_keep = mf_extras_cheat_read(g_config_path.c_str(), kWarpKeepKey);
    g_warp_ok = false;
    g_warp_stage = 0;
    g_warp_unsaved = false;
    if (g_warp_registered) gba_mod_set_function_hook_enabled(kWarpHookId, 0);
    g_map_applied = g_items_applied = false;
    std::memset(g_map_added, 0, sizeof(g_map_added));
    g_map_raw_pending = false;
    g_revealed.clear();
    g_revealed_room = 0xFFFF;
    // strb r1, [r0]; strb r5, [r4, #2]; mov r0, sb (0xA3 in the Debug ROM,
    // where the menu is always on).
    g_debug_ok = false;
    g_debug_after = 0;
    for (const uint32_t store : kPauseDebugStores)
        if (rom_bytes(rom, size, store - 2, {0x01, 0x70, 0xA5, 0x70, 0x48, 0x46})) {
            g_debug_ok = true;
            g_debug_after = store + 2;
        }
    if (!g_debug_registered) {
        for (const uint32_t store : kPauseDebugStores)
            gba_mod_register_function_entry_plugin(kPauseDebugHookId, store + 2, 1, &on_pause_debug);
        g_debug_registered = true;
    }
    gba_mod_set_function_hook_enabled(kPauseDebugHookId, g_debug_ok ? 1 : 0);
    if (!layout_ok(rom, size)) {
        if (g_debug_ok) std::fprintf(stderr, "extras: debug menu available (%s)\n",
                                     g_debug_menu ? "on" : "off");
        return;
    }
    g_opts = options;
    g_map_ok = rom_bytes(rom, size, kMinimapSetVisitedTiles, {0xF0, 0xB5, 0x57, 0x46}) &&
               // Randomizer seeds rewrite this one's body; either start is fine.
               (rom_bytes(rom, size, kMinimapSetCollectedItems, {0xF0, 0xB5, 0x4F, 0x46}) ||
                rom_bytes(rom, size, kMinimapSetCollectedItems, {0x70, 0xB5, 0x06, 0x1C})) &&
               rom_bytes(rom, size, kPauseScreenMapHandler, {0xF0, 0xB5, 0x57, 0x46}) &&
               rom_word(rom, size, kMinimapCopyTileGfx + 0x58, kMinimapTilesGfx);
    g_blocks_ok = rom_bytes(rom, size, kBlockDestroyBombChainBlock, {0x70, 0xB5, 0x16, 0x4B}) &&
                  rom_word(rom, size, kBlockApplyClipdataAction + 0x34, kClipdataTilemapBehaviors) &&
                  rom_word(rom, size, kBgClipSetBg1BlockValueCommon + 0xCC, kCommonTilemap);
    if (g_map_ok) build_item_strip(rom, size);
    if (!registered) {
        for (const Hook& h : kHooks) gba_mod_register_function_entry_plugin(h.id, h.addr, 1, h.fn);
        registered = true;
    }
    for (const Hook& h : kHooks) gba_mod_set_function_hook_enabled(h.id, 1);
    g_warp_ok = warp_layout(rom, size);
    if (g_warp_ok) {
        if (!g_warp_registered) {
            gba_mod_register_function_entry_plugin(kWarpHookId, kWarpReloadCall, 1, &on_warp_reload);
            gba_mod_register_function_entry_plugin(kWarpHookId, kWarpReloadCall + 4, 1, &on_warp_reload);
            gba_mod_register_function_entry_plugin(kWarpHookId, kWarpTrap, 1, &on_warp_trap);
            g_warp_registered = true;
        }
        gba_mod_set_function_hook_enabled(kWarpHookId, 1);
    }
    g_active = true;
    std::fprintf(stderr,
                 "extras: doors=%d elevators=%d clock=%d no_alarm=%d text=%d map_stats=%d "
                 "cheats(health=%d missiles=%d pbs=%d map=%d/%d items=%d blocks=%d/%d debug=%d/%d "
                 "warp=%d/%d)\n",
                 g_opts.fast_doors, g_opts.fast_elevators, g_opts.accurate_clock,
                 g_opts.no_low_health_alarm, g_opts.fast_text, g_opts.map_stats, g_infinite_health,
                 g_infinite_missiles, g_infinite_pbs, g_reveal_map, g_map_ok, g_reveal_items,
                 g_reveal_blocks, g_blocks_ok, g_debug_menu, g_debug_ok, g_warp_keep, g_warp_ok);
}

const void* mf_extras_menu_items(std::size_t* count) {
    if (count) *count = sizeof(kMenuItems) / sizeof(kMenuItems[0]);
    return kMenuItems;
}

int mf_extras_ui_get(const char* key, int* value_out) {
    const bool* flag = cheat_flag(key);
    if (!flag) return 0;
    if (value_out) *value_out = *flag ? 1 : 0;
    return 1;
}

int mf_extras_ui_set(const char* key, int value) {
    const Cheat* c = find_cheat(key);
    if (!c) return 0;
    *c->flag = value != 0;
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", c->key,
                              *c->flag ? "1" : "0");
    return 1;
}

int mf_extras_ui_enabled(const char* key) {
    const Cheat* c = find_cheat(key);
    if (!c) return 1;
    if (c->flag == &g_debug_menu) return g_debug_ok ? 1 : 0;
    if (!g_active) return 0;
    if (c->flag == &g_reveal_map) return g_map_ok ? 1 : 0;
    if (c->flag == &g_reveal_items) return g_map_ok && g_reveal_map ? 1 : 0;
    if (c->flag == &g_reveal_blocks) return g_blocks_ok ? 1 : 0;
    if (c->flag == &g_warp_keep) return g_warp_ok ? 1 : 0;
    return 1;
}
