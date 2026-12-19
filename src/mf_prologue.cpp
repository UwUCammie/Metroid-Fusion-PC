// mf_prologue.cpp - playable opening in the original Sector 1 room.
//
// Flow (all transitions are driven from function-entry hooks plus a return
// trap; no guest code is rewritten and no sprite or room data is added or
// changed):
//
//   NewFileIntroHandler -> stop the menu music, switch straight to
//       GAME_MODE_IN_GAME and let the stock first-time gfx/Samus/equipment
//       initialisation run in Main Deck room 0.
//   InGameHandler, right after that first load -> swap the pending load to
//       Sector 1 room 0 through its upper-left door (from the running ROM's
//       door table) and let the stock transition/reveal load the room. The
//       room is vanilla Sector 1 room 0 with its own native X parasites.
//   InGameHandler, once the reveal is done -> stand Samus up with control.
//   SpriteUpdate (before the engine's Samus/sprite collision) -> when any X
//       parasite's hitbox touches Samus, mark contact and let that frame's
//       engine collision/absorption play out.
//   InGameHandler, next frame -> fade the palettes to black through the stock
//       colour-fading path.
//   After the fade -> reset the transient run state that playing the room
//       touched (clock, explored-map bits, replay, minimap buffers) and hand
//       back to the stock new-file intro: GAME_MODE_FILE_SELECT_OR_INTRO with
//       sub-game mode 2 = 1, so NewFileIntroHandler plays its normal intro
//       scenes, saves the new file (Sram_ProcessIntroSave 0..3) and enters the
//       normal station briefing / Main Deck start.
//
// skip_new_game_intro keeps its meaning: Start during the prologue skips the
// prologue and the intro, runs the stock intro save stages and goes to the
// station briefing. During the stock intro Start still skips as before.
//
// The prologue state lives in unused EWRAM (after the Roaming SA-X /
// infection / fast-load state) so savestates keep it.

#include "mf_prologue.h"

#include "mf_replay.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm.h"
#include "runtime_bus_bridge.h"

#include <cstdio>
#include <cstring>

namespace {

// --- Guest layout (Metroid Fusion USA, decomp 419e87c) ----------------------
constexpr uint32_t kNewFileIntroHandler = 0x08087708;
constexpr uint32_t kNewFileSelectHandler = 0x0809E598;
constexpr uint32_t kInGameHandler = 0x0800DD24;
constexpr uint32_t kSpriteUpdate = 0x0800E7E8;
constexpr uint32_t kSramProcessIntroSave = 0x0807F0F8;
constexpr uint32_t kStopAllMusicAndSounds = 0x08002774;
constexpr uint32_t kMinimapGetData = 0x08077084;
constexpr uint32_t kMinimapSetVisited = 0x0807576C;
// Return trap inside the cartridge header text, never executed by the game.
constexpr uint32_t kTrap = 0x080000A0;

constexpr uint32_t gGameCompletion = 0x03000014;  // +0 completed, +1 introPlayed
constexpr uint32_t gCurrentArea = 0x0300002C;
constexpr uint32_t gCurrentRoom = 0x0300002D;
constexpr uint32_t gLastDoorUsed = 0x0300002E;
constexpr uint32_t gLastDoorProperties = 0x0300002F;
constexpr uint32_t gMinimapX = 0x03000031;
constexpr uint32_t gMinimapY = 0x03000032;
constexpr uint32_t gSpriteData = 0x03000140;  // [24] x 0x38
constexpr uint32_t gInGameTimer = 0x03000138;  // h, m, s, frames
constexpr uint32_t gMaxInGameTimeFlag = 0x0300013C;
constexpr uint32_t gPauseScreenFlag = 0x03000B84;
constexpr uint32_t gIsLoadingFile = 0x03000B8B;
constexpr uint32_t gCurrentCutscene = 0x03000BDC;
constexpr uint32_t gMainGameMode = 0x03000BDE;
constexpr uint32_t gSubGameMode1 = 0x03000BE0;
constexpr uint32_t gSubGameMode2 = 0x03000BE2;
constexpr uint32_t gFirstRoomLoaded = 0x03000BE3;
constexpr uint32_t gChangedInput = 0x030011EC;
constexpr uint32_t gSamusData = 0x03001244;
constexpr uint32_t gDemoState = 0x03001242;
constexpr uint32_t gPreventMovementTimer = 0x03001348;
constexpr uint32_t gDisableDrawingSamusAndScrolling = 0x0300134A;
constexpr uint32_t gColorFading = 0x03004E58;
constexpr uint32_t gVisitedMinimapTiles = 0x02037C00;
constexpr uint32_t gMinimapDataVisited = 0x02034000;
constexpr uint32_t gMinimapDataMap = 0x02034800;
constexpr uint32_t kMinimapBytes = 0x800;
constexpr uint32_t kVisitedTilesBytes = 0x400;

// SpriteData field offsets.
constexpr int kSpriteSize = 0x38;
constexpr int kMaxSprites = 24;
constexpr int kStatus = 0x00, kY = 0x02, kX = 0x04,
              kSpriteId = 0x1D, kIgnoreSamusTimer = 0x26;
constexpr int kHitboxTop = 0x0A, kHitboxBottom = 0x0C, kHitboxLeft = 0x0E,
              kHitboxRight = 0x10;

// SamusData field offsets.
constexpr int kSamusPose = 0x01, kSamusX = 0x16, kSamusY = 0x18,
              kSamusXVel = 0x1A, kSamusYVel = 0x1C,
              kSamusStandingStatus = 0x20, kSamusAnimCounter = 0x21,
              kSamusAnimFrame = 0x22, kSamusDrawLeft = 0x24,
              kSamusDrawTop = 0x26, kSamusDrawRight = 0x28,
              kSamusDrawBottom = 0x2A;

// Sprite status / constants (see include/constants/sprite.h).
constexpr uint16_t kStatusExists = 1u << 0, kStatusOnScreen = 1u << 1,
                   kStatusHidden = 1u << 13;
constexpr uint8_t kSpriteXParasiteInRoom = 0x34;  // PSPRITE_X_PARASITE_IN_ROOM
constexpr uint8_t kSpriteXParasite = 0x38;        // PSPRITE_X_PARASITE
constexpr uint8_t kSpriteXProximity = 0x36;       // PSPRITE_X_PARASITE_IN_ROOM_PROXIMITY
constexpr uint8_t kSpriteXCoreOr = 0x32;          // PSPRITE_X_PARASITE_CORE_X_OR_PARASITE
constexpr uint8_t kSpriteXFormation = 0x40;       // PSPRITE_X_PARASITE_CORE_X_FORMATION

constexpr int16_t kGameModeInGame = 1;
constexpr int16_t kGameModeMapScreen = 3;
constexpr int16_t kGameModeFileSelectOrIntro = 7;
constexpr int16_t kSubLoadRoom = 3;
constexpr uint8_t kFadeBlack = 2;  // COLOR_FADING_BLACK
constexpr uint16_t kKeyStart = 0x0008;
constexpr uint32_t kAreaDoorsTable = 0x0879B894;
constexpr int kDoorSize = 12;

// The prologue room: vanilla Sector 1 room 0, entered through its upper-left
// door (the normal first entrance from Sector 1 room 11). Its native X
// parasites and zombies are untouched.
constexpr uint8_t kPrologueArea = 1;
constexpr uint8_t kPrologueRoom = 0;

constexpr uint32_t kStateAddr = 0x02035F00;
constexpr uint32_t kStateMagic = 0x4C4F5250u;  // "PROL"

enum State : uint8_t {
    kIdle = 0,
    kStartingStopMusic,  // trap call: StopAllMusicAndSounds from intro handler
    kStarting,           // waiting for the Main Deck first-load frame
    kLoadingRoom,        // Sector 1 room 0 load / reveal in progress
    kActive,             // playable; X contact detection armed
    kContact,            // an X touched Samus; start the fade next frame
    kFadeIntro,          // fading to black after natural contact
    kFadeSkip,           // fading to black after Start skip
    kIntroMapGet,        // trap: MinimapGetData(Main Deck, visited buffer)
    kIntroMapVisited,    // trap: MinimapSetVisitedTilesAndCollectedItems(0)
    kSkipSaveStages,     // trap: Sram_ProcessIntroSave(0..3)
    kSkipStopMusic,      // trap: StopAllMusicAndSounds
    kSkipMapGet,         // trap: MinimapGetData(Main Deck, visited buffer)
    kSkipMapVisited,     // trap: MinimapSetVisitedTilesAndCollectedItems(0)
    kStockIntroPending,  // handoff done; next NewFileIntroHandler runs stock intro
    kStockIntroRunning,  // stock intro in progress (or done) this file
};

struct Block {
    uint32_t magic = 0;
    uint32_t ret = 0;
    uint8_t state = kIdle;
    uint8_t stage = 0;
    uint8_t pad0 = 0;
    uint8_t pad1 = 0;
};

// --- Host state -------------------------------------------------------------------
bool g_enabled = false;
bool g_skip_intro = false;
int g_door_index = -1;

// --- Guest memory -----------------------------------------------------------------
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
int16_t rs16(uint32_t a) { return static_cast<int16_t>(r16(a)); }
void w8(uint32_t a, uint8_t v) { if (uint8_t* p = ptr(a, 1)) *p = v; }
void w16(uint32_t a, uint16_t v) { if (uint8_t* p = ptr(a, 2)) std::memcpy(p, &v, 2); }
void w32(uint32_t a, uint32_t v) { if (uint8_t* p = ptr(a, 4)) std::memcpy(p, &v, 4); }

Block load_block() {
    Block b;
    if (const uint8_t* p = ptr(kStateAddr, sizeof(Block))) std::memcpy(&b, p, sizeof(Block));
    if (b.magic != kStateMagic) return Block{};
    return b;
}
void store_block(const Block& b) {
    if (uint8_t* p = ptr(kStateAddr, sizeof(Block))) std::memcpy(p, &b, sizeof(Block));
}

uint32_t rom_read32(const uint8_t* rom, std::size_t size, uint32_t addr) {
    if (!rom || addr < 0x08000000u) return 0;
    const std::size_t off = addr - 0x08000000u;
    if (off + 4 > size) return 0;
    uint32_t v = 0;
    std::memcpy(&v, rom + off, 4);
    return v;
}

// The first upper-left door in the area's ROM door table whose source room
// is `room`. Sector 1 room 0's door 2 is its upper-left entrance from room 11;
// entering there makes the room's native X drift through Samus's path.
int find_room_door(const uint8_t* rom, std::size_t size, uint32_t area, uint8_t room) {
    const uint32_t door_table = rom_read32(rom, size, kAreaDoorsTable + 4u * area);
    if (door_table < 0x08000000u) return -1;
    for (int i = 0; i < 512; ++i) {
        const uint32_t addr = door_table + static_cast<uint32_t>(i) * kDoorSize;
        if (addr < 0x08000000u || addr - 0x08000000u + kDoorSize > size) return -1;
        const uint8_t* d = rom + (addr - 0x08000000u);
        if (d[0] == 0) return -1;  // DOOR_TYPE_NONE terminates the list
        if (d[1] == room && d[2] < 16 && d[4] < 10) return i;
    }
    return -1;
}

void blank_color_fade() {
    if (uint8_t* p = ptr(gColorFading, 8)) std::memset(p, 0, 8);
    w8(gColorFading, kFadeBlack);
}

void start_fade(Block& b, uint8_t next_state) {
    blank_color_fade();
    w16(gSubGameMode1, kSubLoadRoom);
    b.state = next_state;
    store_block(b);
}

bool is_x_parasite(uint8_t id) {
    return id == kSpriteXParasiteInRoom || id == kSpriteXParasite ||
           id == kSpriteXProximity || id == kSpriteXCoreOr ||
           id == kSpriteXFormation;
}

// Same overlap test SpriteUtilSamusAndSpriteCollision uses.
bool touching_samus(uint32_t sprite_base) {
    const uint16_t status = r16(sprite_base + kStatus);
    if ((status & (kStatusExists | kStatusOnScreen | kStatusHidden)) !=
        (kStatusExists | kStatusOnScreen))
        return false;
    if (r8(sprite_base + kIgnoreSamusTimer) != 0) return false;

    const uint16_t samus_y = r16(gSamusData + kSamusY);
    const uint16_t samus_x = r16(gSamusData + kSamusX);
    const uint16_t samus_top = static_cast<uint16_t>(samus_y + rs16(gSamusData + kSamusDrawTop));
    const uint16_t samus_bottom = static_cast<uint16_t>(samus_y + rs16(gSamusData + kSamusDrawBottom));
    const uint16_t samus_left = static_cast<uint16_t>(samus_x + rs16(gSamusData + kSamusDrawLeft));
    const uint16_t samus_right = static_cast<uint16_t>(samus_x + rs16(gSamusData + kSamusDrawRight));

    const uint16_t sprite_y = r16(sprite_base + kY);
    const uint16_t sprite_x = r16(sprite_base + kX);
    const uint16_t sprite_top = static_cast<uint16_t>(sprite_y + rs16(sprite_base + kHitboxTop));
    const uint16_t sprite_bottom = static_cast<uint16_t>(sprite_y + rs16(sprite_base + kHitboxBottom));
    const uint16_t sprite_left = static_cast<uint16_t>(sprite_x + rs16(sprite_base + kHitboxLeft));
    const uint16_t sprite_right = static_cast<uint16_t>(sprite_x + rs16(sprite_base + kHitboxRight));

    return sprite_bottom >= samus_top && sprite_top < samus_bottom &&
           sprite_right >= samus_left && sprite_left < samus_right;
}

// Stand Samus up with control. RoomReset puts her in the first-load pose and
// the first Main Deck load drove the gunship beam-down flags until we swapped
// rooms; clear those so she can move and is drawn in Sector 1.
void give_control() {
    w8(gSamusData + kSamusPose, 0);  // SPOSE_STANDING
    w8(gSamusData + kSamusAnimCounter, 0);
    w8(gSamusData + kSamusAnimFrame, 0);
    w8(gSamusData + kSamusStandingStatus, 0);  // STANDING_GROUND
    w16(gSamusData + kSamusXVel, 0);
    w16(gSamusData + kSamusYVel, 0);
    w16(gPreventMovementTimer, 0);
    w8(gDisableDrawingSamusAndScrolling, 0);
}

// Reset the run state playing the prologue touched. The first part rebuilds
// the Main Deck minimap buffers the briefing draws from; the caller follows
// with the final mode flags for either the stock intro or the briefing.
void reset_transient_map_end() {
    if (const uint8_t* src = ptr(gMinimapDataVisited, kMinimapBytes))
        if (uint8_t* dst = ptr(gMinimapDataMap, kMinimapBytes))
            std::memcpy(dst, src, kMinimapBytes);
    if (uint8_t* p = ptr(gVisitedMinimapTiles, kVisitedTilesBytes))
        std::memset(p, 0, kVisitedTilesBytes);
}

void reset_transient_run_state() {
    w32(gInGameTimer, 0);
    w8(gMaxInGameTimeFlag, 0);
    w8(gCurrentArea, 0);
    w8(gCurrentRoom, 0);
    w8(gLastDoorUsed, 0);
    w8(gLastDoorProperties, 0);
    w8(gCurrentCutscene, 0);
    w8(gIsLoadingFile, 0);
    w8(gFirstRoomLoaded, 0);
    w8(gMinimapX, 20);
    w8(gMinimapY, 13);
}

// --- Trap dispatch ----------------------------------------------------------------
// Returns from the guest routine we borrowed the CPU for straight to where
// the hijacked function (InGameHandler / NewFileIntroHandler) should return.
int return_to(ArmCpuState* cpu, uint32_t ret, uint32_t value) {
    cpu->R[0] = value;
    cpu->R[15] = ret & ~1u;
    return 1;
}

int on_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    Block b = load_block();
    if (b.magic != kStateMagic) return 0;
    switch (b.state) {
    case kStartingStopMusic:
        // Menu music stopped: enter gameplay; next frame loads the first room.
        w16(gMainGameMode, kGameModeInGame);
        w16(gSubGameMode1, 0);
        w8(gSubGameMode2, 0);
        w8(gPauseScreenFlag, 0);
        w8(gCurrentCutscene, 0);
        w8(gCurrentArea, 0);
        w8(gCurrentRoom, 0);
        w8(gLastDoorUsed, 0);
        w8(gIsLoadingFile, 0);
        w8(gFirstRoomLoaded, 0);
        b.state = kStarting;
        store_block(b);
        return return_to(cpu, b.ret, 0);

    case kIntroMapGet:
        reset_transient_map_end();
        b.state = kIntroMapVisited;
        store_block(b);
        cpu->R[0] = 0;  // AREA_MAIN_DECK
        cpu->R[14] = kTrap | 1u;
        cpu->R[15] = kMinimapSetVisited;
        return 1;
    case kIntroMapVisited:
        reset_transient_run_state();
        mf_replay_reset();
        b.state = kStockIntroPending;
        b.stage = 0;
        store_block(b);
        w16(gMainGameMode, kGameModeFileSelectOrIntro);
        w8(gSubGameMode2, 1);
        w16(gSubGameMode1, 0);
        w8(gPauseScreenFlag, 0);
        return return_to(cpu, b.ret, 0);

    case kSkipSaveStages:
        if (b.stage < 3) {
            ++b.stage;
            store_block(b);
            cpu->R[0] = b.stage;
            cpu->R[14] = kTrap | 1u;
            cpu->R[15] = kSramProcessIntroSave;
            return 1;
        }
        // All save stages done: silence the sector music, then reset the map.
        b.state = kSkipStopMusic;
        store_block(b);
        cpu->R[14] = kTrap | 1u;
        cpu->R[15] = kStopAllMusicAndSounds;
        return 1;
    case kSkipStopMusic:
        b.state = kSkipMapGet;
        store_block(b);
        cpu->R[0] = 0;  // MINIMAP_MAIN_DECK
        cpu->R[1] = gMinimapDataVisited;
        cpu->R[14] = kTrap | 1u;
        cpu->R[15] = kMinimapGetData;
        return 1;
    case kSkipMapGet:
        reset_transient_map_end();
        b.state = kSkipMapVisited;
        store_block(b);
        cpu->R[0] = 0;  // AREA_MAIN_DECK
        cpu->R[14] = kTrap | 1u;
        cpu->R[15] = kMinimapSetVisited;
        return 1;
    case kSkipMapVisited:
        // Match the stock post-intro state entering the BSL map briefing.
        reset_transient_run_state();
        w8(gSubGameMode2, 0);
        w16(gSubGameMode1, 0);
        w8(gPauseScreenFlag, 1);
        w16(gMainGameMode, kGameModeMapScreen);
        mf_replay_reset();
        b.state = kIdle;
        b.stage = 0;
        store_block(b);
        return return_to(cpu, b.ret, 0);

    default:
        return 0;
    }
}

// --- Hooks ------------------------------------------------------------------------
int on_file_select_handler(uint32_t, int, ArmCpuState*) {
    if (!g_enabled) return 0;
    // A fresh visit to the file select screen means the next new file should
    // get its own prologue (even if the last file's stock intro was skipped
    // or already finished).
    Block b = load_block();
    if (b.magic == kStateMagic) store_block(Block{});
    return 0;
}

int on_intro_handler(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu) return 0;
    Block b = load_block();
    if (b.state == kStockIntroPending) {
        // Our handoff: let the stock intro run from its first scene.
        b.state = kStockIntroRunning;
        store_block(b);
        return 0;
    }
    if (b.state == kStockIntroRunning) return 0;
    if (b.state != kIdle) return 0;

    // Only the first scene of a fresh new file is replaced; a file whose
    // intro already played (or a re-entry) keeps the stock path.
    if (r16(gSubGameMode1) != 0) return 0;
    if (r8(gGameCompletion + 1) == 1) return 0;
    if (r8(gDemoState) != 0) return 0;

    Block nb;
    nb.magic = kStateMagic;
    nb.ret = cpu->R[14];
    nb.state = kStartingStopMusic;
    store_block(nb);
    cpu->R[14] = kTrap | 1u;
    cpu->R[15] = kStopAllMusicAndSounds;
    return 1;
}

int on_ingame_handler(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu) return 0;
    Block b = load_block();
    if (b.magic != kStateMagic) return 0;
    const int16_t sub = static_cast<int16_t>(r16(gSubGameMode1));

    switch (b.state) {
    case kStarting:
        if (sub != 1) return 0;  // wait until the first room load is done
        {
            if (g_door_index < 0) {
                // Unexpected ROM: stay out of the way.
                b.state = kIdle;
                store_block(b);
                return 0;
            }
            w8(gCurrentArea, kPrologueArea);
            w8(gLastDoorUsed, static_cast<uint8_t>(g_door_index));
            w8(gCurrentRoom, kPrologueRoom);
            w8(gLastDoorProperties, 0);
            w8(gSubGameMode2, 0);
            w8(gDisableDrawingSamusAndScrolling, 0);
            blank_color_fade();
            // Re-enter case 0 this same frame: load Sector 1 room 0 through
            // the ordinary transition path (gUnk_3000be3 is 1 now, so the
            // door index above selects the room and its entry position).
            w16(gSubGameMode1, 0);
            b.state = kLoadingRoom;
            store_block(b);
            return 0;
        }
    case kLoadingRoom:
        if (sub != 2) return 0;
        give_control();
        b.state = kActive;
        store_block(b);
        return 0;
    case kActive:
        if (sub != 2) return 0;
        if (g_skip_intro && (r16(gChangedInput) & kKeyStart)) {
            start_fade(b, kFadeSkip);
            return 0;
        }
        return 0;
    case kContact:
        start_fade(b, kFadeIntro);
        return 0;
    case kFadeIntro:
        if (sub != 0) return 0;  // still fading
        // Fade finished: rebuild the minimap buffers, then let the stock
        // new-file intro run and do the save / briefing / Main Deck hand-off.
        b.ret = cpu->R[14];
        b.stage = 0;
        b.state = kIntroMapGet;
        store_block(b);
        cpu->R[0] = 0;  // MINIMAP_MAIN_DECK
        cpu->R[1] = gMinimapDataVisited;
        cpu->R[14] = kTrap | 1u;
        cpu->R[15] = kMinimapGetData;
        return 1;
    case kFadeSkip:
        if (sub != 0) return 0;  // still fading
        // Start skip: run the stock intro save stages via the trap.
        b.ret = cpu->R[14];
        b.stage = 0;
        b.state = kSkipSaveStages;
        store_block(b);
        cpu->R[0] = 0;
        cpu->R[14] = kTrap | 1u;
        cpu->R[15] = kSramProcessIntroSave;
        return 1;
    default:
        return 0;
    }
}

// Called at SpriteUpdate entry, before the engine's Samus/sprite collision.
int on_sprite_update(uint32_t, int, ArmCpuState*) {
    if (!g_enabled) return 0;
    Block b = load_block();
    if (b.magic != kStateMagic || b.state != kActive) return 0;
    if (static_cast<int16_t>(r16(gSubGameMode1)) != 2) return 0;
    if (r8(gDemoState) != 0) return 0;

    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + static_cast<uint32_t>(i) * kSpriteSize;
        if (!(r16(base + kStatus) & kStatusExists)) continue;
        if (!is_x_parasite(r8(base + kSpriteId))) continue;
        if (touching_samus(base)) {
            b.state = kContact;
            store_block(b);
            return 0;  // let the engine absorb it for this frame's visuals
        }
    }
    return 0;
}

bool is_thumb_push(const std::uint8_t* rom_bytes, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (!rom_bytes || off + 2 > size) return false;
    return (rom_bytes[off + 1] & 0xFE) == 0xB4;  // push {..} / push {.., lr}
}

}  // namespace

bool mf_prologue_active() {
    Block b = load_block();
    if (b.magic != kStateMagic) return false;
    return b.state >= kStartingStopMusic && b.state <= kSkipMapVisited;
}

void mf_prologue_init(const std::uint8_t* rom, std::size_t size, bool intro_supported,
                      bool skip_intro) {
    g_enabled = false;
    g_skip_intro = skip_intro;
    g_door_index = -1;
    for (const char* id : {"mf-prologue-intro", "mf-prologue-ingame",
                           "mf-prologue-sprite", "mf-prologue-trap",
                           "mf-prologue-filesel"})
        gba_mod_set_function_hook_enabled(id, 0);
    store_block(Block{});
    if (!intro_supported || !rom) return;
    for (uint32_t addr : {kNewFileIntroHandler, kNewFileSelectHandler, kInGameHandler,
                          kSpriteUpdate, kSramProcessIntroSave,
                          kStopAllMusicAndSounds, kMinimapGetData, kMinimapSetVisited}) {
        if (!is_thumb_push(rom, size, addr)) {
            std::fprintf(stderr, "prologue: ROM layout not recognized (0x%08X); disabled\n",
                         static_cast<unsigned>(addr));
            return;
        }
    }
    g_door_index = find_room_door(rom, size, kPrologueArea, kPrologueRoom);
    if (g_door_index < 0) {
        std::fprintf(stderr, "prologue: Sector 1 room 0 door not found; disabled\n");
        return;
    }
    gba_mod_register_function_entry_plugin("mf-prologue-intro", kNewFileIntroHandler, 1,
                                           &on_intro_handler);
    gba_mod_register_function_entry_plugin("mf-prologue-ingame", kInGameHandler, 1,
                                           &on_ingame_handler);
    gba_mod_register_function_entry_plugin("mf-prologue-sprite", kSpriteUpdate, 1,
                                           &on_sprite_update);
    gba_mod_register_function_entry_plugin("mf-prologue-trap", kTrap, 1, &on_trap);
    gba_mod_register_function_entry_plugin("mf-prologue-filesel", kNewFileSelectHandler, 1,
                                           &on_file_select_handler);
    for (const char* id : {"mf-prologue-intro", "mf-prologue-ingame",
                           "mf-prologue-sprite", "mf-prologue-trap",
                           "mf-prologue-filesel"})
        gba_mod_set_function_hook_enabled(id, 1);
    g_enabled = true;
    std::fprintf(stderr, "prologue: original Sector 1 opening enabled%s\n",
                 skip_intro ? " (Start skips)" : "");
}
