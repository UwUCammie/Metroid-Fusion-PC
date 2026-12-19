// mf_sax.cpp - optional "Roaming SA-X" for solo play (see mf_sax.h).
//
// The SA-X is the game's own Sector 5 (ARC) SA-X sprite. Nothing is
// reimplemented: five function-entry hooks steer stock code.
//
//   * SpriteLoadRoomSprites (room load): decides whether the SA-X is in the
//     room being entered, makes graphics room for it and spawns the sprite
//     (the same field writes SpriteSpawnPrimary performs).
//   * SaXArc (its AI, every frame): finishes setup on its second frame (moves
//     a wandering SA-X to its spot and drops it in), holds a following SA-X in
//     the doorway for the computed delay, and records where it is.
//   * EventCheckOn_PowerBombsDownloaded / EventCheckOn_EngagedSaXArc: answered
//     for this sprite only (caller must be the ARC SA-X code), so SaXArcInit
//     takes its "walk in" or "chase through the door" branch.
//   * SpriteUpdate (every in-game frame): timers, and the music calls, made by
//     running the game's own fade-to-track routine (unk_372c) with a return
//     trap back into SpriteUpdate.
//
// Graphics: the SA-X body is streamed into OBJ gfx row 0 and its projectiles
// live in row 1 (palette rows 8-9). Room sprites using rows 0-1 are moved to
// free rows (VRAM + palette copy and a new spriteset slot); sprites that
// cannot be moved are removed, unless they matter (bosses, pads, items...), in
// which case the SA-X does not enter.
//
// Between encounters the SA-X walks the sector map one screen at a time,
// drifting towards Samus (how fast and how hard it homes in depends on the
// frequency setting). It turns up when Samus enters the room it is in, and it
// never steps into the room she is standing in, so it is always met at a door.
//
// Radar (mf_radar.cpp): the heart monitor next to the minimap reports how close
// it is: green while it is far off or resting, through yellow to red as it gets
// closer, red while it is in the room or chasing.
//
// State lives in unused EWRAM, so save states and rewind keep it consistent
// with the game. The netplay runner never calls mf_sax_init.

#include "mf_sax.h"

#include "mf_difficulty.h"
#include "mf_prologue.h"
#include "mf_radar.h"
#include "mf_sax_ai.h"
#include "mf_sprite_rows.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

#include "mf_sax_rooms.inc"

namespace {

// --- Guest layout (Metroid Fusion USA, decomp 419e87c) -----------------------
constexpr uint32_t kSpriteLoadRoomSprites = 0x0800F96C;
constexpr uint32_t kSpriteUpdate = 0x0800E7E8;
constexpr uint32_t kSaXSeeAndLocateSamus = 0x080157FC;
constexpr uint32_t kSaXChaseCheck = 0x08015DD4;  // unk_15dd4
constexpr uint32_t kSaXArcCheckCollisionRunning = 0x08019098;
constexpr uint32_t kSaXArc = 0x080199A8;
constexpr uint32_t kSaXArcDelayBeforeShootingBeamInit = 0x08019808;
constexpr uint32_t kSaXArcShootingBeamInit = 0x08019894;
constexpr uint32_t kSaXArcCodeBegin = 0x08018F50;  // src/sprites_AI/sa_x_arc.c
constexpr uint32_t kSaXArcCodeEnd = 0x08019C28;
constexpr uint32_t kEventPowerBombsDownloaded = 0x08060CC0;
constexpr uint32_t kEventEngagedSaXArc = 0x08060CA8;
constexpr uint32_t kFadeToTrack = 0x0800372C;  // unk_372c(timer, track, priority)
constexpr uint32_t kElevatorPad = 0x080473BC;  // ElevatorPad AI
// Return trap for host-initiated guest calls: an address inside the cartridge
// header logo, which the game never executes.
constexpr uint32_t kReturnTrap = 0x08000010;

// --- Fighting it (the SA-X boss's rules) ---------------------------------------
// The game's projectile code singles out PSPRITE_SA_X_BOSS: charged Wave Beam
// shots (9 damage per beam) and Screw Attack / Speed Booster contact (10, and
// Samus bounces off) are what damage it. Its weakness is only "can be frozen",
// so uncharged shots and missiles bounce off (with the Ice Beam they freeze it).
// The Ice Beam would make charged shots freeze it too, so for our SA-X a charged
// shot reads as a beam weakness and keeps hurting it (see on_get_weakness). While the projectile hit checks and the
// contact hit run, our SA-X briefly carries the boss's ID, so the game's own
// code applies the boss's damage, debris and sounds; a second trap returns to
// the caller and puts the ID back. (Randomizer seeds rewrite the per-beam hit
// functions, but not the hit check that calls them.)
constexpr uint32_t kProjectileCheckHittingSprite = 0x08082888;
constexpr uint32_t kContactDamageHitSprite = 0x08083474;
constexpr uint32_t kHitReturnTrap = 0x08000080;  // header logo, like kReturnTrap
// SaXBoss (its AI): runs the knockback, kneeling and the start of the
// transformation, the parts of the boss's AI that SaXArc does not have.
constexpr uint32_t kSaXBoss = 0x0801B250;
constexpr uint8_t kSaXBossId = 0xC0;
constexpr uint32_t kPrimarySpriteStats = 0x082E4D4C;   // u16[7] per sprite: health first
constexpr uint32_t kSpriteGfxPointers = 0x0879A5D8;    // sSpritesGraphicsPointers
constexpr uint32_t kSpritePalPointers = 0x0879A8D4;    // sSpritesPalettePointers
constexpr uint8_t kIceBeamCoreXId = 0xC2;              // the SA-X's own core-X
constexpr uint32_t kCoreXIdleOam = 0x0832AF80;         // sBeamCoreXAbilityOam_Idle
constexpr uint16_t kBossHealthFallback = 350;
constexpr uint32_t gBossWork2 = 0x030007F3, gBossWork3 = 0x030007F4;
constexpr uint32_t gWrittenToMosaicH = 0x0300120C;
constexpr uint32_t gEquipment = 0x03001310;
constexpr uint32_t kBeamStatus = gEquipment + 0x0A;
constexpr uint8_t kBeamWave = 1u << 3;
constexpr uint8_t kBeamIce = 1u << 4;
// GetSpriteWeakness: the same in the cartridge and randomizer seeds.
constexpr uint32_t kGetSpriteWeakness = 0x08083044;
constexpr uint16_t kWeaknessBeam = 0x02;  // WEAKNESS_BEAM_BOMBS
// gProjectileData: 16 x 0x20. The hit check wants status bits 0x11 set and
// reads y, x and the hitbox below. Types 5-9 are the charged beams (each
// uncharged type + 5).
constexpr uint32_t gProjectileData = 0x03000960;
constexpr int kProjectileCount = 16, kProjectileSize = 0x20;
constexpr int kProjStatus = 0x00, kProjY = 0x08, kProjX = 0x0A, kProjType = 0x0F,
              kProjHitboxTop = 0x16, kProjHitboxBottom = 0x18, kProjHitboxLeft = 0x1A,
              kProjHitboxRight = 0x1C;
constexpr uint8_t kProjCanHit = 0x11;
constexpr uint8_t kProjChargedFirst = 5, kProjChargedLast = 9;
// SaXBoss poses: knockback (0x4F/0x50), falling back down (0x43/0x44), the
// jump it picks on landing (0x45-0x4A), kneeling (0x51/0x52) and the
// transformation (0x53).
constexpr uint8_t kBossPoseKnockbackInit = 0x4F, kBossPoseKnockback = 0x50,
                  kBossPoseKnockbackFallInit = 0x43, kBossPoseKnockbackFall = 0x44,
                  kBossPoseJumpFirst = 0x45, kBossPoseJumpLast = 0x4A,
                  kBossPoseKneelInit = 0x51, kBossPoseKneel = 0x52,
                  kBossPoseTransformInit = 0x53;
// SaXBoss's kneel (pose 0x52) counts down work1, then starts the SA-X's melt
// into its monster form and counts down work2. We stop it as work1 runs out
// and hold the kneel (work1 0, work2 high) while it turns into its core-X the
// way the monster does: SaXMonsterDying's mosaic, with the graphics swapped
// while the mosaic is at its coarsest.
// sSaXMonsterDyingMosaicValues, indexed by a counter that runs down from 44.
constexpr uint8_t kMorphMosaic[45] = {
    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE,
    0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
    0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
constexpr int kMorphStart = 44;  // first index used
constexpr int kMorphSwap = 15;   // the coarsest mosaic: the core-X replaces it here
constexpr int kKillsToRetire = 9;  // after this many it stops hunting the file

constexpr uint32_t gCurrentArea = 0x0300002C;
constexpr uint32_t gCurrentRoom = 0x0300002D;
constexpr uint32_t gLastDoorProperties = 0x0300002F;
constexpr uint32_t gCurrentRoomEntry = 0x030000A4;  // struct RoomEntry
constexpr uint32_t gSaXSpawnPosition = 0x030000DC;  // {u16 x, u16 y}
constexpr uint32_t gCurrentPowerBomb = 0x03000110;  // struct PowerBomb
constexpr uint32_t gSpriteData = 0x03000140;        // [24] x 0x38
constexpr uint32_t gSpritesetSpriteIds = 0x03000680;
constexpr uint32_t gSpritesetSpriteGfxSlots = 0x0300068F;
constexpr uint32_t gCurrentSprite = 0x030006BC;
constexpr uint32_t gSaXVision = 0x030007A7;         // struct SaXVision
constexpr uint32_t gEscapeStatus = 0x030008D7;
constexpr uint32_t gIsLoadingFile = 0x03000B8B;
// 0 until the first room since entering gameplay (file load, new game, game
// over) has loaded; gIsLoadingFile is already clear by then on a file load.
constexpr uint32_t gFirstRoomLoaded = 0x03000BE3;
constexpr uint32_t gFrameCounter16 = 0x03000002;
constexpr uint32_t gMinimapX = 0x03000031;
constexpr uint32_t gMinimapY = 0x03000032;
constexpr uint32_t gOamData = 0x03000DE8;
constexpr uint32_t gNextOamSlot = 0x030011EE;
constexpr uint32_t gMinimapData = 0x02034800;  // this sector's whole map
constexpr uint32_t gDemoState = 0x03001242;
constexpr uint32_t gSamusData = 0x03001244;
constexpr uint32_t gSaXData = 0x03001458;           // struct SaXData
constexpr uint32_t kSamusPose = gSamusData + 0x01;
constexpr uint32_t kSamusSpeedboost = gSamusData + 0x06;
constexpr uint32_t kSamusNewProj = gSamusData + 0x09;
constexpr uint32_t kSamusX = gSamusData + 0x16;
constexpr uint32_t kSamusY = gSamusData + 0x18;

constexpr uint32_t kRoomEnemyData = gCurrentRoomEntry + 0x08;  // const u8*
constexpr uint32_t kRoomMusicTrack = gCurrentRoomEntry + 0x16;
constexpr uint32_t kRoomMapX = gCurrentRoomEntry + 0x0E;
constexpr uint32_t kRoomMapY = gCurrentRoomEntry + 0x0F;

// struct SpriteData field offsets.
constexpr int kSpriteSize = 0x38;
constexpr int kMaxSprites = 24;
constexpr int kStatus = 0x00, kY = 0x02, kX = 0x04, kHealth = 0x14,
              kSpriteId = 0x1D, kRoomSlot = 0x1E, kGfxSlot = 0x1F,
              kPaletteRow = 0x20, kBgPriority = 0x21, kDrawOrder = 0x22,
              kRamSlot = 0x23, kPose = 0x24, kSamusCollision = 0x25,
              kIgnoreSamusTimer = 0x26, kSpritesetSlotProps = 0x2A,
              kWork0 = 0x2D, kWork1 = 0x2E, kWork2 = 0x2F, kWork3 = 0x30,
              kWork4 = 0x31, kFreezeTimer = 0x32, kProperties = 0x34,
              kFrozenPalOffset = 0x35, kNumberOfX = 0x36;
constexpr int kHitboxTop = 0x0A, kHitboxBottom = 0x0C, kHitboxLeft = 0x0E,
              kHitboxRight = 0x10, kAnimFrame = 0x16, kOamPointer = 0x18,
              kAnimCounter = 0x1C, kDrawDistanceTop = 0x27, kDrawDistanceBottom = 0x28,
              kDrawDistanceSides = 0x29, kIsft = 0x2C;
constexpr uint8_t kSecondarySprite = 1u << 7;  // kProperties
constexpr uint8_t kImmuneToProjectiles = 1u << 6;  // kProperties
// Bit values matching GBA SPRITE_STATUS_* (refs/mf/include/constants/sprite.h).
constexpr uint16_t kStatusExists = 1u << 0, kStatusOnScreen = 1u << 1,
                   kStatusNotDrawn = 1u << 2, kStatusMosaic = 1u << 5,
                   kStatusXFlip = 1u << 6, kStatusFacingRight = 1u << 9,
                   kStatusDetected = 1u << 10, kStatusHidden = 1u << 13,
                   kStatusIgnoreProjectiles = 1u << 15;
static_assert(kStatusMosaic == 0x0020u && kStatusXFlip == 0x0040u &&
                  kStatusFacingRight == 0x0200u && kStatusDetected == 0x0400u &&
                  kStatusHidden == 0x2000u && kStatusIgnoreProjectiles == 0x8000u,
              "SPRITE_STATUS_* bitmask mismatch");
constexpr uint8_t kSscHurtsSamus = 2;
constexpr uint8_t kPoseWalking = 0x02;
constexpr uint8_t kPoseFallingInit = 0x15;
constexpr uint8_t kPoseFalling = 0x16;
constexpr uint8_t kPoseRunningInit = 0x17;
constexpr uint8_t kPoseRunning = 0x18;
constexpr uint8_t kPoseWaitingInDoor = 0x19;        // PB branch of SaXArcInit
constexpr uint8_t kPoseWaitingInDoorChase = 0x1B;   // engaged branch
constexpr uint8_t kPoseOpeningDoorChase = 0x1C;
constexpr uint8_t kPoseBeamShoot = 0x2C;
constexpr uint8_t kPoseMissileDelay = 0x2E;
constexpr uint8_t kPoseMissileShoot = 0x30;
constexpr uint8_t kPoseMissileIdle = 0x32;
constexpr uint8_t kPoseMidAirInit = 0x37;
constexpr uint8_t kPoseMidAir = 0x38;
constexpr uint8_t kPoseTurnChaseInit = 0x39;
constexpr uint8_t kPoseMorphInit = 0x3B;
constexpr uint8_t kPoseRolling = 0x3E;
constexpr uint8_t kPoseStoppedAtPillar = 0x4A;
constexpr uint8_t kPoseIdleAfterWeapon = 0x4C;
constexpr uint8_t kPoseTurnAfterWeaponInit = 0x4D;

// gSaXData pose constants & direction bits.
constexpr uint8_t kSaXPoseStanding = 2;
constexpr uint8_t kSaXPoseShooting = 3;
constexpr uint16_t kKeyRight = 0x0010u;
constexpr uint16_t kKeyLeft = 0x0020u;

// Secondary sprite IDs for SA-X arsenal.
constexpr uint8_t kSSpriteSaXSuperMissile = 0x01;
constexpr uint8_t kSSpriteSaXPowerBomb = 0x44;

// Samus poses used for vision/combat awareness.
constexpr uint8_t kSamusPoseMorphBall = 13;
constexpr uint8_t kSamusPoseRolling = 14;
constexpr uint8_t kSamusPoseMorphMidAir = 16;
constexpr uint8_t kSamusPoseUsingElevator = 23;
constexpr uint8_t kSamusPoseShinespark = 36;
constexpr uint8_t kSamusPoseFrozen = 48;
constexpr uint8_t kSamusPoseFrozenFalling = 49;
constexpr uint8_t kSamusPoseFrozenMorph = 50;
constexpr uint8_t kSamusPoseFrozenMorphFalling = 51;

constexpr uint8_t kSaXArcId = 0xA0;
constexpr uint8_t kUnusedSpriteId = 0x10;  // empty spriteset entry
constexpr uint8_t kMarker = 0xEE;          // roomSlot of our SA-X
constexpr int kSpritesetEntries = 15;

constexpr uint32_t kSaXGfx = 0x082E6D60;   // sSpritesGraphicsPointers[ARC]
constexpr uint32_t kSaXPal = 0x082E7D60;   // sSpritesPalettePointers[ARC]
constexpr uint32_t kObjGfxRows = 0x06014000;  // VRAM_OBJ + 0x4000, 2 KB/row
constexpr uint32_t kObjPalRows = 0x05000300;  // PALRAM_OBJ + 0x100, 32 B/row
constexpr int kRowBytes = 2048, kPalRowBytes = 32, kRows = 8, kSaXRows = 2;

constexpr uint16_t kMusicSaXAppearance = 21;

// Sprites whose presence in a room's enemy list makes it off-limits for a
// wandering SA-X: bosses and their doors, save / recharge / Navigation / data
// / security / control pads, abilities, story props and events, and every
// scripted SA-X. (It can still follow you into these rooms.)
bool blocks_wandering(uint8_t id) {
    switch (id) {
    case 0x0E:                                     // Core-X target
    case 0x11:                                     // SA-X elevator
    case 0x19: case 0x1A: case 0x1C: case 0x1E:    // nav, gunship, security, data
    case 0x1F:                                     // save
    case 0x20:                                     // Box ceiling debris
    case 0x28: case 0x29: case 0x2A:               // recharge
    case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F: case 0x30:  // stabilizers
    case 0x3A:                                     // Arachnus
    case 0x3F: case 0x40:                          // morph ball, Core-X formation
    case 0x44: case 0x45: case 0x46: case 0x47: case 0x48: case 0x49:  // abilities
    case 0x4B: case 0x4C: case 0x4D:               // Zazabi, Omega husk, ice ability
    case 0x51: case 0x52: case 0x53: case 0x54: case 0x55:  // Yakuza, statue, scientist, Nettori, Box 2
    case 0x56: case 0x57: case 0x58: case 0x59:    // beam Core-X
    case 0x62:                                     // Box
    case 0x65: case 0x66: case 0x67: case 0x68: case 0x69:  // control pads
    case 0x77:                                     // Box debris
    case 0x8C: case 0x8D:                          // SA-X (TRO 1, NOC)
    case 0x8E:                                     // pre-destroyed data pad
    case 0x9F:                                     // shake trigger (events)
    case 0xA0:                                     // SA-X (ARC)
    case 0xA6:                                     // Serris
    case 0xAF:                                     // Core-X before Varia core
    case 0xB2:                                     // destroyed data pad
    case 0xBA: case 0xBB: case 0xBC:               // Metroid, lab debris, SA-X lab
    case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4:  // SA-X boss/monster, ice Core-X, Omega, gunship end
    case 0xC6: case 0xC7: case 0xC8: case 0xC9: case 0xCA:  // frozen Ridley, door locks, cutscene, husk
    case 0xCB: case 0xCD: case 0xCE:               // Ridley, SA-X (TRO 2), Nightmare
        return true;
    default:
        return id >= 0x8F && id <= 0x9E;           // Gadora (boss doors)
    }
}

// Sprites that are never removed to free graphics rows for the SA-X: all of
// the above plus anything that is part of the room rather than an enemy
// (barriers, gates, platforms, hatches, hazards, banners, animals).
bool is_protected_sprite(uint8_t id) {
    if (blocks_wandering(id)) return true;
    switch (id) {
    case 0x14: case 0x16: case 0x17:               // Zebesian wall, gate, platform
    case 0x1D: case 0x21:                          // area / message banner
    case 0x23: case 0x24: case 0x25:               // electric water, wire
    case 0x35:                                     // toxic gas
    case 0x41: case 0x42: case 0x43:               // Geron (missile)
    case 0x4A: case 0x4E: case 0x4F: case 0x50:    // movable platforms
    case 0x5F:                                     // lava plume
    case 0x75:                                     // missile hatch
    case 0x89: case 0x8A:                          // Zoro cocoon / husk
    case 0xA1:                                     // elevator pad
    case 0xA7:                                     // pillar
    case 0xAA: case 0xAB: case 0xAC:               // bubbles, water drop
    case 0xB0: case 0xB1:                          // escape timer digits
    case 0xB6: case 0xB7: case 0xB8:               // Etecoon, tire swing, Dachora
    case 0xBF:                                     // continual X spawner
    case 0xC5:                                     // electric water (Box 2)
    case 0xCC:                                     // pre-spawn
        return true;
    default:
        return id >= 0x78 && id <= 0x87;           // Geron (super missile, power bomb)
    }
}

// --- Tuning (frames at 60 Hz) -------------------------------------------------
// Per frequency setting: rare, normal, frequent, relentless.
struct Pace {
    uint32_t grace;               // no SA-X right after loading
    uint32_t cool_min, cool_max;  // after it loses you
    uint32_t rest_min, rest_max;  // after it wanders off unnoticed
    uint32_t step;                // frames per map screen it walks
    uint32_t bias;                // % of steps taken towards Samus
    int place_min;                // screens away it starts hunting from
};
constexpr Pace kPaces[4] = {
    {60 * 60, 180 * 60, 300 * 60, 120 * 60, 210 * 60, 270, 50, 9},
    {30 * 60, 60 * 60, 120 * 60, 45 * 60, 90 * 60, 150, 68, 7},
    {18 * 60, 30 * 60, 60 * 60, 20 * 60, 45 * 60, 96, 82, 5},
    {8 * 60, 12 * 60, 25 * 60, 10 * 60, 20 * 60, 54, 92, 4},
};
const Pace* g_pace = &kPaces[1];
constexpr uint32_t kLinger = 75 * 60;           // it stays in its room this long
constexpr uint32_t kDoorDelay = 30;             // reach the door, open it quickly
constexpr uint32_t kUnitsPerFrame = 12;         // aggressive chase speed across doors
constexpr uint32_t kLoseGap = 7 * 60;           // persistent pursuit before losing trail
constexpr uint8_t kLoseRooms = 3;               // follows up to 3 rooms ahead
constexpr int kMinSpawnBlocks = 6;              // from Samus

// --- Speed Booster ---------------------------------------------------------------
// The SA-X has every ability Samus gets, Speed Booster included, and its suit
// is the better one. Samus reaches her booster speed (20 sub-pixels a frame,
// against 12 running) after about 140 frames at full run, some 26 blocks of
// runway. When a chase run starts with at least kBoostRunway clear blocks of
// floor ahead towards her, the SA-X commits to a boost run (two runs in
// three; every one with MF_SAX_DEBUG): it holds its fire, charges for
// kBoostChargeFrames (about 8 blocks with the acceleration) and then speeds
// up to 26 within a few frames. From Samus's booster speed up it boosts the
// way she does:
// the game's own booster palette cycle and echoes on its art (mf_skin.cpp,
// through mf_sax_boost_view), the booster sounds, speed booster blocks
// breaking in front of and under it, and contact instead of shooting.
constexpr int kStockRunSpeed = 12;       // sSaXRunningSpeed's top entry
constexpr int kBoostChargeFrames = 45;     // running frames, from the start of the run
constexpr int kBoostRunway = 10;           // blocks
constexpr int kBoostActiveSpeed = 20;    // SAMUS_X_SPEEDBOOST_VELOCITY_CAP
constexpr int kBoostTopSpeed = 26;
constexpr int kBoostEchoTail = 16;       // gSamusEcho.timer after the boost
constexpr uint32_t kSoundPlay = 0x0800270C;
constexpr uint32_t kSoundStop = 0x08002738;
constexpr uint32_t kBlockApplySpeedBoosterDamage = 0x0806B644;  // (x, y, action)
constexpr uint16_t kSoundBoostRevUp = 0x6A;  // Samus: on reaching booster speed
constexpr uint16_t kSoundBoostLoop = 0x6B;   // Samus: every 17 frames after 1 s
constexpr uint8_t kSdaSpeedBooster = 1, kSdaSpeedBoosterOnGround = 4;

// Its shinespark. Boosting (or for a while after a boost ends short of a wall,
// the way Samus stores a charge), it sparks at Samus when she is straight
// above it, up and ahead on its diagonal, or across a gap on its level. It
// winds up in the air like Samus (SPOSE_DELAY_BEFORE_SHINESPARKING, a bit
// quicker), flies until something solid stops it (breaking speed booster
// blocks on the way), shakes the screen and drops. A third faster than hers:
// 32 straight (Samus 24), 26 x 16 diagonally (Samus 20 x 12). On Samus-format
// art (sax.mfs, or the cartridge look) it shows her shinespark frames.
enum SparkPhase : uint8_t { kSparkNone = 0, kSparkWindup = 1, kSparkFlying = 2, kSparkAfter = 3 };
enum SparkDir : uint8_t { kSparkUp = 0, kSparkSide = 1, kSparkDiag = 2 };
constexpr int kSparkWindupFrames = 20;   // Samus: 30
constexpr int kSparkSpeed = 32;
constexpr int kSparkDiagX = 26, kSparkDiagY = 16;
constexpr int kSparkAfterFrames = 16;    // sSamusAnim_DelayAfterShinesparking's first frame
constexpr int kSparkMaxFrames = 150;
constexpr int kSparkStoreFrames = 180;
constexpr uint32_t kScreenShakeStartVertical = 0x0806258C;    // (duration, intensity)
constexpr uint32_t kScreenShakeStartHorizontal = 0x080625C0;
constexpr uint16_t kSoundSparkWindup = 0x99;  // SPOSE_DELAY_BEFORE_SHINESPARKING
constexpr uint16_t kSoundSparkCrash = 0x9A;   // SPOSE_DELAY_AFTER_SHINESPARKING
constexpr uint8_t kSaXPoseMidAirGfx = 5;      // SA_X_POSE_MID_AIR

// --- Persistent state (guest EWRAM, unused padding before gNeverReformBlocks) -
constexpr uint32_t kStateAddr = 0x02035E40;
constexpr uint32_t kMagic = 0x34584153;  // "SAX4"

enum Mode : uint8_t { kNone = 0, kLingering = 1, kChasing = 2 };
enum Spawn : uint8_t {
    kNoSpawn = 0,
    kWander = 1,
    kWanderQuiet = 2,
    kFollow = 3,
    kFollowOpen = 4,      // vertical / no-hatch passage (no door-opening beam)
    kFollowElevator = 5,  // waiting in elevator shaft after Samus rode elevator
    kElevatorRide = 6,    // riding the elevator pad smoothly into the room
    kEnterDoor = 7,       // just stepped through a door into Samus's room
};

#pragma pack(push, 1)
struct State {
    uint32_t magic;
    uint32_t rng;
    uint32_t timer;        // kNone: cooldown. kLingering: time left away from it.
    uint16_t follow_wait;  // frames a following SA-X stays in the doorway/elevator
    uint16_t spawn_x, spawn_y;
    uint16_t sax_x, sax_y, samus_x, samus_y;  // last observed positions
    uint16_t last_seen_x, last_seen_y;        // last visual/audible Samus location
    uint16_t nav_land_x, nav_land_y;          // planned jump/climb landing target
    uint16_t lost_sight_timer;                // frames since last visual/audio contact
    uint16_t stuck_timer;                     // frames without closing distance in chase
    uint16_t pb_cooldown;                     // frames before another Power Bomb flush
    uint16_t last_dist;                       // previous Manhattan distance to target
    uint8_t mode;
    uint8_t area, room;    // where the SA-X is
    uint8_t rooms_ahead;   // rooms left before it caught up
    uint8_t prev_area, prev_room;
    uint8_t spawn;         // Spawn waiting for its setup / elevator ride
    uint8_t present;       // our SA-X exists in the current room
    uint8_t waiting;       // it was still hidden in its doorway/elevator
    uint8_t music;         // we changed the music and owe a restore
    uint8_t kill;          // remove sprites that still use rows 0-1
    uint8_t hunting;       // hunt_* holds where it is on the map
    uint8_t hunt_area, hunt_x, hunt_y;
    uint8_t prev_hunt_x, prev_hunt_y;         // previous hunter minimap tile
    uint8_t prev_samus_mx, prev_samus_my;     // previous Samus minimap tile
    int8_t samus_mdx, samus_mdy;              // inferred Samus sector heading (-1..1)
    uint8_t nav_climbing;                     // remaining Space-Jump climb boosts
    uint8_t turn_cooldown;                    // frames before another BFS turnaround
    uint8_t elev_dir;                         // 1=arriving up, 2=arriving down
    uint16_t hunt_step;    // frames to its next step
    // Fighting it. Added after the fields above, so older save states read
    // these as zero: full health, not fighting, no kills.
    uint16_t hp;           // health it keeps while it follows you (0 = full)
    uint8_t kills;         // this file's kills (the save file's copy wins)
    uint8_t fight;         // Fight
    uint16_t core_timer;   // frames into the mosaic, then since it became its core-X
    uint8_t core_bob;      // index into kCoreFloatY
    uint8_t core_left;     // the core-X flies left
    uint8_t boss_saved;    // gBossWork2/3 are saved below while SaXBoss runs
    uint8_t boss_work2, boss_work3;
    uint8_t shoot_cooldown;  // brief sprint window between Ice Beam shots
    // Door-follow entry snapshot (added last, older states read zero).
    uint16_t entry_x, entry_y;  // Samus's entry point in this room
    uint8_t entry_fix;          // park at the door entry while waiting
    // Speed Booster (added last, older states read zero: not boosting).
    uint8_t boost_run;     // frames into a committed boost run (0 = none)
    uint8_t boost_speed;   // sub-pixels per frame while boosting (0 = not)
    uint8_t boost_frames;  // frames since the boost kicked in (sound timing)
    uint8_t boost_tail;    // echo frames left after the boost ends
    uint8_t boost_decided; // this run's commit decision was made
    // Shinespark (added last, older states read zero: none, nothing stored).
    uint8_t spark_phase;   // SparkPhase
    uint8_t spark_dir;     // SparkDir
    uint8_t spark_timer;   // frames into the phase
    uint8_t spark_store;   // frames left on a stored charge
};
#pragma pack(pop)
// mf_infection.cpp's state starts at 0x02035EA0.
static_assert(sizeof(State) <= 0x60, "state must fit the free EWRAM gap");

enum Fight : uint8_t {
    kFightNone = 0,
    kFightKnockback = 1,  // SaXBoss runs it: knocked back and falling
    kFightDying = 2,      // SaXBoss runs it: kneeling, then transforming
    kFightMorph = 3,      // SaXBoss runs it held in the kneel: mosaic into the core-X
    kFightCore = 4,       // its core-X flies away
};

bool g_enabled = false;
bool g_roaming = false;  // random rooms (the "Roaming SA-X" option)
// MF_SAX_DEBUG=1: no grace or cooldown, every eligible room, decisions logged.
bool g_debug = false;
// MF_SAX_TRACE=1: per-frame SA-X screen position / on-screen transitions.
bool g_trace = false;

// --- Guest memory -------------------------------------------------------------
uint8_t* ptr(uint32_t addr, uint32_t len = 1) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    auto in = [&](uint32_t base, uint32_t size) {
        return addr >= base && addr - base + len <= size;
    };
    if (in(0x03000000u, 0x8000u)) return bus->iwram_ptr() + (addr - 0x03000000u);
    if (in(0x02000000u, 0x40000u)) return bus->ewram_ptr() + (addr - 0x02000000u);
    if (in(0x06000000u, 0x18000u)) return bus->vram_ptr() + (addr - 0x06000000u);
    if (in(0x05000000u, 0x400u)) return bus->pal_ptr() + (addr - 0x05000000u);
    return nullptr;
}

const uint8_t* rom(uint32_t addr, uint32_t len) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus || !bus->rom_ptr() || addr < 0x08000000u) return nullptr;
    const std::size_t offset = addr - 0x08000000u;
    if (offset + len > bus->rom_size()) return nullptr;
    return bus->rom_ptr() + offset;
}

uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a); return p ? *p : 0; }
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
void w8(uint32_t a, uint8_t v) { if (uint8_t* p = ptr(a)) *p = v; }
void w16(uint32_t a, uint16_t v) { if (uint8_t* p = ptr(a, 2)) std::memcpy(p, &v, 2); }
void w32(uint32_t a, uint32_t v) { if (uint8_t* p = ptr(a, 4)) std::memcpy(p, &v, 4); }

bool load(State& s) {
    const uint8_t* p = ptr(kStateAddr, sizeof(State));
    if (!p) return false;
    std::memcpy(&s, p, sizeof(State));
    return s.magic == kMagic;
}
void save(const State& s) {
    if (uint8_t* p = ptr(kStateAddr, sizeof(State))) std::memcpy(p, &s, sizeof(State));
}

// Its Speed Booster is on (glowing, echoing, breaking speed booster blocks).
bool boosting(const State& s) { return s.boost_speed >= kBoostActiveSpeed; }

uint32_t next_random(State& s) {
    uint32_t x = s.rng ? s.rng : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    s.rng = x;
    return x;
}
uint32_t random_between(State& s, uint32_t lo, uint32_t hi) {
    return lo + next_random(s) % (hi - lo + 1);
}

void reset(State& s, uint32_t cooldown) {
    const uint32_t seed = s.magic == kMagic ? s.rng : 0;
    std::memset(&s, 0, sizeof(s));
    s.magic = kMagic;
    s.rng = seed ^ (static_cast<uint32_t>(r16(gFrameCounter16)) * 0x45D9F3Bu) ^ 0xA5A5u;
    s.timer = cooldown;
}

void lose(State& s) {
    s.mode = kNone;
    s.rooms_ahead = 0;
    s.timer = g_debug ? 0 : random_between(s, g_pace->cool_min, g_pace->cool_max);
    s.hunting = 0;  // it starts again from far away
    s.hp = 0;       // and at full health
    s.fight = kFightNone;
}

// --- Fighting it ------------------------------------------------------------------
bool g_fight_ok = false;   // the projectile / SaXBoss code is where we expect it
bool g_core_ok = false;    // the core-X graphics and animation are too
uint16_t g_boss_health = kBossHealthFallback;
uint32_t g_core_gfx = 0, g_core_pal = 0;

// The boss's health; Easy halves it, as the difficulty does for the boss.
uint16_t full_health() {
    uint16_t h = g_boss_health;
    if (mf_difficulty_current() == kMfEasy) h = static_cast<uint16_t>(h / 2);
    return h ? h : 1;
}

// Kills on this file: the save file's copy when there is one.
int kills(State& s) {
    const int stored = mf_file_sax_kills();
    if (stored >= 0) s.kills = static_cast<uint8_t>(stored);
    return s.kills;
}
bool retired(State& s) { return kills(s) >= kKillsToRetire; }

// On the retail game it stays away until the story has shown it: the Main
// Deck elevator cutscene where the SA-X first appears.
constexpr uint32_t gEventCounter = 0x03000B87;
constexpr uint8_t kEventSaXElevatorCutsceneEnds = 0x0D;  // EVENT_SA_X_ELEVATOR_CUTSCENE_ENDS
bool g_story_gate = false;
bool story_ready() { return g_debug || !g_story_gate || r8(gEventCounter) >= kEventSaXElevatorCutsceneEnds; }

// Not hunting this file: before that cutscene, after nine kills, or during
// the playable new-file prologue (the original Sector 1 opening before X
// contact).
bool dormant(State& s) { return !story_ready() || retired(s) || mf_prologue_active(); }

void add_kill(State& s) {
    const int k = std::min(kills(s) + 1, 15);
    s.kills = static_cast<uint8_t>(k);
    mf_file_set_sax_kills(k);
    std::fprintf(stderr, "roaming SA-X: defeated (%d of %d)%s\n", k, kKillsToRetire,
                 k >= kKillsToRetire ? "; it stops hunting this file" : "");
}

// --- Host-initiated guest calls -------------------------------------------------
struct GuestCall { uint32_t fn, a0, a1, a2; };
std::deque<GuestCall> g_calls;
ArmCpuState g_saved{};
bool g_in_call = false;
bool g_skip_frame_hook = false;

void queue_fade_to_track(uint16_t timer, uint16_t track, uint8_t priority) {
    if (g_calls.size() < 4) g_calls.push_back({kFadeToTrack, timer, track, priority});
}

// Queued calls run back to back at the start of the next SpriteUpdate, before
// any sprite's AI.
constexpr std::size_t kMaxGuestCalls = 12;
bool queue_call(uint32_t fn, uint32_t a0, uint32_t a1 = 0, uint32_t a2 = 0) {
    for (const GuestCall& c : g_calls)
        if (c.fn == fn && c.a0 == a0 && c.a1 == a1 && c.a2 == a2) return true;
    if (g_calls.size() >= kMaxGuestCalls) return false;
    if (g_debug && (fn == kSoundPlay || fn == kSoundStop))
        std::fprintf(stderr, "[sax] sound %s 0x%02X\n", fn == kSoundPlay ? "play" : "stop",
                     static_cast<unsigned>(a0));
    g_calls.push_back({fn, a0, a1, a2});
    return true;
}

// Speed Booster extras whose game functions this ROM was checked to have.
bool g_boost_sounds = false;
bool g_boost_blocks = false;
bool g_spark_shake = false;

// The shinespark sound (0x99, windup and flight) keeps playing until it is
// stopped, as SamusSetPose stops it when Samus's own spark ends. Leave it
// alone while Samus is sparking herself.
void stop_spark_sound() {
    const uint8_t pose = r8(kSamusPose);
    if (g_boost_sounds && pose != kSamusPoseShinespark && pose != kSamusPoseShinespark - 1)
        queue_call(kSoundStop, kSoundSparkWindup);
}

// --- Room inspection -------------------------------------------------------------
uint8_t enemy_sprite_id(uint8_t slot) {
    slot &= 0x7F;
    if (slot > 0x10) return r8(gSpritesetSpriteIds + ((slot - 1) % 16));
    return static_cast<uint8_t>(slot - 1);
}

template <typename F> void for_each_room_enemy(F&& f) {
    const uint32_t list = r32(kRoomEnemyData);
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint8_t* e = rom(list + i * 3u, 3);
        if (!e) e = ptr(list + i * 3u, 3);
        if (!e || e[0] == 0xFF) break;
        f(e[0], e[1], e[2]);
    }
}

// Spritesets are shared between rooms, so only the room's own enemy list
// says what is actually in it.
bool room_blocks_wandering() {
    bool blocked = false;
    for_each_room_enemy([&](uint8_t, uint8_t, uint8_t slot) {
        if (blocks_wandering(enemy_sprite_id(slot))) blocked = true;
    });
    return blocked;
}

// The game keeps one global SA-X state, so ours cannot share a room with a
// scripted SA-X encounter.
bool room_has_scripted_sax() {
    bool found = false;
    for_each_room_enemy([&](uint8_t, uint8_t, uint8_t slot) {
        switch (enemy_sprite_id(slot)) {
        case 0x11: case 0x8C: case 0x8D: case 0xA0: case 0xBC:
        case 0xC0: case 0xC1: case 0xC9: case 0xCD:
            found = true;
            break;
        default:
            break;
        }
    });
    return found;
}

// Collision type of a clipdata block (CLIPDATA_TYPE_*), 0xFF if unknown.
constexpr uint32_t gClipDecomp = 0x0300009C;      // gBackgroundsData.pClipDecomp
constexpr uint32_t gClipWidth = 0x030000A0;
constexpr uint32_t gClipHeight = 0x030000A2;
constexpr uint32_t gElevatorDirection = 0x03004DDA;
constexpr uint32_t gClipCollisions = 0x03004DE0;  // gTilemapAndClipPointers.pClipCollisions
constexpr uint32_t gClipBehaviors = 0x03004DE4;   // gTilemapAndClipPointers.pClipBehaviors
constexpr uint32_t gHatchData = 0x03004DEC;       // struct HatchData[6], 4 bytes each
constexpr uint8_t kClipAir = 0, kClipSolid = 1, kClipLastSlope = 7, kClipEnemyOnly = 8,
                  kClipStopEnemy = 9, kClipTank = 10, kClipDoor = 11, kClipPlatform = 12;
constexpr uint16_t kBehaviorElevatorDown = 1, kBehaviorElevatorUp = 2,
                   kBehaviorWallLadder = 8, kBehaviorCeilingLadder = 9,
                   kBehaviorDoorSlotBase = 0x80, kBehaviorDoorSlotEnd = 0x9D,
                   kBehaviorSpeedBlockNoReform = 0x20, kBehaviorSpeedBlockReform = 0x21;

// Matches sClipdataTilemapCollisionTypes[0..463] (refs/mf/src/data/clipdata_data.c)
// for dynamically written clipdata entries carrying CLIPDATA_TILEMAP_FLAG (0x8000):
// broken blocks, opened/opening door hatches, closed hatches, tanks, etc.
uint8_t tilemap_collision_type(uint16_t idx) {
    if (idx < 16u) {
        if (idx == 0u || (idx >= 2u && idx <= 4u)) return kClipAir;
        if (idx == 14u) return kClipStopEnemy;
        return kClipSolid;
    }
    const uint16_t col = idx & 15u;
    if (idx < 80u) {
        if (col == 10u || col == 11u) return kClipSolid;
        if (idx >= 28u && idx <= 30u) return kClipTank;
        return kClipAir;  // includes all opening/open door frames (17..25, 33..41, 49..57, 65..73)
    }
    if (idx < 400u) return (col < 12u) ? kClipDoor : kClipAir;
    if (idx < 464u) {
        if (col == 4u || col == 9u || col >= 12u) return kClipAir;
        if (col == 10u || col == 11u) return kClipSolid;
        return kClipDoor;
    }
    return kClipSolid;
}

struct ClipMap {
    uint32_t map = 0, collisions = 0, behaviors = 0;
    int w = 0, h = 0;
    bool open_speed_blocks = false;  // a boost run plans through them
    uint8_t at(int x, int y) const {
        if (x < 0 || x >= w || y < 0) return kClipSolid;
        if (y >= h) return kClipAir;
        if (open_speed_blocks && speed_block(x, y)) return kClipAir;
        const uint16_t v = r16(map + 2u * static_cast<uint32_t>(y * w + x));
        uint8_t t = 0xFF;
        int hatch_slot = -1;
        if (v & 0x8000u) {
            const uint16_t idx = v & 0x7FFFu;
            t = tilemap_collision_type(idx);
            if (t == kClipDoor && idx >= 80u && idx < 400u && (idx & 15u) < 12u)
                hatch_slot = static_cast<int>((idx & 15u) % 6u);
        } else {
            const uint8_t* p = rom(collisions + v, 1);
            t = p ? *p : 0xFF;
            if (t == kClipDoor) {
                const uint16_t beh = behavior(x, y);
                if (beh >= kBehaviorDoorSlotBase && beh <= kBehaviorDoorSlotEnd)
                    hatch_slot = static_cast<int>((beh - kBehaviorDoorSlotBase) % 6u);
            }
        }
        if (t == kClipDoor) {
            // Matches ClipdataConvertToCollision: door is AIR while hatch state == 2 (open).
            if (hatch_slot >= 0 &&
                (r8(gHatchData + static_cast<uint32_t>(hatch_slot) * 4u + 1u) & 3u) == 2u) {
                return kClipAir;
            }
            return kClipSolid;
        }
        return t;
    }
    uint16_t behavior(int x, int y) const {
        if (x < 0 || x >= w || y < 0 || y >= h || !behaviors) return 0;
        const uint16_t v = r16(map + 2u * static_cast<uint32_t>(y * w + x));
        if (v & 0x8000u) return 0;
        const uint8_t* b = rom(behaviors + 2u * v, 2);
        if (!b) return 0;
        uint16_t out = 0;
        std::memcpy(&out, b, 2);
        return out;
    }
    bool air(int x, int y) const { return at(x, y) == kClipAir; }
    bool passable(int x, int y) const {
        const uint8_t t = at(x, y);
        return t == kClipAir || t == kClipPlatform || t == kClipEnemyOnly ||
               t == kClipStopEnemy || t == kClipTank ||
               (t > kClipSolid && t <= kClipLastSlope);
    }
    bool solid(int x, int y) const { return at(x, y) == kClipSolid; }
    bool floor(int x, int y) const {
        const uint8_t t = at(x, y);
        return (t >= kClipSolid && t <= kClipLastSlope) || t == kClipPlatform;
    }
    bool slope(int x, int y) const {
        const uint8_t t = at(x, y);
        return t > kClipSolid && t <= kClipLastSlope;
    }
    bool ladder(int x, int y) const {
        const uint16_t b = behavior(x, y);
        return b == kBehaviorWallLadder || b == kBehaviorCeilingLadder;
    }
    bool elevator(int x, int y) const {
        const uint16_t b = behavior(x, y);
        return b == kBehaviorElevatorDown || b == kBehaviorElevatorUp;
    }
    // A speed booster block (reforming or not), which a boosting SA-X breaks.
    bool speed_block(int x, int y) const {
        if (x < 0 || x >= w || y < 0 || y >= h) return false;
        const uint16_t v = r16(map + 2u * static_cast<uint32_t>(y * w + x));
        if (v & 0x8000u) {
            const uint16_t idx = v & 0x7FFFu;  // CLIPDATA_TILEMAP_SPEED_BOOST_BLOCK_*
            return idx == 8u || idx == 9u;
        }
        const uint16_t b = behavior(x, y);  // CLIP_BEHAVIOR_SPEED_BOOST_BLOCK_*
        return b == kBehaviorSpeedBlockNoReform || b == kBehaviorSpeedBlockReform;
    }
};

bool load_clip_map(ClipMap& m) {
    m.map = r32(gClipDecomp);
    m.collisions = r32(gClipCollisions);
    m.behaviors = r32(gClipBehaviors);
    m.w = r16(gClipWidth);
    m.h = r16(gClipHeight);
    return ptr(m.map, 2) && rom(m.collisions, 1) && m.w >= 8 && m.h >= 6 &&
           m.w * m.h <= 0x3000;
}

bool find_elevator_pad(uint16_t* out_x, uint16_t* out_y, uint8_t* out_dir) {
    ClipMap m;
    if (!load_clip_map(m)) return false;
    const int sx = r16(kSamusX) / 64, sy = r16(kSamusY) / 64;
    int best_d = 1 << 20, best_x = -1, best_y = -1;
    uint16_t best_b = 0;
    for (int y = 0; y < m.h; ++y) {
        for (int x = 0; x < m.w; ++x) {
            const uint16_t b = m.behavior(x, y);
            if (b != kBehaviorElevatorDown && b != kBehaviorElevatorUp) continue;
            const int d = std::abs(x - sx) + std::abs(y - sy);
            if (d < best_d) {
                best_d = d;
                best_x = x;
                best_y = y;
                best_b = b;
            }
        }
    }
    if (best_x < 0) return false;
    *out_x = static_cast<uint16_t>(best_x * 64 + 32);
    // Stand on the nearest floor surface in the pad's column: the
    // elevator behavior block is not necessarily the surface block (it
    // can sit in the block above the floor or below its top), and
    // ending the ride a block under the surface makes the SA-X pop out
    // of the ground when its running collision resolves.
    int floor_y = best_y, floor_d = 1 << 20;
    for (int y = 0; y < m.h; ++y) {
        if (!m.floor(best_x, y)) continue;
        const int d = std::abs(y - best_y);
        if (d < floor_d) {
            floor_d = d;
            floor_y = y;
        }
    }
    *out_y = static_cast<uint16_t>(floor_y * 64);
    if (out_dir) {
        // ElevatorDown pad sits at the top of a shaft (riders arrive going UP=1);
        // ElevatorUp pad sits at the bottom of a shaft (riders arrive going DOWN=2).
        *out_dir = (best_b == kBehaviorElevatorDown) ? 1u : 2u;
    }
    return true;
}

// Makes (x, y) (feet, sub-pixels) a spot where the SA-X can appear without
// clipping: three open rows for its body, inside the room, over a floor it
// lands on before the room's bottom edge. Door entry points at a room's top
// or bottom (shafts, no hatch) can lie in the opening or in the floor; this
// moves them to the nearest such spot, upwards first. False: none nearby.
bool settle_spot(uint16_t* x, uint16_t* y) {
    ClipMap m;
    if (!load_clip_map(m)) return false;
    auto ok = [&](int col, int row) {
        if (col < 1 || col >= m.w - 1 || row < 3 || row >= m.h - 1) return false;
        for (int r = row - 2; r <= row; ++r)
            if (!m.passable(col, r)) return false;
        for (int r = row + 1; r < m.h; ++r) {
            if (m.floor(col, r)) return true;
            if (!m.passable(col, r)) return false;
        }
        return false;  // falls out of the room
    };
    const int col0 = *x / 64, row0 = (std::max<int>(*y, 1) - 1) / 64;
    if (ok(col0, row0)) return true;
    for (int d = 1; d <= 10; ++d) {
        for (int dy = -d; dy <= d; ++dy) {
            const int rest = d - std::abs(dy);
            for (int dx : {-rest, rest}) {
                if (!ok(col0 + dx, row0 + dy)) continue;
                *x = static_cast<uint16_t>((col0 + dx) * 64 + 32);
                *y = static_cast<uint16_t>((row0 + dy + 1) * 64);
                return true;
            }
        }
    }
    return false;
}

// Matches SpriteSpawnSecondary (refs/mf/src/sprite.c:1053) using direct guest
// RAM writes so both static-recompiled and interpreter builds behave identically.
bool spawn_secondary_sprite(uint8_t sprite_id, uint8_t part_number, uint8_t gfx_row,
                            uint8_t ram_slot, uint16_t y_pos, uint16_t x_pos,
                            uint16_t status_to_add) {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (r16(base + kStatus) & kStatusExists) continue;
        w16(base + kStatus, static_cast<uint16_t>(
            (kStatusExists | kStatusOnScreen | kStatusNotDrawn) | status_to_add));
        w8(base + kProperties, kSecondarySprite);
        w8(base + kGfxSlot, gfx_row);
        w8(base + kSpriteId, sprite_id);
        w16(base + kY, y_pos);
        w16(base + kX, x_pos);
        w8(base + kRoomSlot, part_number);
        w8(base + kBgPriority, 2);
        w8(base + kDrawOrder, 4);
        w8(base + kPose, 0);
        w16(base + kHealth, 0);
        w8(base + kWork0, 0);
        w8(base + kPaletteRow, 0);
        w8(base + kFrozenPalOffset, 0);
        w8(base + kIgnoreSamusTimer, 1);
        w8(base + kRamSlot, ram_slot);
        w8(base + kSpritesetSlotProps, 0xFF);
        w8(base + kFreezeTimer, 0);
        w8(base + kNumberOfX, 1);
        return true;
    }
    return false;
}

// Matches SaXSetPose for STANDING and SHOOTING (refs/mf/src/sa_x.c:361).
void sax_set_standing_or_shooting(uint8_t sax_pose) {
    if (r8(gSaXData + 0x02)) {
        w16(gSaXData + 0x08, r16(gSaXData + 0x08) ^ (kKeyRight | kKeyLeft));
        w8(gSaXData + 0x02, 0);
    }
    w16(gSaXData + 0x0E, 0);  // xVelocity
    w16(gSaXData + 0x10, 0);  // yVelocity
    w8(gSaXData + 0x12, 0);   // animationDurationCounter
    w8(gSaXData + 0x13, 0);   // currentAnimationFrame
    w8(gSaXData + 0x01, sax_pose);
}

bool samus_is_morphed(uint8_t pose) {
    return pose == kSamusPoseMorphBall || pose == kSamusPoseRolling ||
           pose == kSamusPoseMorphMidAir || pose == kSamusPoseFrozenMorph ||
           pose == kSamusPoseFrozenMorphFalling;
}

bool samus_is_loud() {
    const uint8_t pose = r8(kSamusPose);
    return r8(kSamusNewProj) != 0 || r8(kSamusSpeedboost) != 0 ||
           pose == kSamusPoseShinespark;
}

// Sprites already in the room (the SA-X walking in on a room in progress)
// draw from the gfx slot they were spawned with: move them along with their
// rows, or they show pieces of the SA-X's sheet in its colours. A frozen
// sprite's palette row is 15 - (slot + offset), the freeze colours, so it
// follows the slot. Sprites turning into an X or flying as one (pose 0x5B on)
// use the X's own tiles at slot 0 and stay; secondary sprites move with
// their parent.
void retarget_live_sprites(uint8_t from, uint8_t to) {
    constexpr uint8_t kPoseTurningIntoX = 0x5B;
    bool moved[kMaxSprites] = {};
    auto move = [&](uint32_t base) {
        w8(base + kGfxSlot, to);
        if (r8(base + kFreezeTimer))
            w8(base + kPaletteRow, static_cast<uint8_t>(15 - (to + r8(base + kFrozenPalOffset))));
    };
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < kMaxSprites; ++i) {
            const uint32_t base = gSpriteData + i * kSpriteSize;
            if (!(r16(base + kStatus) & kStatusExists) || r8(base + kRoomSlot) == kMarker ||
                r8(base + kGfxSlot) != from || r8(base + kPose) >= kPoseTurningIntoX)
                continue;
            const bool secondary = (r8(base + kProperties) & kSecondarySprite) != 0;
            if (pass == 0) {
                if (secondary || r8(base + kSpriteId) <= 0x10) continue;
            } else {
                const uint8_t parent = r8(base + kRamSlot);
                if (!secondary || parent >= kMaxSprites || !moved[parent]) continue;
            }
            move(base);
            moved[i] = true;
        }
    }
}

// Frees OBJ gfx rows 0-1 (and palette rows 8-9) for the SA-X and loads its
// sheet there. Returns false if the room cannot host it.
bool make_room_for_sax(bool* kill) {
    *kill = false;
    const uint8_t* sax_gfx = rom(kSaXGfx, kSaXRows * kRowBytes);
    const uint8_t* sax_pal = rom(kSaXPal, kSaXRows * kPalRowBytes);
    uint8_t* vram = ptr(kObjGfxRows, kRows * kRowBytes);
    uint8_t* pal = ptr(kObjPalRows, kRows * kPalRowBytes);
    uint8_t* slots = ptr(gSpritesetSpriteGfxSlots, kSpritesetEntries);
    const uint8_t* ids = ptr(gSpritesetSpriteIds, kSpritesetEntries);
    if (!sax_gfx || !sax_pal || !vram || !pal || !slots || !ids) return false;

    auto rows_of = [&](int i) {
        const uint8_t id = ids[i];
        const int n = id < sizeof(kSpriteRows) ? kSpriteRows[id] : 1;
        return n ? n : 1;
    };
    auto used = [&](int i) { return ids[i] != kUnusedSpriteId && ids[i] > 0x10; };

    bool occupied[kRows] = {};
    for (int i = 0; i < kSpritesetEntries; ++i) {
        if (!used(i) || slots[i] < kSaXRows) continue;
        for (int r = slots[i]; r < slots[i] + rows_of(i) && r < kRows; ++r) occupied[r] = true;
    }

    // Groups of entries sharing a gfx slot in rows 0-1.
    for (int g = 0; g < kSaXRows; ++g) {
        int n = 0;
        bool keep = false;
        for (int i = 0; i < kSpritesetEntries; ++i) {
            if (!used(i) || slots[i] != g) continue;
            if (rows_of(i) > n) n = rows_of(i);
            keep = keep || is_protected_sprite(ids[i]);
        }
        if (n == 0) continue;
        int target = -1;
        for (int r = kSaXRows; r + n <= kRows && target < 0; ++r) {
            bool free = true;
            for (int k = r; k < r + n; ++k) free = free && !occupied[k];
            if (free) target = r;
        }
        if (target < 0) {
            if (keep) return false;
            *kill = true;  // remove them on the SA-X's first frame
            continue;
        }
        uint8_t tmp_gfx[kRows * kRowBytes];
        uint8_t tmp_pal[kRows * kPalRowBytes];
        std::memcpy(tmp_gfx, vram + g * kRowBytes, n * kRowBytes);
        std::memcpy(tmp_pal, pal + g * kPalRowBytes, n * kPalRowBytes);
        std::memcpy(vram + target * kRowBytes, tmp_gfx, n * kRowBytes);
        std::memcpy(pal + target * kPalRowBytes, tmp_pal, n * kPalRowBytes);
        for (int k = target; k < target + n; ++k) occupied[k] = true;
        if (g_debug) std::fprintf(stderr, "[sax] moved gfx row %d (%d rows) to %d\n", g, n, target);
        for (int i = 0; i < kSpritesetEntries; ++i)
            if (used(i) && slots[i] == g) slots[i] = static_cast<uint8_t>(target);
        retarget_live_sprites(static_cast<uint8_t>(g), static_cast<uint8_t>(target));
    }

    std::memcpy(vram, sax_gfx, kSaXRows * kRowBytes);
    std::memcpy(pal, sax_pal, kSaXRows * kPalRowBytes);
    return true;
}

void kill_conflicting_sprites() {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (!(r16(base + kStatus) & kStatusExists)) continue;
        if (r8(base + kRoomSlot) == kMarker) continue;
        if (r8(base + kSpriteId) <= 0x10 || r8(base + kGfxSlot) >= kSaXRows) continue;
        if (r8(base + kPose) >= 0x5B) continue;  // an X now: its own tiles, not the rows
        if (is_protected_sprite(r8(base + kSpriteId))) continue;
        w16(base + kStatus, 0);
    }
}

// Same field writes as SpriteSpawnPrimary, into the first free slot. Room
// sprites have not been loaded yet, so this is normally slot 0.
bool spawn_sprite() {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (r16(base + kStatus) & kStatusExists) continue;
        uint8_t* p = ptr(base, kSpriteSize);
        if (!p) return false;
        std::memset(p, 0, kSpriteSize);
        w16(base + kStatus, kStatusExists | kStatusOnScreen | kStatusNotDrawn);
        w16(base + kY, r16(kSamusY));
        w16(base + kX, r16(kSamusX));
        w8(base + kSpriteId, kSaXArcId);
        w8(base + kRoomSlot, kMarker);
        w8(base + kGfxSlot, 0);
        w8(base + kBgPriority, 2);
        w8(base + kDrawOrder, 4);
        w8(base + kRamSlot, static_cast<uint8_t>(i));
        w8(base + kIgnoreSamusTimer, 1);
        w8(base + kNumberOfX, 1);
        return true;
    }
    return false;
}

// Room loads through a door store Samus's entry point (half a block back into
// the door) in gSaXSpawnPosition. Her height is adjusted afterwards to keep her
// relative position in a tall door, so allow a few blocks of slack. Elevator
// rides change the area and do not count.
// Facing that points from a door tunnel into the room: doors sit at the
// room's left or right edge, so face away from the nearer edge.
bool into_room_facing(uint16_t x) {
    const int w = r16(gClipWidth) * 64;
    return w <= 0 || static_cast<int>(x) < w / 2;
}

// True while (x, y) is in a room-edge door tunnel: at or behind the hatch
// column (hatches stand two blocks in from the room's left/right edge).
bool in_door_tunnel(uint16_t x) {
    const int w = r16(gClipWidth);
    const int bx = x / 64;
    return w > 0 && (bx <= 2 || bx >= w - 3);
}

// kClear: no hatch, an open-frame hatch, or one fully open. kOpening and
// kLocked: keep it hidden in the tunnel for now.
enum class EntryHatch { kClear, kOpening, kLocked };

// Opens the closed hatch the SA-X is emerging through (the one beside it
// toward the room interior), as its Ice Beam does (BgClipCheckProjectileHitHatch)
// but at any security level: the SA-X has them all, and the stock beam
// silently fails on a hatch above Samus's level, leaving it standing in the
// doorway. A hatch the room has locked (locked bit) is reported, not opened.
EntryHatch open_entry_hatch(uint16_t x, uint16_t y, bool face_r) {
    const int bx = x / 64, by = (std::max<int>(y, 1) - 1) / 64;
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t h = gHatchData + i * 4u;
        const uint8_t b0 = r8(h), b1 = r8(h + 1);
        if (!(b0 & 1u)) continue;
        const int hx = r8(h + 2), hy = r8(h + 3);
        if (by < hy || by > hy + 3) continue;
        const int ahead = face_r ? hx - bx : bx - hx;
        if (ahead < 0 || ahead > 3) continue;
        const uint8_t lock_type = (b0 >> 5) & 7u;
        if (lock_type == 6u) return EntryHatch::kClear;         // HATCH_LOCK_OPEN: no cap
        const uint8_t state = b1 & 3u;
        if (state == 2u) return EntryHatch::kClear;                  // open
        if (state == 1u) return EntryHatch::kOpening;
        if (b1 & 4u) return EntryHatch::kLocked;
        // Closed, or closing behind Samus: (re)start the opening animation.
        if (state == 3u) w8(h, static_cast<uint8_t>(b0 & ~0x0Eu));   // currentAnimation = 0
        w8(h + 1, static_cast<uint8_t>((b1 & ~3u) | 1u));            // HATCH_STATE_OPENING
        return EntryHatch::kOpening;
    }
    return EntryHatch::kClear;
}

bool entered_through_door(uint8_t area, uint8_t prev_area) {
    if (area != prev_area) return false;
    const int32_t x = r16(gSaXSpawnPosition), y = r16(gSaXSpawnPosition + 2);
    return std::abs(x - static_cast<int32_t>(r16(kSamusX))) <= 64 &&
           std::abs(y - static_cast<int32_t>(r16(kSamusY))) <= 4 * 64;
}

// --- The SA-X on the map -----------------------------------------------------------
// Minimap tiles are one screen (15x10 blocks) each; rooms are rectangles of
// them starting at the room entry's map position.
constexpr int kMapDim = 32;

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

Rect room_rect() {
    Rect r;
    r.x = r8(kRoomMapX);
    r.y = r8(kRoomMapY);
    const int cw = r16(gClipWidth), ch = r16(gClipHeight);
    r.w = cw > 5 ? (cw - 5) / 15 + 1 : 1;
    r.h = ch > 5 ? (ch - 5) / 10 + 1 : 1;
    return r;
}

// The map screen an object at (x, y) (sub-pixels) in this room is on.
void map_tile_of(uint16_t x, uint16_t y, uint8_t* tx, uint8_t* ty) {
    const Rect r = room_rect();
    const int bx = std::max(0, x / 64 - 2), by = std::max(0, y / 64 - 2);
    *tx = static_cast<uint8_t>(std::clamp(r.x + std::min(bx / 15, r.w - 1), 0, kMapDim - 1));
    *ty = static_cast<uint8_t>(std::clamp(r.y + std::min(by / 10, r.h - 1), 0, kMapDim - 1));
}

bool is_room_tile(int x, int y) {
    if (x < 0 || y < 0 || x >= kMapDim || y >= kMapDim) return false;
    return (r16(gMinimapData + 2u * static_cast<uint32_t>(y * kMapDim + x)) & 0x3FF) != 0xA0;
}

// --- The sector's rooms and doors, read from the ROM being played ----------
// The hunter walks the map along these, and enters rooms at these doors.
// Reading the cartridge's own room and door tables means the graph matches
// whatever ROM is loaded (randomizer seeds and hacks can rewire doors);
// the table generated into mf_sax_rooms.inc is only a fallback.
// sAreaDoorsPointers / sAreaRoomEntryPointers (US; also randomizer seeds).
constexpr uint32_t kAreaDoorsTable = 0x0879B894;
constexpr uint32_t kAreaRoomsTable = 0x0879B8BC;
constexpr uint32_t kRoomEntrySize = 60;  // RoomEntryRom
constexpr uint32_t kDoorSize = 12;       // Door
constexpr int kAreaTables = 10;

struct AreaGraph {
    int area = -1;
    const uint8_t* rom = nullptr;
    bool from_rom = false;
    std::vector<mf_sax_rooms::RoomRect> rooms;  // minimap screens
    std::vector<mf_sax_rooms::DoorEdge> edges;  // same-area doors and elevators
};
AreaGraph g_area_graph;

uint32_t rom32(uint32_t addr) {
    const uint8_t* p = rom(addr, 4);
    if (!p) return 0;
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// Builds the area's graph from the ROM's room and door tables. False when
// they do not look like Fusion's (then the generated table is used).
bool build_area_graph_from_rom(int area, AreaGraph& g) {
    if (area < 0 || area >= kAreaTables) return false;
    uint32_t ptrs[2 * kAreaTables];
    for (int i = 0; i < 2 * kAreaTables; ++i) {
        ptrs[i] = rom32(kAreaDoorsTable + 4u * static_cast<uint32_t>(i));
        if (!rom(ptrs[i], 1)) return false;
    }
    const uint32_t doors = ptrs[area], rooms = ptrs[kAreaTables + area];
    // A table ends where the next one in ROM begins.
    auto table_end = [&](uint32_t base) {
        uint32_t end = base + 256u * kRoomEntrySize;
        for (uint32_t p : ptrs)
            if (p > base && p < end) end = p;
        return end;
    };
    const uint32_t room_end = table_end(rooms);
    for (uint32_t a = rooms; a + kRoomEntrySize <= room_end; a += kRoomEntrySize) {
        const uint8_t* e = rom(a, kRoomEntrySize);
        if (!e) break;
        uint32_t clip;
        std::memcpy(&clip, e + 20, 4);  // pClipData: width, height, then RLE
        const uint8_t* c = rom(clip, 2);
        if (!c || c[0] < 4 || c[1] < 4) break;
        mf_sax_rooms::RoomRect r;
        r.x = e[53];  // mapX
        r.y = e[54];  // mapY
        r.w = static_cast<uint8_t>(c[0] > 5 ? (c[0] - 5) / 15 + 1 : 1);
        r.h = static_cast<uint8_t>(c[1] > 5 ? (c[1] - 5) / 10 + 1 : 1);
        g.rooms.push_back(r);
    }
    if (g.rooms.empty()) return false;
    struct DoorRec { uint8_t type, room, x0, x1, y0, y1, dst; };
    std::vector<DoorRec> ds;
    const uint32_t door_end = table_end(doors);
    for (uint32_t a = doors; a + kDoorSize <= door_end; a += kDoorSize) {
        const uint8_t* d = rom(a, kDoorSize);
        if (!d || d[0] == 0) break;
        ds.push_back({d[0], d[1], d[2], d[3], d[4], d[5], d[6]});
    }
    // Minimap tile of block (bx, by) in room r (rooms have a 2-block border).
    auto tile = [&](const mf_sax_rooms::RoomRect& r, int bx, int by, uint8_t* tx, uint8_t* ty) {
        *tx = static_cast<uint8_t>(r.x + std::clamp((bx - 2) / 15, 0, r.w - 1));
        *ty = static_cast<uint8_t>(r.y + std::clamp((by - 2) / 10, 0, r.h - 1));
    };
    const int nrooms = static_cast<int>(g.rooms.size());
    for (std::size_t i = 0; i < ds.size(); ++i) {
        const DoorRec& a = ds[i];
        const unsigned kind = a.type & 0x0Fu;
        // 0: none, 1: area connection (an elevator to another sector).
        if (kind < 2 || kind > 5 || a.dst >= ds.size() || a.dst == i) continue;
        const DoorRec& b = ds[a.dst];
        if (a.dst < i && b.dst == i) continue;  // the pair is already in
        if ((b.type & 0x0Fu) < 2 || a.room == b.room || a.room >= nrooms || b.room >= nrooms)
            continue;
        mf_sax_rooms::DoorEdge e{};
        e.area_a = e.area_b = static_cast<uint8_t>(area);
        e.room_a = a.room;
        e.room_b = b.room;
        tile(g.rooms[a.room], a.x0, a.y0, &e.tax0, &e.tay0);
        tile(g.rooms[a.room], a.x1, a.y1, &e.tax1, &e.tay1);
        tile(g.rooms[b.room], b.x0, b.y0, &e.tbx0, &e.tby0);
        tile(g.rooms[b.room], b.x1, b.y1, &e.tbx1, &e.tby1);
        // Where Samus comes out of that door (as stock places her).
        e.entry_ax = static_cast<uint16_t>(a.x0 * 64 + 32);
        e.entry_ay = static_cast<uint16_t>((a.y1 + 1) * 64);
        e.entry_bx = static_cast<uint16_t>(b.x0 * 64 + 32);
        e.entry_by = static_cast<uint16_t>((b.y1 + 1) * 64);
        g.edges.push_back(e);
    }
    // Elevators inside the sector (the Main Deck's) come from the table.
    for (const auto& e : mf_sax_rooms::kDoors)
        if (e.tax0 == 255 && e.area_a == area && e.area_b == area) g.edges.push_back(e);
    return true;
}

const AreaGraph& area_graph(int area) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    const uint8_t* rom_now = bus ? bus->rom_ptr() : nullptr;
    AreaGraph& g = g_area_graph;
    if (g.area == area && g.rom == rom_now) return g;
    g = AreaGraph{};
    g.area = area;
    g.rom = rom_now;
    g.from_rom = build_area_graph_from_rom(area, g);
    if (!g.from_rom) {
        g.rooms.clear();
        g.edges.clear();
        if (area >= 0 && area <= 6)
            for (unsigned i = mf_sax_rooms::kRoomOffsets[area];
                 i < mf_sax_rooms::kRoomOffsets[area + 1]; ++i)
                g.rooms.push_back(mf_sax_rooms::kRooms[i]);
        for (const auto& e : mf_sax_rooms::kDoors)
            if (e.area_a == area || e.area_b == area) g.edges.push_back(e);
    }
    if (g_debug)
        std::fprintf(stderr, "[sax] area %d graph: %zu rooms, %zu doors (%s)\n", area,
                     g.rooms.size(), g.edges.size(), g.from_rom ? "rom" : "table");
    return g;
}

// Rooms covering a minimap tile in this area. The schematic minimap stacks
// rooms, so a tile can belong to several rooms; callers treat any matching
// assignment as valid.
int sax_rooms_of_tile(int area, int x, int y, int* out, int max_out) {
    const AreaGraph& g = area_graph(area);
    int n = 0;
    for (std::size_t i = 0; i < g.rooms.size(); ++i) {
        const auto& r = g.rooms[i];
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h && n < max_out)
            out[n++] = static_cast<int>(i);
    }
    return n;
}

// May the hunter step between these minimap tiles? Only within a room, or
// across a real door connection (at its door tiles) between rooms.
bool sax_can_step(int area, int x1, int y1, int x2, int y2) {
    int ra[4], rb[4];
    const int na = sax_rooms_of_tile(area, x1, y1, ra, 4);
    const int nb = sax_rooms_of_tile(area, x2, y2, rb, 4);
    // Off the graph: only the generated fallback table lets it through.
    if (na == 0 || nb == 0) return !area_graph(area).from_rom;
    for (int i = 0; i < na; ++i)
        for (int j = 0; j < nb; ++j)
            if (ra[i] == rb[j]) return true;
    for (const auto& e : area_graph(area).edges) {
        for (int i = 0; i < na; ++i) {
            for (int j = 0; j < nb; ++j) {
                const bool ab = e.area_a == area && e.room_a == ra[i] &&
                                e.area_b == area && e.room_b == rb[j];
                const bool ba = e.area_b == area && e.room_b == ra[i] &&
                                e.area_a == area && e.room_a == rb[j];
                // Connected rooms may step between tiles directly. (The
                // exact door-tile adjacency is not required: on the
                // schematic minimap the two rooms' door tiles are not
                // always neighbours, and requiring them fragmented the
                // graph so the hunter could never reach Samus.)
                if (ab || ba) return true;
            }
        }
    }
    return false;
}

bool samus_tile(int* x, int* y) {
    *x = r8(gMinimapX);
    *y = r8(gMinimapY);
    return *x < kMapDim && *y < kMapDim;
}

int map_distance(const State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return -1;
    return std::abs(sx - s.hunt_x) + std::abs(sy - s.hunt_y);
}

// Starts it on a random screen of this sector at least place_min screens from
// Samus (the farthest one in a small sector).
const mf_sax_rooms::DoorEdge* door_into_room(int area, int room, int x, int y, int max_d,
                                             bool* from_a);

void place_hunter(State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return;
    const Rect here = room_rect();
    const int area = r8(gCurrentArea);
    // Tiles reachable from Samus's room under the door graph, so the
    // hunter never starts in a component it cannot leave.
    bool reach[kMapDim * kMapDim] = {};
    {
        uint16_t queue[kMapDim * kMapDim];
        int qh = 0, qt = 0;
        auto seed = [&](int x, int y) {
            if (x < 0 || y < 0 || x >= kMapDim || y >= kMapDim) return;
            if (here.contains(x, y) || !is_room_tile(x, y)) return;
            const int idx = y * kMapDim + x;
            if (reach[idx]) return;
            reach[idx] = true;
            queue[qt++] = static_cast<uint16_t>(idx);
        };
        // Every tile of a room with a door into Samus's room.
        const int room = r8(gCurrentRoom);
        for (int y = 0; y < kMapDim; ++y)
            for (int x = 0; x < kMapDim; ++x)
                if (door_into_room(area, room, x, y, 2 * kMapDim, nullptr)) seed(x, y);
        static constexpr int kDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        while (qh < qt) {
            const int idx = queue[qh++];
            const int x = idx % kMapDim, y = idx / kMapDim;
            for (const auto& d : kDirs) {
                const int nx = x + d[0], ny = y + d[1];
                if (nx < 0 || ny < 0 || nx >= kMapDim || ny >= kMapDim) continue;
                if (here.contains(nx, ny) || !is_room_tile(nx, ny)) continue;
                const int nidx = ny * kMapDim + nx;
                if (reach[nidx] || !sax_can_step(area, x, y, nx, ny)) continue;
                reach[nidx] = true;
                queue[qt++] = static_cast<uint16_t>(nidx);
            }
        }
    }
    int far_x = -1, far_y = -1, far_d = -1, n = 0, px = -1, py = -1;
    int any_far_x = -1, any_far_y = -1, any_far_d = -1;
    for (int y = 0; y < kMapDim; ++y) {
        for (int x = 0; x < kMapDim; ++x) {
            if (!is_room_tile(x, y) || here.contains(x, y)) continue;
            const int d = std::abs(x - sx) + std::abs(y - sy);
            if (d > any_far_d) { any_far_d = d; any_far_x = x; any_far_y = y; }
            if (!reach[y * kMapDim + x]) continue;
            if (d > far_d) { far_d = d; far_x = x; far_y = y; }
            if (d >= g_pace->place_min && next_random(s) % static_cast<uint32_t>(++n) == 0) {
                px = x;
                py = y;
            }
        }
    }
    if (px < 0) { px = far_x; py = far_y; }
    if (px < 0) { px = any_far_x; py = any_far_y; }
    if (px < 0) return;
    s.hunting = 1;
    s.hunt_area = r8(gCurrentArea);
    s.hunt_x = static_cast<uint8_t>(px);
    s.hunt_y = static_cast<uint8_t>(py);
    s.prev_hunt_x = s.hunt_x;
    s.prev_hunt_y = s.hunt_y;
    s.prev_samus_mx = static_cast<uint8_t>(sx);
    s.prev_samus_my = static_cast<uint8_t>(sy);
    s.samus_mdx = 0;
    s.samus_mdy = 0;
    s.hunt_step = static_cast<uint16_t>(g_pace->step);
    if (g_debug) std::fprintf(stderr, "[sax] hunting from %d,%d (samus %d,%d)\n", px, py, sx, sy);
}

// Track Samus's minimap movement vector so the sector hunter can predict and
// intercept her exit path rather than blindly trailing behind her.
void update_samus_heading(State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return;
    if (s.prev_samus_mx >= kMapDim || s.prev_samus_my >= kMapDim) {
        s.prev_samus_mx = static_cast<uint8_t>(sx);
        s.prev_samus_my = static_cast<uint8_t>(sy);
        return;
    }
    const int dx = sx - static_cast<int>(s.prev_samus_mx);
    const int dy = sy - static_cast<int>(s.prev_samus_my);
    if (dx != 0 || dy != 0) {
        if (std::abs(dx) + std::abs(dy) <= 3) {
            s.samus_mdx = static_cast<int8_t>(dx > 0 ? 1 : (dx < 0 ? -1 : 0));
            s.samus_mdy = static_cast<int8_t>(dy > 0 ? 1 : (dy < 0 ? -1 : 0));
        } else {
            s.samus_mdx = 0;
            s.samus_mdy = 0;
        }
        s.prev_samus_mx = static_cast<uint8_t>(sx);
        s.prev_samus_my = static_cast<uint8_t>(sy);
    }
}

// The door (not an elevator) between a room on minimap tile (x, y) and
// `room`, when the tile is within max_d tiles of that door's tiles on the
// tile's side. *from_a: the tile's room is the edge's room A.
const mf_sax_rooms::DoorEdge* door_into_room(int area, int room, int x, int y, int max_d,
                                             bool* from_a) {
    int rooms[4];
    const int n = sax_rooms_of_tile(area, x, y, rooms, 4);
    const mf_sax_rooms::DoorEdge* best = nullptr;
    int best_d = max_d + 1;
    auto dist = [&](int x0, int y0, int x1, int y1) {
        const int dx = x < x0 ? x0 - x : (x > x1 ? x - x1 : 0);
        const int dy = y < y0 ? y0 - y : (y > y1 ? y - y1 : 0);
        return dx + dy;
    };
    for (int i = 0; i < n; ++i) {
        if (rooms[i] == room) continue;
        for (const auto& e : area_graph(area).edges) {
            if (e.tax0 == 255 || e.area_a != area || e.area_b != area) continue;
            int d = best_d;
            bool a = false;
            if (e.room_a == rooms[i] && e.room_b == room) {
                d = dist(e.tax0, e.tay0, e.tax1, e.tay1);
                a = true;
            } else if (e.room_b == rooms[i] && e.room_a == room) {
                d = dist(e.tbx0, e.tby0, e.tbx1, e.tby1);
            } else {
                continue;
            }
            if (d < best_d) {
                best_d = d;
                best = &e;
                if (from_a) *from_a = a;
            }
        }
    }
    return best;
}

// One screen along the sector map using 32x32 BFS shortest-path navigation and
// predictive interception, never stepping into the room Samus is currently in.
// It heads for the door tiles into Samus's room, so that it can come in
// through a door (try_enter_samus_room).
void step_hunter(State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return;
    const Rect here = room_rect();
    const mf_sax_ai::MapRect samus_room{here.x, here.y, here.w, here.h};
    int nx = s.hunt_x, ny = s.hunt_y;
    const int area = r8(gCurrentArea), room = r8(gCurrentRoom);
    const bool same_area = s.hunt_area == area;
    if (!mf_sax_ai::choose_sector_step_goal(
            s.hunt_x, s.hunt_y, s.prev_hunt_x, s.prev_hunt_y,
            sx, sy, s.samus_mdx, s.samus_mdy, samus_room,
            static_cast<int>(g_pace->bias), next_random(s),
            [](int x, int y) { return is_room_tile(x, y); },
            [&](int x1, int y1, int x2, int y2) {
                return sax_can_step(s.hunt_area, x1, y1, x2, y2);
            },
            [&](int x, int y) {
                return same_area && door_into_room(area, room, x, y, 0, nullptr) != nullptr;
            },
            &nx, &ny)) {
        // Trapped (no legal step from this tile under the door graph):
        // re-place the hunter instead of freezing it off-map forever.
        place_hunter(s);
        return;
    }
    if (nx != s.hunt_x || ny != s.hunt_y) {
        s.prev_hunt_x = s.hunt_x;
        s.prev_hunt_y = s.hunt_y;
        s.hunt_x = static_cast<uint8_t>(nx);
        s.hunt_y = static_cast<uint8_t>(ny);
        if (g_debug)
            std::fprintf(stderr, "[sax] hunter step -> %d,%d (samus %d,%d heading %d,%d)\n",
                         nx, ny, sx, sy, s.samus_mdx, s.samus_mdy);
    }
}

// While chasing but between rooms, the hunter steps along real door
// connections; when it stands on the door tile into Samus's room it
// steps through that door into her room (spawned in it) instead of
// waiting for her to leave and re-enter.
// The same goes for a hunting SA-X between encounters: it walks in
// through the door instead of waiting for Samus to walk into its room.
bool try_enter_samus_room(State& s) {
    if (s.present || s.spawn != kNoSpawn) return false;
    const bool hunting = s.mode == kNone && s.timer == 0;
    if (s.mode != kChasing && !hunting) return false;
    if (hunting && (room_blocks_wandering() || room_has_scripted_sax())) return false;
    const int area = r8(gCurrentArea);
    if (s.hunt_area != area) return false;
    const int room = r8(gCurrentRoom);
    bool from_a = false;
    const auto* found = door_into_room(area, room, s.hunt_x, s.hunt_y, 1, &from_a);
    if (!found) return false;
    bool kill = false;
    if (!make_room_for_sax(&kill) || !spawn_sprite()) {
        // Room cannot currently take it (protected sprites in the SA-X
        // rows, or no free slot): stay in hunt/chase and retry on a
        // later step instead of dropping the chase entirely.
        if (g_debug)
            std::fprintf(stderr, "[sax] door entry blocked this step\n");
        return false;
    }
    s.present = 1;
    s.spawn = kEnterDoor;
    s.kill = kill ? 1 : 0;
    s.area = static_cast<uint8_t>(area);
    s.room = static_cast<uint8_t>(room);
    s.entry_x = from_a ? found->entry_bx : found->entry_ax;
    s.entry_y = from_a ? found->entry_by : found->entry_ay;
    s.entry_fix = 0;
    if (!hunting) {
        s.last_seen_x = r16(kSamusX);
        s.last_seen_y = r16(kSamusY);
    } else {
        // It has not seen Samus yet: it must not know where she is.
        s.last_seen_x = s.last_seen_y = 0;
    }
    if (hunting) {
        // An encounter, as when Samus walks into its room.
        s.mode = kLingering;
        s.timer = kLinger;
        s.nav_land_x = s.nav_land_y = 0;
        s.nav_climbing = 0;
        s.turn_cooldown = s.shoot_cooldown = 0;
        s.lost_sight_timer = s.stuck_timer = 0;
        s.last_dist = 0xFFFF;
        s.boost_run = s.boost_speed = s.boost_frames = s.boost_tail = s.boost_decided = 0;
        if (s.spark_phase == kSparkWindup || s.spark_phase == kSparkFlying) stop_spark_sound();
        s.spark_phase = s.spark_dir = s.spark_timer = s.spark_store = 0;
        queue_fade_to_track(10, kMusicSaXAppearance, 8);
    }
    s.music = 1;
    if (g_debug)
        std::fprintf(stderr, "[sax] entering Samus's room through door at (%u,%u)%s\n",
                     s.entry_x, s.entry_y, hunting ? " (hunting)" : "");
    return true;
}

// Once a frame while the SA-X is between encounters (or between rooms
// while chasing).
void tick_hunter(State& s) {
    if (!g_roaming || r8(gEscapeStatus) || dormant(s)) return;
    update_samus_heading(s);
    const bool chase_absent = s.mode == kChasing && !s.present && s.spawn == kNoSpawn;
    if (!chase_absent && (s.mode != kNone || s.timer)) return;
    const uint8_t area = r8(gCurrentArea);
    if (!s.hunting || s.hunt_area != area) {
        place_hunter(s);
        return;
    }
    if (s.hunt_step > 1) {
        --s.hunt_step;
        return;
    }
    s.hunt_step = static_cast<uint16_t>(g_pace->step);
    if (try_enter_samus_room(s)) return;
    step_hunter(s);
}

// Host-side cache for in-room navigation BFS (recomputed deterministically from
// guest ClipMap + positions, so save-state loads / rewind always stay consistent).
struct NavCache {
    uint32_t clip_map = 0;
    uint8_t area = 0xFF, room = 0xFF;
    int sax_qx = -1, sax_by = -1;  // quarter-block X so edge-triggers never hit stale cache
    int tgt_bx = -1, tgt_by = -1;
    bool facing_right = false;
    uint16_t frame = 0xFFFF;
    mf_sax_ai::NavDecision decision{};
    bool valid = false;
} g_nav_cache;

// --- The fight, frame by frame ----------------------------------------------------
// sIceBeamAbilityFloatingYMovement: the bob of the SA-X's core-X as it flees.
constexpr int8_t kCoreFloatY[64] = {
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 2, 2,
    1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, -1, -2, -2, -2, -2,
    -3, -3, -3, -3, -3, -3, -3, -3, -2, -2, -2, -2, -1, -1, -1, -1, 0, 0, 0, 0};
constexpr uint16_t kCoreHover = 40;   // it hangs there this long, blinking
constexpr uint16_t kCoreFlee = 180;   // then flies off (BeamCoreXFlee's 3 seconds)

bool is_boss_ai_pose(uint8_t pose) {
    return pose == kBossPoseKnockbackInit || pose == kBossPoseKnockback ||
           pose == kBossPoseKnockbackFallInit || pose == kBossPoseKnockbackFall ||
           pose == kBossPoseKneelInit || pose == kBossPoseKneel;
}

// Back from SaXBoss: give gBossWork2/3 back (a boss in the room may use them)
// and end the low-health mosaic, which SaXArc would not keep running.
void end_boss_ai(State& s) {
    if (s.boss_saved) {
        w8(gBossWork2, s.boss_work2);
        w8(gBossWork3, s.boss_work3);
        s.boss_saved = 0;
    }
    if (r8(gSaXData + 0x06)) {
        w8(gSaXData + 0x06, 0);
        w16(gWrittenToMosaicH, 0);
    }
}

void hide_sax_body() {
    w8(gSaXData + 0x00, 0);  // SA_X_SCREEN_FLAG_NOT_PRESENT: no body, no gfx DMA
    w8(gSaXData + 0x06, 0);
    w16(gSaXSpawnPosition, 0xFFFF);
    w16(gSaXSpawnPosition + 2, 0xFFFF);
}

// Done with it: the sprite goes, and the hunt starts over after a cooldown.
void remove_sax(State& s) {
    w16(gCurrentSprite + kStatus, 0);
    hide_sax_body();
    s.present = 0;
    s.waiting = 0;
    s.spawn = kNoSpawn;
    lose(s);
}

// The transformation is over: like the SA-X boss, it turns into its blue
// core-X, which flies away and cannot be absorbed.
void start_core(State& s) {
    const uint32_t me = gCurrentSprite;
    hide_sax_body();
    if (s.music) {
        queue_fade_to_track(60, r16(kRoomMusicTrack), 0);
        s.music = 0;
    }
    s.mode = kNone;
    const uint8_t* gfx = g_core_ok ? rom(g_core_gfx, kSaXRows * kRowBytes) : nullptr;
    const uint8_t* pal = g_core_ok ? rom(g_core_pal, kPalRowBytes) : nullptr;
    uint8_t* vram = ptr(kObjGfxRows, kSaXRows * kRowBytes);
    uint8_t* palram = ptr(kObjPalRows, kPalRowBytes);
    if (!gfx || !pal || !vram || !palram) {
        remove_sax(s);
        return;
    }
    // Its rows hold the core-X now, so its shots go too.
    const uint8_t ram_slot = r8(me + kRamSlot);
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if ((r16(base + kStatus) & kStatusExists) && (r8(base + kProperties) & kSecondarySprite) &&
            r8(base + kRamSlot) == ram_slot)
            w16(base + kStatus, 0);
    }
    // The idle frames it uses (all but the last) are in the core-X sheet's
    // first two rows, palette row 0: the SA-X's own rows 0-1 and row 8.
    std::memcpy(vram, gfx, kSaXRows * kRowBytes);
    std::memcpy(palram, pal, kPalRowBytes);

    uint16_t status = r16(me + kStatus);
    status &= static_cast<uint16_t>(~(kStatusNotDrawn | kStatusHidden | kStatusMosaic |
                                      kStatusXFlip));
    status |= kStatusIgnoreProjectiles;
    w16(me + kStatus, status);
    w16(me + kY, static_cast<uint16_t>(r16(me + kY) - 80));  // up to its chest
    w32(me + kOamPointer, kCoreXIdleOam);
    w16(me + kAnimFrame, 0);
    w8(me + kAnimCounter, 0);
    w8(me + kSamusCollision, 0);
    w8(me + kIgnoreSamusTimer, 1);
    w8(me + kPaletteRow, 0);
    w8(me + kFreezeTimer, 0);
    w8(me + kIsft, 0);
    w8(me + kDrawOrder, 5);
    w8(me + kDrawDistanceTop, 16);
    w8(me + kDrawDistanceBottom, 16);
    w8(me + kDrawDistanceSides, 16);
    w16(me + kHitboxTop, static_cast<uint16_t>(-32));
    w16(me + kHitboxBottom, 32);
    w16(me + kHitboxLeft, static_cast<uint16_t>(-32));
    w16(me + kHitboxRight, 32);
    s.fight = kFightCore;
    s.core_timer = 0;
    s.core_bob = 0;
    s.core_left = r16(kSamusX) > r16(me + kX) ? 1 : 0;  // away from Samus
}

void core_frame(State& s) {
    const uint32_t me = gCurrentSprite;
    hide_sax_body();
    ++s.core_timer;
    w8(me + kSamusCollision, 0);
    w8(me + kIgnoreSamusTimer, 1);
    uint16_t status = r16(me + kStatus);
    if ((s.core_timer & 3) == 0) status ^= kStatusNotDrawn;  // blinking, like BeamCoreXFlee
    // The rest of the mosaic, on the core-X.
    if (s.core_timer <= kMorphSwap) {
        w16(gWrittenToMosaicH, kMorphMosaic[kMorphSwap - s.core_timer]);
        status = s.core_timer < kMorphSwap ? (status | kStatusMosaic)
                                           : (status & static_cast<uint16_t>(~kStatusMosaic));
    }
    w16(me + kStatus, status);
    int y = r16(me + kY) + kCoreFloatY[s.core_bob];
    s.core_bob = static_cast<uint8_t>((s.core_bob + 1) % 64);
    if (s.core_timer > kCoreHover) {
        const int x = r16(me + kX) + (s.core_left ? -8 : 8);
        w16(me + kX, static_cast<uint16_t>(std::clamp(x, 0, 0xFFFF)));
        y -= 2;  // and up, out of reach
    }
    w16(me + kY, static_cast<uint16_t>(std::clamp(y, 0, 0xFFFF)));
    // The last idle frame's tiles are outside the two rows: loop the first seven.
    const uint8_t frame = static_cast<uint8_t>(r16(me + kAnimFrame));
    if (frame >= 7 || (frame == 6 && r8(me + kAnimCounter) >= 6)) {
        w16(me + kAnimFrame, 0);
        w8(me + kAnimCounter, 0);
    }
    if (s.core_timer >= kCoreHover + kCoreFlee) remove_sax(s);
}

// One frame of the fight, before SaXArc runs. Returns 1 when it took the call
// (SaXBoss runs instead, or the core-X is flying).
int fight_frame(State& s, ArmCpuState* cpu, uint8_t& pose, uint16_t status) {
    const uint32_t me = gCurrentSprite;
    if (s.fight == kFightCore) {
        core_frame(s);
        save(s);
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }
    if (!g_fight_ok) return 0;

    // The boss's health for this encounter (SaXInit gave it the ARC SA-X's).
    // Persisted damage applies whenever this spawn's health is above the
    // saved value — including a fresh full-health spawn in a new room
    // (hp == full, which the old hp>full clamp alone let reset to full).
    // It lives until the SA-X dies or the pursuit ends (lose() heals it).
    const uint16_t full = full_health();
    uint16_t hp = r16(me + kHealth);
    if (hp > full) {
        hp = s.hp && s.hp <= full ? s.hp : full;
        w16(me + kHealth, hp);
    } else if (s.hp && s.hp < hp && s.hp <= full) {
        hp = s.hp;
        w16(me + kHealth, hp);
    }

    if (s.fight == kFightKnockback && pose >= kBossPoseJumpFirst && pose <= kBossPoseJumpLast) {
        // Landed from the knockback: back to the chase instead of the boss's jump.
        end_boss_ai(s);
        w8(me + kProperties, static_cast<uint8_t>(r8(me + kProperties) & ~kImmuneToProjectiles));
        w8(me + kPose, kPoseRunningInit);
        pose = kPoseRunningInit;
        s.fight = kFightNone;
        s.nav_climbing = 0;
        s.turn_cooldown = 0;
        s.shoot_cooldown = 0;
        s.hp = hp;
        return 0;
    }
    if (s.fight == kFightDying &&
        ((pose == kBossPoseKneel && r8(me + kWork1) == 1) || pose == kBossPoseTransformInit)) {
        // The melt into the monster would start now: turn into the core-X instead.
        s.fight = kFightMorph;
        s.core_timer = 0;
    }
    if (s.fight == kFightMorph) {
        const int index = kMorphStart - s.core_timer;
        if (index <= kMorphSwap) {
            end_boss_ai(s);
            start_core(s);
            if (s.fight == kFightCore)
                w16(me + kStatus, static_cast<uint16_t>(r16(me + kStatus) | kStatusMosaic));
            w16(gWrittenToMosaicH, kMorphMosaic[kMorphSwap]);
            save(s);
            cpu->R[15] = cpu->R[14] & ~1u;
            return 1;
        }
        ++s.core_timer;
        w16(gWrittenToMosaicH, kMorphMosaic[index]);
        w16(me + kStatus, static_cast<uint16_t>(r16(me + kStatus) | kStatusMosaic));
        w8(gSaXData + 0x06, 1);  // the body's own mosaic flag
        // Held in the kneel, so SaXBoss keeps drawing it and never starts the melt.
        w8(me + kPose, kBossPoseKneel);
        pose = kBossPoseKneel;
        w8(me + kWork1, 0);
        w8(me + kWork2, 0x10);
        save(s);
        cpu->R[15] = kSaXBoss;
        return 1;
    }
    const bool boss_pose = is_boss_ai_pose(pose);
    if (s.fight == kFightKnockback && !boss_pose) {
        // Frozen when hit, so no knockback came of it.
        end_boss_ai(s);
        s.fight = kFightNone;
    }
    if (pose == kBossPoseKneelInit && s.fight != kFightDying) {
        s.fight = kFightDying;
        s.hp = 0;
        add_kill(s);
    }
    const bool hit = (r8(me + kIsft) & 0x7F) == 0x10 && hp < full && !(status & kStatusHidden);
    if (boss_pose || hit || s.fight == kFightDying) {
        if (s.fight == kFightNone) {
            s.fight = kFightKnockback;
            s.nav_climbing = 0;
        }
        if (!s.boss_saved) {
            s.boss_saved = 1;
            s.boss_work2 = r8(gBossWork2);
            s.boss_work3 = r8(gBossWork3);
        }
        if (hp) s.hp = hp;
        save(s);
        cpu->R[15] = kSaXBoss;  // returns to SpriteUpdate like SaXArc would
        return 1;
    }
    if (hp) s.hp = hp;
    return 0;
}

// --- Hooks ------------------------------------------------------------------------
int on_room_load(uint32_t, int, ArmCpuState*) {
    if (!g_enabled) return 0;
    State s{};
    const bool valid = load(s);
    const uint8_t area = r8(gCurrentArea), room = r8(gCurrentRoom);
    bool was_present = valid && s.present;

    if (r8(gIsLoadingFile) || !r8(gFirstRoomLoaded) || r8(gDemoState)) {
        reset(s, g_debug ? 0 : g_pace->grace);
        s.prev_area = area;
        s.prev_room = room;
        save(s);
        return 0;
    }
    if (!valid) {
        // First room since the option was turned on (or an old save state).
        reset(s, g_debug ? 0 : g_pace->grace);
        s.prev_area = 0xFF;
        s.prev_room = 0xFF;
    }

    if (s.fight != kFightNone) {
        // Restore boss work bytes / mosaic before leaving or continuing the chase.
        end_boss_ai(s);
        // Beaten (kneeling, or its core-X): it does not follow or come back
        // here. Knocked back but alive: it follows with the health it has.
        if (s.fight != kFightKnockback) {
            if (s.fight >= kFightMorph) w16(gWrittenToMosaicH, 0);  // mid-mosaic
            lose(s);
            was_present = false;
        }
        s.fight = kFightNone;
        s.boss_saved = 0;
    }
    if (dormant(s)) {
        // Not met yet in the story, or nine kills on this file: no SA-X.
        s.mode = kNone;
        s.present = 0;
        s.spawn = kNoSpawn;
        s.waiting = 0;
        s.hunting = 0;
        if (s.music) {
            queue_fade_to_track(30, r16(kRoomMusicTrack), 0);
            s.music = 0;
        }
        s.prev_area = area;
        s.prev_room = room;
        save(s);
        return 0;
    }

    s.present = 0;
    s.spawn = kNoSpawn;
    s.entry_fix = 0;
    s.kill = 0;
    g_nav_cache = {};
    const bool escape = r8(gEscapeStatus) != 0;
    const bool same_room = area == s.prev_area && room == s.prev_room;
    uint8_t plan = kNoSpawn;
    s.rng ^= static_cast<uint32_t>(area) << 8 ^ room ^ static_cast<uint32_t>(r16(gFrameCounter16)) << 16;

    if (same_room) {
        // Reloaded in place (returning from a cutscene or menu): put it back.
        if (was_present && !escape) plan = kWanderQuiet;
    } else if (s.mode == kChasing) {
        const uint32_t dx = static_cast<uint32_t>(std::abs(s.sax_x - s.samus_x));
        const uint32_t dy = static_cast<uint32_t>(std::abs(s.sax_y - s.samus_y));
        const uint32_t gap = kDoorDelay + (dx + 2 * dy) / kUnitsPerFrame +
                             (s.waiting ? s.follow_wait : 0u);
        s.rooms_ahead = s.waiting ? static_cast<uint8_t>(s.rooms_ahead + 1) : 0;
        const bool via_elevator = (r8(kSamusPose) == kSamusPoseUsingElevator) ||
                                  (r8(gElevatorDirection) != 0);
        const bool door = entered_through_door(area, s.prev_area);
        const uint32_t max_gap = via_elevator ? (kLoseGap + 180u) : kLoseGap;
        if ((!door && !via_elevator) || escape || room_has_scripted_sax() ||
            gap > max_gap || s.rooms_ahead >= kLoseRooms) {
            if (g_debug)
                std::fprintf(stderr, "[sax] lost: door=%d elev=%d spawn=(%u,%u) samus=(%u,%u) gap=%u ahead=%u\n",
                             door ? 1 : 0, via_elevator ? 1 : 0,
                             r16(gSaXSpawnPosition), r16(gSaXSpawnPosition + 2),
                             r16(kSamusX), r16(kSamusY),
                             static_cast<unsigned>(gap), s.rooms_ahead);
            lose(s);
        } else if (via_elevator) {
            plan = kFollowElevator;
            s.follow_wait = static_cast<uint16_t>(std::clamp<uint32_t>(gap, 45u, 120u));
            uint16_t ex = r16(kSamusX), ey = r16(kSamusY);
            uint8_t edir = r8(gElevatorDirection);
            uint8_t pad_dir = 0;
            if (find_elevator_pad(&ex, &ey, &pad_dir) && edir == 0) edir = pad_dir;
            if (edir == 0) edir = 2;  // default descending into shaft
            s.spawn_x = ex;
            s.spawn_y = ey;
            s.elev_dir = edir;
        } else if (!was_present || dx + 2 * dy > 512) {
            // It never reached this door (absent abstractly, or too far
            // behind in the previous room): do not warp it in behind
            // Samus. It stays abstract where it was (its hunt tile
            // tracks it there) and the hunter steps it through the door
            // graph, entering through the door when it actually arrives.
            s.hunting = 1;
            if (g_debug)
                std::fprintf(stderr, "[sax] too far behind at door (dist=%u); keeps hunting\n",
                             dx + 2 * dy);
        } else {
            const uint8_t door_type = r8(gLastDoorProperties) & 0x0Fu;
            plan = (door_type == 2u) ? kFollowOpen : kFollow;
            // Enter promptly instead of holding hidden in the doorway:
            // the gap still scales the wait, capped well under a second
            // of extra chase time on top of the door-open sequence.
            s.follow_wait = static_cast<uint16_t>(std::clamp<uint32_t>(gap, 12u, 45u));
            // Snapshot the door entry point stock computed for this
            // room (gSaXSpawnPosition, half a block back from Samus's
            // entry): while waiting, the SA-X is parked there instead
            // of wherever it was in the previous room (after an
            // elevator ride that is the pad, which can be inside this
            // room's geometry and makes it surface through the ground).
            s.spawn_x = r16(gSaXSpawnPosition);
            s.spawn_y = r16(gSaXSpawnPosition + 2);
            s.entry_x = r16(kSamusX);
            s.entry_y = r16(kSamusY);
            s.entry_fix = 1;
            if (g_debug)
                std::fprintf(stderr, "[sax] door follow plan=%u entry=(%u,%u) spawn=(%u,%u)\n",
                             plan, s.entry_x, s.entry_y, s.spawn_x, s.spawn_y);
        }
    } else if (s.mode == kLingering) {
        if (s.area == area && s.room == room && !escape && !room_blocks_wandering()) plan = kWander;
    } else if (g_roaming && s.timer == 0 && !escape && !room_blocks_wandering() &&
               (g_debug || (s.hunting && s.hunt_area == area &&
                            room_rect().contains(s.hunt_x, s.hunt_y)))) {
        plan = kWander;
    }

    const bool is_follow_plan = (plan == kFollow || plan == kFollowOpen || plan == kFollowElevator);
    if (plan != kNoSpawn && !is_follow_plan) {
        // Wander encounters come through a door instead of materialising
        // at a random floor spot: from the connecting door of its
        // previous abstract room, else its nearest door, else (cross-area)
        // the elevator pad. Reloads in place put it back where it was.
        bool placed = false;
        if (plan == kWanderQuiet && was_present && s.sax_x) {
            s.spawn_x = s.sax_x;
            s.spawn_y = s.sax_y;
            placed = true;
        } else {
            if (s.hunt_area == area) {
                int prev_rooms[4];
                const int pn = sax_rooms_of_tile(area, s.prev_hunt_x, s.prev_hunt_y,
                                                 prev_rooms, 4);
                for (int i = 0; i < pn && !placed; ++i) {
                    if (prev_rooms[i] == room) continue;
                    for (const auto& e : area_graph(area).edges) {
                        if (e.tax0 == 255) continue;
                        if (e.area_a == area && e.room_a == prev_rooms[i] &&
                            e.area_b == area && e.room_b == room) {
                            s.spawn_x = e.entry_bx;
                            s.spawn_y = e.entry_by;
                            placed = true;
                            break;
                        }
                        if (e.area_b == area && e.room_b == prev_rooms[i] &&
                            e.area_a == area && e.room_a == room) {
                            s.spawn_x = e.entry_ax;
                            s.spawn_y = e.entry_ay;
                            placed = true;
                            break;
                        }
                    }
                }
            }
            // Arriving by elevator: it rides the elevator in (as when it
            // follows Samus down a shaft) instead of appearing on the pad.
            auto by_elevator = [&]() {
                uint16_t ex = r16(kSamusX), ey = r16(kSamusY);
                uint8_t pdir = 0;
                if (!find_elevator_pad(&ex, &ey, &pdir)) return false;
                s.spawn_x = ex;
                s.spawn_y = ey;
                s.elev_dir = pdir ? pdir : 2;
                s.follow_wait = 30;
                plan = kFollowElevator;
                return true;
            };
            if (!placed && s.hunt_area != area) placed = by_elevator();
            if (!placed) {
                // Nearest door to where it is on the map (minimap tiles are
                // 15 x 10 blocks; rooms have a 2-block border).
                const Rect here = room_rect();
                const int hx = (s.hunt_x - here.x) * 15 * 64 + 2 * 64;
                const int hy = (s.hunt_y - here.y) * 10 * 64 + 2 * 64;
                int best_d = 1 << 30;
                for (const auto& e : area_graph(area).edges) {
                    if (e.tax0 == 255) continue;
                    uint16_t ex = 0, ey = 0;
                    if (e.area_a == area && e.room_a == room) {
                        ex = e.entry_ax;
                        ey = e.entry_ay;
                    } else if (e.area_b == area && e.room_b == room) {
                        ex = e.entry_bx;
                        ey = e.entry_by;
                    } else {
                        continue;
                    }
                    const int d = std::abs(static_cast<int>(ex) - hx) +
                                  std::abs(static_cast<int>(ey) - hy);
                    if (d < best_d) {
                        best_d = d;
                        s.spawn_x = ex;
                        s.spawn_y = ey;
                        placed = true;
                    }
                }
            }
            if (!placed) placed = by_elevator();
        }
        // Only ever through a door or an elevator: never materialising at a
        // random spot in the room, which could clip it into the walls.
        if (!placed) plan = kNoSpawn;
    }
    bool kill = false;
    if (plan != kNoSpawn && (!make_room_for_sax(&kill) || !spawn_sprite())) {
        if (g_debug) std::fprintf(stderr, "[sax] no room for it here\n");
        if (is_follow_plan) lose(s);
        plan = kNoSpawn;
    }

    if (plan != kNoSpawn) {
        s.present = 1;
        s.spawn = plan;
        s.kill = kill ? 1 : 0;
        s.area = area;
        s.room = room;
        if (is_follow_plan || plan == kWanderQuiet) {
            s.last_seen_x = r16(kSamusX);
            s.last_seen_y = r16(kSamusY);
        } else {
            // Fresh wander encounter: it has not seen Samus yet.
            s.last_seen_x = s.last_seen_y = 0;
        }
        s.nav_land_x = 0;
        s.nav_land_y = 0;
        s.nav_climbing = 0;
        s.turn_cooldown = 0;
        s.shoot_cooldown = 0;
        s.lost_sight_timer = 0;
        s.stuck_timer = 0;
        s.last_dist = 0xFFFF;
        s.boost_run = s.boost_speed = s.boost_frames = s.boost_tail = s.boost_decided = 0;
        if (s.spark_phase == kSparkWindup || s.spark_phase == kSparkFlying) stop_spark_sound();
        s.spark_phase = s.spark_dir = s.spark_timer = s.spark_store = 0;
        if (is_follow_plan) {
            s.mode = kChasing;
            s.waiting = 1;
        } else {
            s.waiting = 0;
            if (s.mode != kLingering || plan == kWander) s.timer = kLinger;
            s.mode = kLingering;
        }
    } else {
        s.waiting = 0;
        if (s.music) {
            // It is not here: fade back to this room's own music.
            queue_fade_to_track(30, r16(kRoomMusicTrack), 0);
            s.music = 0;
        }
    }
    if (g_debug)
        std::fprintf(stderr, "[sax] room %u-%u plan=%u mode=%u timer=%u wait=%u ahead=%u kill=%u\n",
                     area, room, plan, s.mode, static_cast<unsigned>(s.timer), s.follow_wait,
                     s.rooms_ahead, s.kill);
    s.prev_area = area;
    s.prev_room = room;
    save(s);
    return 0;
}

// True 2D raycast vision, close proximity awareness, sound detection, and clean
// firing-lane aim selection for the roaming SA-X only. Scripted SA-X encounters
// have roomSlot != kMarker and fall straight through to stock code.
int on_sax_vision(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    ClipMap m;
    if (!load_clip_map(m)) return 0;
    const uint16_t status = r16(gCurrentSprite + kStatus);
    const bool facing_right = (status & kStatusFacingRight) != 0;
    const bool alert = (status & kStatusDetected) != 0;
    const int sax_x = r16(gCurrentSprite + kX);
    const int sax_y = r16(gCurrentSprite + kY);
    const int samus_x = r16(kSamusX);
    const int samus_y = r16(kSamusY);
    const bool morphed = samus_is_morphed(r8(kSamusPose));

    const auto vis = mf_sax_ai::evaluate_vision(
        sax_x, sax_y, facing_right, alert, samus_x, samus_y, morphed,
        [&](int bx, int by) { return m.solid(bx, by); });

    // Hearing: weapon fire, speed booster, shinespark, or power bomb within
    // 14x12 blocks reveals Samus's location even through walls.
    const bool heard = (samus_is_loud() || r8(gCurrentPowerBomb) != 0) &&
                       std::abs(samus_x - sax_x) <= 14 * 64 &&
                       std::abs(samus_y - sax_y) <= 12 * 64;

    State s{};
    if (load(s)) {
        if (vis.visible || heard) {
            s.last_seen_x = static_cast<uint16_t>(samus_x);
            s.last_seen_y = static_cast<uint16_t>(samus_y);
            s.lost_sight_timer = 0;
        } else if (alert && s.lost_sight_timer < 6000) {
            ++s.lost_sight_timer;
        }
        save(s);
    }

    // Populate gSaXVision:
    // - While wandering (!alert), inYRange=1 on any visual contact so SA-X spots
    //   Samus across the full sight cone and begins chasing immediately.
    // - While chasing (alert), inYRange=1 only when a clean firing lane exists so
    //   SA-X keeps running/platforming instead of shooting into solid walls.
    w8(gSaXVision + 0x00, vis.aim);
    w8(gSaXVision + 0x01, vis.samus_on_right ? 1 : 0);
    w8(gSaXVision + 0x02, (alert ? vis.can_shoot : vis.visible) ? 1 : 0);
    w8(gSaXVision + 0x03, vis.samus_below ? 1 : 0);
    w8(gSaXVision + 0x04, vis.samus_on_right ? 1 : 0);
    w8(gSaXVision + 0x05, vis.far_x ? 1 : 0);

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// Replaces unk_15dd4 for our roaming SA-X only: shoots the Ice Beam when Samus
// is in a verified clear firing lane in front, and returns FALSE otherwise so
// stock code never hijacks turning and causes spinning underneath platforms.
int on_sax_chase_check(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    const uint16_t status = r16(gCurrentSprite + kStatus);
    const bool facing_right = (status & kStatusFacingRight) != 0;
    const bool in_lane = r8(gSaXVision + 0x02) != 0;
    const bool samus_on_right = r8(gSaXVision + 0x04) != 0;
    const int adx = std::abs(int(r16(kSamusX)) - int(r16(gCurrentSprite + kX)));
    const int ady = std::abs(int(r16(kSamusY)) - int(r16(gCurrentSprite + kY)));
    const bool samus_frozen = r8(kSamusPose) >= kSamusPoseFrozen &&
                              r8(kSamusPose) <= kSamusPoseFrozenMorphFalling;
    bool can_shoot_now = samus_frozen;
    if (!can_shoot_now) {
        State s{};
        // On a committed boost run it holds its fire and runs her down.
        can_shoot_now = !load(s) || (s.shoot_cooldown == 0 && !s.boost_run && !s.boost_speed);
    }

    // Still in a door tunnel it comes into the room first: stopping there to
    // fire left it standing in the doorway.
    if (in_door_tunnel(r16(gCurrentSprite + kX))) can_shoot_now = false;

    if (can_shoot_now && in_lane && samus_on_right == facing_right &&
        adx <= 8 * 64 + 32 && ady <= 6 * 64) {
        w8(gCurrentSprite + kPose, 0x29);  // SaXDelayBeforeShootingBeamInit
        w8(gCurrentSprite + kWork2, r8(gSaXVision + 0x00));
        cpu->R[0] = 1u;
    } else {
        cpu->R[0] = 0u;
    }
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// Replaces SaXArcCheckCollisionRunning (0x08019098) for our roaming SA-X only:
// eliminates stock's 1.875-block premature wall turnaround shimmy, premature
// ledge auto-jump, premature morph, and hardcoded room-43 hijack while letting
// stock handle slope alignment cleanly.
int on_sax_run_collision(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    ClipMap m;
    if (!load_clip_map(m)) return 0;

    const int sax_x = r16(gCurrentSprite + kX);
    const int sax_y = r16(gCurrentSprite + kY);
    const bool facing_right = (r16(gCurrentSprite + kStatus) & kStatusFacingRight) != 0;
    const int sax_bx = std::clamp(sax_x / 64, 0, m.w - 1);
    const int sax_by = std::clamp((sax_y - 1) / 64, 0, m.h - 1);

    // Let stock SpriteUtilAlignYPositionOnSlopeAtOrigin handle slopes natively.
    if (m.slope(sax_bx, sax_by + 1) || m.slope(sax_bx, sax_by)) return 0;

    w8(gCurrentSprite + kWork2, mf_sax_ai::kDiagNone);

    // Check floor under center or trailing quarter-block foot (matching stock).
    const int back_bx = std::clamp((sax_x + (facing_right ? -16 : 16)) / 64, 0, m.w - 1);
    if (!m.floor(sax_bx, sax_by + 1) && !m.floor(back_bx, sax_by + 1)) {
        // Stepped off a ledge: fall cleanly instead of auto-jumping into walls.
        w8(gCurrentSprite + kPose, kPoseFallingInit);
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    // Inside the outer room-edge doorway tunnel, ALWAYS let SA-X step cleanly
    // into the room (never turn back into the room border even if a hatch cap
    // closed behind Samus while SA-X was emerging).
    const bool emerging_into_room =
        (sax_bx <= 1 && facing_right) || (sax_bx >= m.w - 2 && !facing_right);
    if (emerging_into_room) {
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }

    // Only turn around on a solid wall directly touching SA-X's front body edge
    // (0.56 blocks ahead, NOT stock's 1.875-block probe) that BFS didn't climb.
    const int probe_x = sax_x + (facing_right ? 36 : -36);
    const int probe_bx = std::clamp(probe_x / 64, 0, m.w - 1);
    const int lo_by = std::clamp((sax_y - 16) / 64, 0, m.h - 1);
    const int hi_by = std::clamp((sax_y - 80) / 64, 0, m.h - 1);
    State s{};
    const bool have_state = load(s);
    // A boosting SA-X runs on into speed booster blocks: they break first.
    auto wall = [&](int row) {
        return m.solid(probe_bx, row) &&
               !(have_state && boosting(s) && m.speed_block(probe_bx, row));
    };
    if (wall(lo_by) || wall(hi_by)) {
        w8(gCurrentSprite + kPose, kPoseTurnChaseInit);
        if (have_state) {
            s.turn_cooldown = 32;
            save(s);
        }
    }

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// Replaces SaXArcDelayBeforeShootingBeamInit for our roaming SA-X so freezing
// Samus on EITHER side locks on with a real Super Missile (fixing stock SaXArc's
// hardcoded left-only beam loop).
int on_sax_frozen_aim(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    const bool on_right = r16(kSamusX) >= r16(gCurrentSprite + kX);
    uint16_t status = r16(gCurrentSprite + kStatus);
    if (on_right) status |= kStatusFacingRight;
    else status &= static_cast<uint16_t>(~kStatusFacingRight);
    w16(gCurrentSprite + kStatus, status);
    w16(gSaXData + 0x08, on_right ? kKeyRight : kKeyLeft);

    const uint8_t aim = r8(gCurrentSprite + kWork2);
    w8(gSaXData + 0x03, aim <= mf_sax_ai::kDiagDown ? aim : mf_sax_ai::kDiagNone);
    w8(gSaXData + 0x04, 1);  // missilesArmed = TRUE
    w8(gCurrentSprite + kPose, kPoseMissileDelay);
    w8(gCurrentSprite + kWork1, 22);  // crisp Super Missile lock-on telegraph
    sax_set_standing_or_shooting(kSaXPoseStanding);

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// Replaces SaXArcShootingBeamInit for our roaming SA-X: fires an authentic
// directional SA-X Super Missile (left OR right, horizontal or diagonal).
int on_sax_frozen_shoot(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    const uint16_t status = r16(gCurrentSprite + kStatus);
    const bool facing_right = (status & kStatusFacingRight) != 0;
    const uint8_t aim = r8(gCurrentSprite + kWork2);
    const uint16_t sx = r16(gCurrentSprite + kX);
    const uint16_t sy = r16(gCurrentSprite + kY);
    const uint8_t ram_slot = r8(gCurrentSprite + kRamSlot);

    const uint16_t mx = facing_right ? static_cast<uint16_t>(sx + 68)
                                     : static_cast<uint16_t>(sx - 68);
    uint16_t my = static_cast<uint16_t>(sy - 80);  // BLOCK + QUARTER
    if (aim == mf_sax_ai::kDiagUp) my = static_cast<uint16_t>(sy - 136);
    else if (aim == mf_sax_ai::kDiagDown) my = static_cast<uint16_t>(sy - 48);

    spawn_secondary_sprite(kSSpriteSaXSuperMissile,
                           aim <= mf_sax_ai::kDiagDown ? aim : mf_sax_ai::kDiagNone,
                           0, ram_slot, my, mx, facing_right ? kStatusXFlip : 0);

    w8(gCurrentSprite + kPose, kPoseMissileShoot);
    w8(gSaXData + 0x04, 1);  // missilesArmed = TRUE
    sax_set_standing_or_shooting(kSaXPoseShooting);

    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// --- Speed Booster ---------------------------------------------------------------
// Where the SA-X was on each of the last 64 frames (host side, for drawing the
// echoes only), like gPrevious64Positions for Samus.
struct EchoPos { uint16_t x, y; };
EchoPos g_echo_hist[64];
uint8_t g_echo_head = 0;   // next entry written
uint8_t g_echo_count = 0;
uint8_t g_echo_area = 0xFF, g_echo_room = 0xFF;

void record_echo_position(uint16_t x, uint16_t y) {
    const uint8_t area = r8(gCurrentArea), room = r8(gCurrentRoom);
    if (area != g_echo_area || room != g_echo_room) {
        g_echo_count = 0;
        g_echo_area = area;
        g_echo_room = room;
    }
    g_echo_hist[g_echo_head] = {x, y};
    g_echo_head = static_cast<uint8_t>((g_echo_head + 1) & 63);
    if (g_echo_count < 64) ++g_echo_count;
}

// `store`: the boost ended short of a wall (it turned, jumped or stopped), so
// it keeps a shinespark charge for a while, as Samus does when she crouches.
void end_boost(State& s, bool store = false) {
    if (boosting(s)) {
        s.boost_tail = kBoostEchoTail;
        if (store) s.spark_store = kSparkStoreFrames;
        // The rev-up sound is Samus's too: leave it alone while she boosts.
        if (g_boost_sounds && r8(kSamusSpeedboost) == 0)
            queue_call(kSoundStop, kSoundBoostRevUp);
    }
    s.boost_run = 0;
    s.boost_speed = 0;
    s.boost_frames = 0;
    s.boost_decided = 0;
}

// Clear blocks of floor straight ahead, up to 16: room to stand and run
// (speed booster blocks count, a boost breaks them).
int runway_blocks(const ClipMap& m, int x, int y, int dir) {
    const int by = (y - 1) / 64;
    int n = 0;
    for (int bx = x / 64 + dir; n < 16 && bx > 0 && bx < m.w - 1; bx += dir, ++n) {
        const bool body_clear = (m.passable(bx, by) || m.speed_block(bx, by)) &&
                                (m.passable(bx, by - 1) || m.speed_block(bx, by - 1));
        if (!body_clear || !m.floor(bx, by + 1)) break;
    }
    return n;
}

// One running frame of a chase. SaXArcRunning still moves the stock 12
// sub-pixels after this; the boost adds the rest, up to kBoostTopSpeed. Walls
// end the boost (as they end Samus's); speed booster blocks in the way, and
// under its feet, break first.
void boost_frame(State& s, const ClipMap& m, bool facing_right) {
    const int x = r16(gCurrentSprite + kX);
    const int y = r16(gCurrentSprite + kY);
    const int dir = facing_right ? 1 : -1;
    if (s.boost_speed == 0) {
        if (!s.boost_decided) {
            s.boost_decided = 1;
            const bool samus_ahead = (int(r16(kSamusX)) - x) * dir > 0;
            const bool commit = samus_ahead && runway_blocks(m, x, y, dir) >= kBoostRunway &&
                                (g_debug || next_random(s) % 3u != 0);
            s.boost_run = commit ? 1 : 0;
            if (commit && g_debug) std::fprintf(stderr, "[sax] boost run\n");
        }
        if (!s.boost_run) return;  // not this run
        if (++s.boost_run < kBoostChargeFrames) {
            // Charging: a wall ahead ends the run like any other.
            const int pbx = (x + dir * 48) / 64;
            if (m.solid(pbx, (y - 16) / 64) || m.solid(pbx, (y - 80) / 64)) end_boost(s);
            return;
        }
        s.boost_speed = kStockRunSpeed;
        w8(gCurrentSprite + kWork3, 63);  // the stock part at its top speed
    }
    const bool was_boosting = boosting(s);
    if (s.boost_speed < kBoostTopSpeed) ++s.boost_speed;
    const bool now_boosting = boosting(s);

    const int bx = std::clamp(x / 64, 0, m.w - 1);
    const int by = std::clamp((y - 1) / 64, 0, m.h - 1);
    int extra = s.boost_speed - kStockRunSpeed;
    // SpriteUtilMoveXPosForwardOnSlopeDirection slows the stock part on slopes.
    if (m.slope(bx, by + 1) || m.slope(bx, by)) extra = extra * 3 / 4;

    // Look over the whole of this frame's movement, from the body's front
    // edge (where the running collision looks) to where it will be.
    const int reach = 36 + kStockRunSpeed + extra;
    const int rows[2] = {std::clamp((y - 16) / 64, 0, m.h - 1),
                         std::clamp((y - 80) / 64, 0, m.h - 1)};
    bool blocks_ahead = false;
    for (int d = 36;; d = std::min(d + 16, reach)) {
        const int px = x + dir * d;
        const int pbx = px / 64;
        for (int row : rows) {
            if (now_boosting && m.speed_block(pbx, row)) {
                blocks_ahead = true;
                if (g_boost_blocks)
                    queue_call(kBlockApplySpeedBoosterDamage, static_cast<uint32_t>(px),
                               static_cast<uint32_t>(row * 64 + 32), kSdaSpeedBooster);
            } else if (m.solid(pbx, row)) {
                end_boost(s);
                return;
            }
        }
        if (d >= reach) break;
    }
    if (now_boosting && g_boost_blocks) {
        // Like Samus running on the ground: the blocks under both feet.
        for (int fx : {x - 24, x + 24}) {
            if (m.speed_block(fx / 64, std::clamp(y / 64, 0, m.h - 1)))
                queue_call(kBlockApplySpeedBoosterDamage, static_cast<uint32_t>(fx),
                           static_cast<uint32_t>(y + 1), kSdaSpeedBoosterOnGround);
        }
    }
    // Blocks in the way break before the next frame's movement; wait for them.
    if (!blocks_ahead && extra > 0)
        w16(gCurrentSprite + kX, static_cast<uint16_t>(x + dir * extra));

    if (now_boosting) {
        if (!was_boosting) {
            s.boost_frames = 0;
            if (g_boost_sounds) queue_call(kSoundPlay, kSoundBoostRevUp);
            if (g_debug) std::fprintf(stderr, "[sax] speed booster on\n");
        } else if (++s.boost_frames >= 60) {
            s.boost_frames = 43;
            if (g_boost_sounds) queue_call(kSoundPlay, kSoundBoostLoop);
        }
    }
}

// --- Shinespark ---------------------------------------------------------------------
// The body's top, relative to its feet (sub-pixels, negative).
int sax_head() {
    const int top = static_cast<int16_t>(r16(gCurrentSprite + kHitboxTop));
    return top < -32 ? top : -112;
}

// What stops a shinespark: solid clipdata and slopes. Pass-through platforms
// let it by, and speed booster blocks break.
bool spark_wall(const ClipMap& m, int px, int py) {
    if (px < 0 || py < 0) return true;
    const int bx = px / 64, by = py / 64;
    if (m.speed_block(bx, by)) return false;
    return m.solid(bx, by) || m.slope(bx, by);
}

// Where the body leads when it moves by (vx, vy) (vy < 0 is up): its head
// going up, its front going sideways.
struct Probe { int x, y; };
int spark_probes(int x, int y, int head, int vx, int vy, Probe* out) {
    int n = 0;
    if (vy < 0) {
        out[n++] = {x - 20, y + head};
        out[n++] = {x + 20, y + head};
    }
    if (vx != 0) {
        const int fx = x + (vx > 0 ? 36 : -36);
        out[n++] = {fx, y - 16};
        out[n++] = {fx, y - 80};
        out[n++] = {fx, y + head + 8};
    }
    return n;
}

void spark_velocity(uint8_t dir, bool facing_right, int* vx, int* vy) {
    const int sign = facing_right ? 1 : -1;
    switch (dir) {
    case kSparkUp: *vx = 0; *vy = -kSparkSpeed; break;
    case kSparkSide: *vx = sign * kSparkSpeed; *vy = 0; break;
    default: *vx = sign * kSparkDiagX; *vy = -kSparkDiagY; break;
    }
}

// Whether Samus is on one of its spark lines from (x, y) with a clear flight
// to her: straight above, up and ahead on its diagonal, or ahead on its level
// across a gap it could not run over.
bool spark_line(const ClipMap& m, int x, int y, int samus_x, int samus_y, bool facing_right,
                uint8_t* out) {
    const int head = sax_head();
    const int sign = facing_right ? 1 : -1;
    const int ahead = (samus_x - x) * sign;
    const int above = y - samus_y;
    auto clear = [&](uint8_t dir, int frames) {
        int vx = 0, vy = 0;
        spark_velocity(dir, facing_right, &vx, &vy);
        Probe p[5];
        int cx = x, cy = y;
        for (int f = 0; f < frames; ++f) {
            cx += vx;
            cy += vy;
            const int n = spark_probes(cx, cy, head, vx, vy, p);
            for (int i = 0; i < n; ++i)
                if (spark_wall(m, p[i].x, p[i].y)) return false;
        }
        return true;
    };
    if (std::abs(samus_x - x) <= 48 && above >= 160 && above <= 12 * 64 &&
        clear(kSparkUp, (above - 32) / kSparkSpeed)) {
        *out = kSparkUp;
        return true;
    }
    if (ahead >= 96 && ahead <= 14 * 64 && above >= 96 &&
        std::abs(ahead * kSparkDiagY / kSparkDiagX - above) <= 80 &&
        clear(kSparkDiag, ahead / kSparkDiagX)) {
        *out = kSparkDiag;
        return true;
    }
    if (std::abs(above) <= 48 && ahead >= 4 * 64 && ahead <= 14 * 64) {
        const int floor_row = (y - 1) / 64 + 1;
        bool gap = false;
        for (int px = x + sign * 64; (px - x) * sign < ahead - 32 && !gap; px += sign * 32)
            gap = !m.floor(px / 64, floor_row) && !m.floor(px / 64, floor_row + 1);
        if (gap && clear(kSparkSide, ahead / kSparkSpeed)) {
            *out = kSparkSide;
            return true;
        }
    }
    return false;
}

void start_spark(State& s, uint8_t dir) {
    end_boost(s);
    s.spark_phase = kSparkWindup;
    s.spark_dir = dir;
    s.spark_timer = 0;
    s.spark_store = 0;
    if (g_boost_sounds) queue_call(kSoundPlay, kSoundSparkWindup);
    if (g_debug) {
        static const char* const kDirs[3] = {"up", "sideways", "diagonally"};
        std::fprintf(stderr, "[sax] shinespark %s\n", kDirs[dir % 3]);
    }
}

void stop_spark(State& s) {
    if (s.spark_phase == kSparkWindup || s.spark_phase == kSparkFlying) stop_spark_sound();
    s.spark_phase = kSparkNone;
    s.spark_timer = 0;
    s.boost_tail = kBoostEchoTail;
}

// One frame of a shinespark. The game's SA-X holds still in a passive pose
// (SaXArcWaitingInDoor, its event check answered no) standing, as for the
// elevator ride, and we move it; the skin layer draws Samus's spark frames.
void spark_frame(State& s, const ClipMap& m, bool facing_right) {
    w8(gCurrentSprite + kPose, kPoseWaitingInDoor);
    w8(gSaXData + 0x02, 0);  // turning flag
    w8(gSaXData + 0x01, kSaXPoseStanding);
    w8(gSaXData + 0x12, 0);  // animationDurationCounter
    w8(gSaXData + 0x13, 0);  // currentAnimationFrame
    w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
    if (s.spark_timer < 255) ++s.spark_timer;
    switch (s.spark_phase) {
    case kSparkWindup:
        if (s.spark_timer >= kSparkWindupFrames) {
            s.spark_phase = kSparkFlying;
            s.spark_timer = 0;
        }
        return;
    case kSparkFlying: {
        int vx = 0, vy = 0;
        spark_velocity(s.spark_dir, facing_right, &vx, &vy);
        const int x = r16(gCurrentSprite + kX), y = r16(gCurrentSprite + kY);
        const int head = sax_head();
        Probe p[5];
        const int n = spark_probes(x + vx, y + vy, head, vx, vy, p);
        const int head_probes = vy < 0 ? 2 : 0;  // spark_probes lists the head first
        bool hit_head = false, hit_front = false;
        for (int i = 0; i < n; ++i) {
            if (m.speed_block(p[i].x / 64, p[i].y / 64)) {
                if (g_boost_blocks)
                    queue_call(kBlockApplySpeedBoosterDamage, static_cast<uint32_t>(p[i].x),
                               static_cast<uint32_t>(p[i].y), kSdaSpeedBooster);
            } else if (spark_wall(m, p[i].x, p[i].y)) {
                (i < head_probes ? hit_head : hit_front) = true;
            }
        }
        if (!hit_head && !hit_front && s.spark_timer <= kSparkMaxFrames) {
            w16(gCurrentSprite + kX, static_cast<uint16_t>(x + vx));
            w16(gCurrentSprite + kY, static_cast<uint16_t>(y + vy));
            return;
        }
        // Stopped: flush against what it hit, like Samus's velocity dropping
        // to 0 at the wall, when only one way was blocked.
        if (hit_head && !hit_front) {
            const int bottom = (y + head + vy) / 64 * 64 + 64;  // the ceiling's underside
            if (y + head > bottom) w16(gCurrentSprite + kY, static_cast<uint16_t>(bottom - head));
        } else if (hit_front && !hit_head && vy == 0) {
            const int front = x + (vx > 0 ? 36 : -36);
            const int edge = vx > 0 ? (front + vx) / 64 * 64 - 1 : (front + vx) / 64 * 64 + 64;
            if ((edge - front) * vx > 0) w16(gCurrentSprite + kX, static_cast<uint16_t>(x + edge - front));
        }
        s.spark_phase = kSparkAfter;
        s.spark_timer = 0;
        if (g_spark_shake)
            queue_call(s.spark_dir == kSparkUp ? kScreenShakeStartVertical : kScreenShakeStartHorizontal,
                       30, 1);
        stop_spark_sound();
        if (g_boost_sounds) queue_call(kSoundPlay, kSoundSparkCrash);
        if (g_debug) std::fprintf(stderr, "[sax] shinespark stopped\n");
        return;
    }
    case kSparkAfter:
        if (s.spark_timer >= kSparkAfterFrames) {
            stop_spark(s);
            w8(gCurrentSprite + kPose, kPoseFallingInit);
        }
        return;
    default:
        return;
    }
}

int on_sax_ai(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    State s{};
    if (!load(s)) return 0;
    uint8_t pose = r8(gCurrentSprite + kPose);
    uint16_t status = r16(gCurrentSprite + kStatus);

    if (s.kill) {
        kill_conflicting_sprites();
        s.kill = 0;
    }
    record_echo_position(r16(gCurrentSprite + kX), r16(gCurrentSprite + kY));
    if (s.boost_tail && !boosting(s)) --s.boost_tail;
    if (s.fight != kFightNone && (s.boost_run || s.boost_speed || s.boost_decided)) end_boost(s);
    if (s.fight != kFightNone && (s.spark_phase || s.spark_store)) {
        if (s.spark_phase) stop_spark(s);
        s.spark_store = 0;
    }
    if (s.spark_store && !s.spark_phase) --s.spark_store;
    bool boost_ran = false;
    bool sparking = false;
    if (fight_frame(s, cpu, pose, status)) return 1;
    if (s.pb_cooldown) --s.pb_cooldown;
    if (s.turn_cooldown) --s.turn_cooldown;
    if (s.shoot_cooldown) --s.shoot_cooldown;

    // SaXArcInit parked it hidden in the entry door; drop it in at its spot.
    // A door entry point lies behind the hatch: face into the room and open
    // it first, and wait hidden until it is open (or while the room keeps
    // it locked).
    bool held_at_door = false;
    if ((s.spawn == kWander || s.spawn == kWanderQuiet || s.spawn == kEnterDoor) &&
        pose == kPoseWaitingInDoor) {
        // A hunting SA-X stepping in through a door on its own takes the
        // walk-in branch (not engaged), so it must not be marked detected:
        // it starts unalerted and only aggros when its vision sees Samus.
        if (s.spawn == kEnterDoor) {
            s.spawn_x = s.entry_x;
            s.spawn_y = s.entry_y;
        }
        bool face_r = (status & kStatusFacingRight) != 0;
        if (in_door_tunnel(s.spawn_x)) {
            face_r = into_room_facing(s.spawn_x);
            held_at_door = open_entry_hatch(s.spawn_x, s.spawn_y, face_r) != EntryHatch::kClear;
        } else {
            // A shaft opening at the room's top or bottom: appear in the
            // open over a floor, not in the opening or the ground.
            settle_spot(&s.spawn_x, &s.spawn_y);
        }
        if (!held_at_door) {
            if (face_r) status |= kStatusFacingRight;
            else status &= static_cast<uint16_t>(~kStatusFacingRight);
            w16(gSaXData + 0x08, face_r ? kKeyRight : kKeyLeft);
            w16(gCurrentSprite + kY, s.spawn_y);
            w16(gCurrentSprite + kX, s.spawn_x);
            status &= static_cast<uint16_t>(~kStatusHidden);
            w16(gCurrentSprite + kStatus, status);
            w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
            w8(gCurrentSprite + kPose, kPoseFallingInit);
            pose = kPoseFallingInit;
            if (s.spawn == kWander) {
                queue_fade_to_track(10, kMusicSaXAppearance, 8);
                s.music = 1;
            }
            s.spawn = kNoSpawn;
        }
    }

    s.waiting = held_at_door ? 1 : 0;
    const bool unalerted_elevator = s.spawn == kFollowElevator &&
                                    pose == kPoseWaitingInDoor && s.mode != kChasing;
    if (s.spawn == kFollowElevator &&
        (pose == kPoseWaitingInDoorChase || unalerted_elevator)) {
        // Wait hidden inside the elevator shaft until Samus steps off the pad
        // and the travel countdown elapses, then ride the elevator smoothly in.
        const bool samus_riding = r8(kSamusPose) == kSamusPoseUsingElevator;
        if (s.follow_wait > 1) --s.follow_wait;
        w8(gCurrentSprite + kWork1, 2);
        const int room_h_sub = std::max<int>(10, r16(gClipHeight)) * 64;
        // Wait inside the open shaft space on the pad's side of the
        // floor (below it when arriving up, above it when arriving
        // down), never inside solid geometry.
        int start_y;
        {
            ClipMap m;
            if (load_clip_map(m)) {
                const int col = std::clamp<int>(s.spawn_x / 64, 0, m.w - 1);
                int row = std::clamp<int>(static_cast<int>(s.spawn_y) / 64, 0, m.h - 1);
                int steps = 0;
                if (s.elev_dir == 1) {
                    while (steps < 4 && row + 1 < m.h && !m.solid(col, row + 1)) {
                        ++row;
                        ++steps;
                    }
                    start_y = std::min<int>(room_h_sub - 64, row * 64);
                } else {
                    while (steps < 4 && row - 1 >= 0 && !m.solid(col, row - 1)) {
                        --row;
                        ++steps;
                    }
                    start_y = std::max<int>(2 * 64, row * 64);
                }
            } else {
                start_y = (s.elev_dir == 1)
                    ? std::min<int>(room_h_sub - 64, int(s.spawn_y) + 4 * 64)
                    : std::max<int>(2 * 64, int(s.spawn_y) - 4 * 64);
            }
        }
        w16(gCurrentSprite + kX, s.spawn_x);
        w16(gCurrentSprite + kY, static_cast<uint16_t>(start_y));
        if (s.follow_wait <= 1 && !samus_riding) {
            s.follow_wait = 0;
            s.spawn = kElevatorRide;
            const bool face_r = r16(kSamusX) >= s.spawn_x;
            status &= static_cast<uint16_t>(~kStatusHidden);
            if (!unalerted_elevator) status |= kStatusDetected;
            if (face_r) status |= kStatusFacingRight;
            else status &= static_cast<uint16_t>(~kStatusFacingRight);
            w16(gCurrentSprite + kStatus, status);
            w16(gSaXData + 0x08, face_r ? kKeyRight : kKeyLeft);
            w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
            w8(gCurrentSprite + kPose, kPoseWaitingInDoor);
            pose = kPoseWaitingInDoor;
            sax_set_standing_or_shooting(kSaXPoseStanding);
            queue_fade_to_track(10, kMusicSaXAppearance, 8);
            s.music = 1;
        } else {
            s.waiting = 1;
        }
    } else if (s.spawn == kElevatorRide) {
        // Smoothly glide SA-X onto the elevator pad at authentic elevator speed
        // (4 sub-px/frame = 1 px/frame), then break directly into pursuit.
        constexpr int kElevSpeed = 4;
        int cur_y = r16(gCurrentSprite + kY);
        const int dst_y = s.spawn_y;
        if (std::abs(cur_y - dst_y) <= kElevSpeed) {
            w16(gCurrentSprite + kX, s.spawn_x);
            w16(gCurrentSprite + kY, s.spawn_y);
            const bool face_r = r16(kSamusX) >= s.spawn_x;
            if (face_r) status |= kStatusFacingRight;
            else status &= static_cast<uint16_t>(~kStatusFacingRight);
            status &= static_cast<uint16_t>(~kStatusHidden);
            // An unalerted elevator entry (it came here on its own, not
            // chasing) lands without the detected flag: vision decides.
            const bool unalerted = s.mode != kChasing;
            if (!unalerted) status |= kStatusDetected;
            w16(gCurrentSprite + kStatus, status);
            w16(gSaXData + 0x08, face_r ? kKeyRight : kKeyLeft);
            w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
            w8(gCurrentSprite + kPose, unalerted ? kPoseFallingInit : kPoseRunningInit);
            pose = unalerted ? kPoseFallingInit : kPoseRunningInit;
            s.spawn = kNoSpawn;
        } else {
            cur_y += (cur_y < dst_y) ? kElevSpeed : -kElevSpeed;
            w16(gCurrentSprite + kX, s.spawn_x);
            w16(gCurrentSprite + kY, static_cast<uint16_t>(cur_y));
            w8(gCurrentSprite + kPose, kPoseWaitingInDoor);
            pose = kPoseWaitingInDoor;
            // Hold the body pose still: the skin layer draws the
            // front-facing ride art over this pose's OAM anchor, and a
            // turning cycle would shift that anchor frame to frame.
            w8(gSaXData + 0x02, 0);  // turning flag, without the key toggle
            w8(gSaXData + 0x01, kSaXPoseStanding);
            w8(gSaXData + 0x12, 0);  // animationDurationCounter
            w8(gSaXData + 0x13, 0);  // currentAnimationFrame
            s.waiting = 1;
        }
    } else if (s.spawn == kEnterDoor && pose == kPoseWaitingInDoorChase) {
        // Just stepped through the door into Samus's room on its own
        // (dynamic entry). The entry point is in the door tunnel behind
        // the hatch, so run the stock door sequence now instead of
        // dropping it in there: still hidden, it shoots the hatch open
        // this frame (work1 = 1), then runs in (SaXArcOpeningDoorDuringChase).
        // Unhiding it in place left it standing in the closed doorway,
        // firing at Samus through the hatch.
        // A shaft opening at the room's top or bottom has no hatch: it
        // comes out in the open next to it, as a door follow there does.
        uint16_t ex = s.entry_x, ey = s.entry_y;
        if (!in_door_tunnel(ex)) {
            settle_spot(&ex, &ey);
            w16(gCurrentSprite + kX, ex);
            w16(gCurrentSprite + kY, ey);
            const bool face_r = r16(kSamusX) >= ex;
            status &= static_cast<uint16_t>(~kStatusHidden);
            status |= kStatusDetected;
            if (face_r) status |= kStatusFacingRight;
            else status &= static_cast<uint16_t>(~kStatusFacingRight);
            w16(gCurrentSprite + kStatus, status);
            w16(gSaXData + 0x08, face_r ? kKeyRight : kKeyLeft);
            w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
            w8(gCurrentSprite + kPose, kPoseFallingInit);
            pose = kPoseFallingInit;
            s.spawn = kNoSpawn;
            s.entry_fix = 0;
            s.waiting = 0;
        } else {
        w16(gCurrentSprite + kX, s.entry_x);
        w16(gCurrentSprite + kY, s.entry_y);
        const bool face_r = into_room_facing(s.entry_x);
        status |= kStatusHidden;
        if (face_r) status |= kStatusFacingRight;
        else status &= static_cast<uint16_t>(~kStatusFacingRight);
        w16(gCurrentSprite + kStatus, status);
        w16(gSaXData + 0x08, face_r ? kKeyRight : kKeyLeft);
        w8(gCurrentSprite + kWork1, 1);
        s.spawn = kNoSpawn;
        s.entry_fix = 0;
        s.waiting = 1;
        }
    } else if (pose == kPoseWaitingInDoorChase) {
        // Hold it in the doorway until it has "caught up".
        if (s.entry_fix) {
            // Park at the door entry point snapshot at room load, not
            // wherever it was in the previous room (the pad after an
            // elevator ride, which can be inside this room's geometry).
            int dx = 0;
            if (s.spawn == kFollow)
                dx = (s.spawn_x < s.entry_x) ? -(64 + 8) : (64 + 8);
            w16(gCurrentSprite + kX, static_cast<uint16_t>(s.spawn_x + dx));
            w16(gCurrentSprite + kY, s.spawn_y);
        }
        if (s.follow_wait > 1) {
            --s.follow_wait;
            w8(gCurrentSprite + kWork1, 2);
            s.waiting = 1;
        } else if (s.spawn == kFollowOpen) {
            // Vertical / open passage: emerge without firing an Ice Beam at a
            // wall, in the open over a floor (Samus's entry point in a shaft
            // opening would drop it back out of the room).
            s.follow_wait = 0;
            uint16_t ox = r16(gCurrentSprite + kX), oy = r16(gCurrentSprite + kY);
            if (settle_spot(&ox, &oy)) {
                w16(gCurrentSprite + kX, ox);
                w16(gCurrentSprite + kY, oy);
            }
            status &= static_cast<uint16_t>(~kStatusHidden);
            status |= kStatusDetected;
            w16(gCurrentSprite + kStatus, status);
            w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
            w8(gCurrentSprite + kPose, kPoseFallingInit);
            pose = kPoseFallingInit;
            s.spawn = kNoSpawn;
            s.entry_fix = 0;
        } else {
            s.follow_wait = 0;
            w8(gCurrentSprite + kWork1, 1);
            s.waiting = 1;
            s.spawn = kNoSpawn;
            s.entry_fix = 0;
        }
    } else if (pose == kPoseOpeningDoorChase) {
        // Its Ice Beam went off at the hatch; make sure the hatch really
        // opens. Until it is fully open (or while the room holds it
        // locked), stay hidden in the tunnel.
        if (open_entry_hatch(r16(gCurrentSprite + kX), r16(gCurrentSprite + kY),
                             (status & kStatusFacingRight) != 0) != EntryHatch::kClear)
            w8(gCurrentSprite + kWork1, std::max<uint8_t>(r8(gCurrentSprite + kWork1), 2));
        s.follow_wait = r8(gCurrentSprite + kWork1);
        s.waiting = 1;
    }

    if (s.spark_phase != kSparkNone) {
        ClipMap sm;
        if (!s.waiting && load_clip_map(sm)) {
            spark_frame(s, sm, (status & kStatusFacingRight) != 0);
            pose = r8(gCurrentSprite + kPose);
            sparking = true;
        } else {
            stop_spark(s);
        }
    }

    const uint16_t sax_x = r16(gCurrentSprite + kX);
    const uint16_t sax_y = r16(gCurrentSprite + kY);
    const uint16_t samus_x = r16(kSamusX);
    const uint16_t samus_y = r16(kSamusY);
    bool facing_right = (status & kStatusFacingRight) != 0;

    // 1) Crisp patrol pauses (0.3s scan instead of 2s freeze at walls / sounds).
    if ((pose == kPoseStoppedAtPillar || pose == kPoseIdleAfterWeapon) &&
        r8(gCurrentSprite + kWork1) > 18) {
        w8(gCurrentSprite + kWork1, 18);
    }

    // 2) Aggressive sound reaction while wandering: loud movement (speed booster,
    //    shinespark), weapon fire, or power bombs within 14x12 blocks immediately
    //    alert SA-X and snap her into active pursuit toward the sound!
    if (pose == kPoseWalking && !(status & kStatusDetected) &&
        (samus_is_loud() || r8(gCurrentPowerBomb) != 0)) {
        const bool samus_on_right = samus_x >= sax_x;
        const bool in_earshot = std::abs(int(samus_x) - int(sax_x)) <= 14 * 64 &&
                                std::abs(int(samus_y) - int(sax_y)) <= 12 * 64;
        if (in_earshot) {
            status |= kStatusDetected;
            w16(gCurrentSprite + kStatus, status);
            s.last_seen_x = samus_x;
            s.last_seen_y = samus_y;
            s.lost_sight_timer = 0;
            if (samus_on_right != facing_right) {
                w8(gCurrentSprite + kPose, kPoseTurnChaseInit);
                pose = kPoseTurnChaseInit;
                s.turn_cooldown = 36;
            } else {
                w8(gCurrentSprite + kPose, kPoseRunningInit);
                pose = kPoseRunningInit;
            }
        }
    }

    // 3) Clean, snappy recovery after Ice Beam or Super Missile shot: resume
    //    BFS-guided pursuit immediately instead of stock's 1s stall or 0x39 shimmy.
    if ((pose == kPoseMissileShoot || pose == kPoseBeamShoot) &&
        r8(gSaXData + 0x01) == kSaXPoseStanding) {
        if (pose == kPoseBeamShoot) s.shoot_cooldown = 28;
        w8(gCurrentSprite + kPose, kPoseRunningInit);
        pose = kPoseRunningInit;
    } else if (pose == kPoseMissileIdle) {
        if (r8(gCurrentSprite + kWork1) > 16) w8(gCurrentSprite + kWork1, 16);
        if (r8(gCurrentSprite + kWork1) <= 1) {
            w8(gCurrentSprite + kPose, kPoseRunningInit);
            pose = kPoseRunningInit;
        }
    }

    // 4) In-room 2D platforming & pursuit brain during active chase.
    if (!s.waiting && !sparking && (status & kStatusDetected)) {
        ClipMap m;
        if (load_clip_map(m)) {
            m.open_speed_blocks = s.boost_run != 0;
            // Track Samus directly while recently seen/heard, or pursue her last
            // known position while searching (and re-acquire once reaching it).
            uint16_t tx = samus_x, ty = samus_y;
            if (s.lost_sight_timer >= 180 && s.last_seen_x && s.last_seen_y) {
                const int d_last = std::abs(int(s.last_seen_x) - int(sax_x)) +
                                   std::abs(int(s.last_seen_y) - int(sax_y));
                if (d_last > 2 * 64) {
                    tx = s.last_seen_x;
                    ty = s.last_seen_y;
                } else {
                    // Reached last known spot — sweep toward Samus's current zone.
                    s.last_seen_x = samus_x;
                    s.last_seen_y = samus_y;
                    s.lost_sight_timer = 0;
                }
            }

            // Track stuck/progress timer for anti-camp Power Bomb flush.
            const uint16_t cur_dist = static_cast<uint16_t>(std::min<int>(
                0xFFFF, std::abs(int(samus_x) - int(sax_x)) +
                        std::abs(int(samus_y) - int(sax_y))));
            if (cur_dist + 16 < s.last_dist) {
                s.last_dist = cur_dist;
                s.stuck_timer = 0;
            } else if (cur_dist > s.last_dist + 48) {
                // Samus moved farther away: re-anchor baseline so active pursuit
                // closing the new gap is recognized as progress.
                s.last_dist = cur_dist;
                if (s.stuck_timer > 30) s.stuck_timer -= 30;
            } else if (pose == kPoseRunning || pose == kPoseMidAir || pose == kPoseRolling) {
                if (s.stuck_timer < 600) ++s.stuck_timer;
            }

            // Shinespark at Samus when boosting (or holding a charge) and she
            // is on one of its spark lines, either way it faces.
            const bool samus_frozen_now = r8(kSamusPose) >= kSamusPoseFrozen &&
                                          r8(kSamusPose) <= kSamusPoseFrozenMorphFalling;
            if ((boosting(s) || s.spark_store) && s.lost_sight_timer < 60 && !samus_frozen_now &&
                (pose == kPoseRunning || pose == kPoseRunningInit || pose == kPoseMidAir ||
                 pose == kPoseFalling)) {
                uint8_t dir = 0;
                bool face = facing_right;
                bool found = spark_line(m, sax_x, sax_y, samus_x, samus_y, face, &dir);
                if (!found && spark_line(m, sax_x, sax_y, samus_x, samus_y, !face, &dir) &&
                    dir != kSparkUp) {
                    face = !face;
                    found = true;
                }
                if (found) {
                    if (face != facing_right) {
                        facing_right = face;
                        status ^= kStatusFacingRight;
                        w16(gCurrentSprite + kStatus, status);
                        w16(gSaXData + 0x08, face ? kKeyRight : kKeyLeft);
                    }
                    start_spark(s, dir);
                    spark_frame(s, m, facing_right);
                    pose = r8(gCurrentSprite + kPose);
                    sparking = true;
                }
            }

            // On landing from any jump or fall, transition directly to running
            // BEFORE BFS runs so BFS decides our next move on the same frame
            // (preventing SaXRunningInit's fallthrough into on_sax_run_collision
            // from turning away from a climbable ledge, and preventing stock's
            // blind turnaround shimmy).
            if ((pose == kPoseMidAir || pose == kPoseFalling) &&
                r8(gCurrentSprite + kWork0) != 0 &&
                r8(gSaXData + 0x01) == kSaXPoseStanding) {
                s.nav_climbing = 0;
                w8(gCurrentSprite + kPose, kPoseRunningInit);
                pose = kPoseRunningInit;
            }

            if (pose == kPoseRunning || pose == kPoseRunningInit) {
                // Fast-start sprint acceleration during active chase so SA-X
                // doesn't plod for 16 frames after every turn or landing.
                if (pose == kPoseRunning && r8(gCurrentSprite + kWork3) < 16u)
                    w8(gCurrentSprite + kWork3, 16u);

                const int sax_bx = std::clamp(int(sax_x) / 64, 0, m.w - 1);
                const int sax_qx = int(sax_x) >> 4;
                const int sax_by = std::clamp((int(sax_y) - 1) / 64, 0, m.h - 1);
                const int tgt_bx = std::clamp(int(tx) / 64, 0, m.w - 1);
                const int tgt_by = std::clamp((int(ty) - 1) / 64, 0, m.h - 1);
                const uint16_t fc = r16(gFrameCounter16);
                const uint8_t cur_area = r8(gCurrentArea), cur_room = r8(gCurrentRoom);

                // Inside a room-edge doorway tunnel (cols 0..1 on left, w-2..w-1
                // on right), always step cleanly into the room and never turn
                // back toward the room border.
                const bool in_left_door = (sax_bx <= 1);
                const bool in_right_door = (sax_bx >= m.w - 2);
                if (in_left_door || in_right_door) {
                    const bool facing_into_room = in_left_door ? facing_right : !facing_right;
                    if (!facing_into_room) {
                        w8(gCurrentSprite + kPose, kPoseTurnChaseInit);
                        pose = kPoseTurnChaseInit;
                        s.turn_cooldown = 36;
                        g_nav_cache.valid = false;
                    }
                    // Otherwise keep running straight out of the doorway.
                } else {
                const bool allow_turn = (s.turn_cooldown == 0);
                const bool cache_hit = allow_turn && g_nav_cache.valid &&
                                       g_nav_cache.clip_map == m.map &&
                                       g_nav_cache.area == cur_area && g_nav_cache.room == cur_room &&
                                       g_nav_cache.sax_qx == sax_qx && g_nav_cache.sax_by == sax_by &&
                                       g_nav_cache.tgt_bx == tgt_bx && g_nav_cache.tgt_by == tgt_by &&
                                       g_nav_cache.facing_right == facing_right &&
                                       static_cast<uint16_t>(fc - g_nav_cache.frame) < 4u;
                mf_sax_ai::NavDecision nav = cache_hit
                    ? g_nav_cache.decision
                    : mf_sax_ai::plan_room_navigation(m, sax_x, sax_y, facing_right, tx, ty, allow_turn);
                if (!cache_hit && allow_turn && nav.action != mf_sax_ai::NavAction::kTurnAround) {
                    g_nav_cache = {m.map, cur_area, cur_room, sax_qx, sax_by, tgt_bx, tgt_by,
                                   facing_right, fc, nav, true};
                }

                // On slopes, let stock slope alignment run except for turnarounds.
                const bool on_slope = m.slope(sax_bx, sax_by + 1) || m.slope(sax_bx, sax_by);
                const bool samus_frozen = r8(kSamusPose) >= kSamusPoseFrozen &&
                                          r8(kSamusPose) <= kSamusPoseFrozenMorphFalling;
                if (!samus_frozen) {
                    if (nav.action == mf_sax_ai::NavAction::kTurnAround) {
                        w8(gCurrentSprite + kPose, kPoseTurnChaseInit);
                        pose = kPoseTurnChaseInit;
                        s.turn_cooldown = 36;
                        g_nav_cache.valid = false;
                    } else if (!on_slope && nav.action == mf_sax_ai::NavAction::kMorph) {
                        w8(gCurrentSprite + kPose, kPoseMorphInit);
                        pose = kPoseMorphInit;
                    } else if (!on_slope && nav.action == mf_sax_ai::NavAction::kDropDown) {
                        const int dir = facing_right ? 1 : -1;
                        const int next_bx = std::clamp(sax_bx + dir, 0, m.w - 1);
                        if (m.passable(next_bx, sax_by) && !m.floor(next_bx, sax_by + 1)) {
                            const uint16_t drop_x = static_cast<uint16_t>(
                                next_bx * 64 + (facing_right ? 14 : 50));
                            w16(gCurrentSprite + kX, drop_x);
                            w8(gCurrentSprite + kPose, kPoseFallingInit);
                            pose = kPoseFallingInit;
                        }
                    } else if (!on_slope && (nav.action == mf_sax_ai::NavAction::kJump ||
                                             nav.action == mf_sax_ai::NavAction::kClimb)) {
                        const uint16_t land_x = (nav.land_bx >= 0)
                            ? static_cast<uint16_t>(nav.land_bx * 64 + 32) : tx;
                        const uint16_t land_y = (nav.land_by >= 0)
                            ? static_cast<uint16_t>(nav.land_by * 64 + 64) : ty;
                        s.nav_land_x = land_x;
                        s.nav_land_y = land_y;
                        const bool jumping_up = (int(land_y) + 32 < int(sax_y));
                        s.nav_climbing = (nav.action == mf_sax_ai::NavAction::kClimb)
                                             ? 5u
                                             : (jumping_up ? 2u : 0u);
                        const int hdist = std::abs(int(land_x) - int(sax_x));
                        if (jumping_up || hdist <= 40) {
                            // Start upward jumps with minimal horizontal speed so
                            // SaXMidAir does not lurch under an overhanging ledge
                            // before clearing its height.
                            w8(gCurrentSprite + kWork3, 0);
                        } else if (hdist <= 112) {
                            w8(gCurrentSprite + kWork3, std::max<uint8_t>(r8(gCurrentSprite + kWork3), 16u));
                        } else {
                            w8(gCurrentSprite + kWork3, std::max<uint8_t>(r8(gCurrentSprite + kWork3), 32u));
                        }
                        w8(gCurrentSprite + kWork2, nav.jump_arc);
                        w8(gCurrentSprite + kPose, kPoseMidAirInit);
                        pose = kPoseMidAirInit;
                    }
                }

                if (pose == kPoseRunning && !samus_frozen) {
                    boost_frame(s, m, facing_right);
                    boost_ran = true;
                }

                // Terrain-pressure Power Bomb: in the same room, chasing,
                // but unable to hit Samus — she is unreachable (nav graph),
                // has no firing lane, or progress has stalled. The blast
                // pressures her off advantageous terrain (ledges, tunnels,
                // behind cover) instead of letting her camp it safely.
                // Triggers after 0.25-0.75s of that state, cooldown 4s.
                const bool no_lane = r8(gSaXVision + 0x02) == 0;
                const bool pressured = s.stuck_timer >= 45 ||
                                       (!nav.reachable && s.stuck_timer >= 15) ||
                                       (no_lane && s.stuck_timer >= 30);
                const bool near_blocked =
                    pressured &&
                    std::abs(int(samus_x) - int(sax_x)) <= 10 * 64 &&
                    std::abs(int(samus_y) - int(sax_y)) <= 8 * 64 &&
                    s.pb_cooldown == 0 && r8(gCurrentPowerBomb) == 0;
                if (near_blocked) {
                    if (spawn_secondary_sprite(kSSpriteSaXPowerBomb, 0, 0,
                                               r8(gCurrentSprite + kRamSlot),
                                               sax_y, sax_x, 0)) {
                        s.pb_cooldown = 4 * 60;
                        s.stuck_timer = 0;
                        if (g_debug) std::fprintf(stderr, "[sax] anti-camp Power Bomb flush!\n");
                    }
                }
                }  // !in_door
            } else if (pose == kPoseMidAir && r8(gCurrentSprite + kWork0) == 0) {
                static constexpr int kRunSpeed[8] = {4, 6, 8, 8, 8, 10, 10, 12};
                const int lx = s.nav_land_x ? int(s.nav_land_x) : int(tx);
                const int ly = s.nav_land_y ? int(s.nav_land_y) : int(ty);
                const uint8_t w2 = r8(gCurrentSprite + kWork2);
                const uint8_t w3 = r8(gCurrentSprite + kWork3);
                const uint8_t w4 = r8(gCurrentSprite + kWork4);
                const int dir = facing_right ? 1 : -1;
                const int step_x = kRunSpeed[std::min<int>(7, w3 / 8)];

                // Space-Jump vertical climbing boost: if approaching apex while
                // still below our target ledge and overhead is clear, re-trigger
                // the upward somersault arc instead of falling short.
                const bool near_apex = (w2 == 3 && w4 >= 32) || (w2 == 2 && w4 >= 18) ||
                                       (w2 == 1 && w4 >= 10);
                if (s.nav_climbing > 0 && int(sax_y) > ly + 4 && near_apex) {
                    const int head_bx = std::clamp(int(sax_x) / 64, 0, m.w - 1);
                    const int head_by = std::clamp((int(sax_y) - 104) / 64, 0, m.h - 1);
                    if (!m.solid(head_bx, head_by)) {
                        w8(gCurrentSprite + kWork2, 3);
                        w8(gCurrentSprite + kWork4, 8);
                        --s.nav_climbing;
                    } else {
                        s.nav_climbing = 0;
                    }
                }

                // Overhang-safe vertical-first steering:
                // While still below target ledge top surface (sax_y > ly), check
                // if SaXMidAir's upcoming horizontal drift would carry SA-X's
                // head or feet into a solid overhang/platform. If so, hold her
                // in the clear vertical shaft column until her feet clear the
                // ledge top, then boost horizontally onto the platform!
                bool overhang_ahead = false;
                bool under_overhang_now = false;
                if (int(sax_y) > ly) {
                    const int cur_bx = std::clamp(int(sax_x) / 64, 0, m.w - 1);
                    const int next_x = int(sax_x) + dir * step_x;
                    const int next_bx = std::clamp(next_x / 64, 0, m.w - 1);
                    const int front_bx = std::clamp((next_x + dir * 28) / 64, 0, m.w - 1);
                    const int head_by = std::clamp((int(sax_y) - 96) / 64, 0, m.h - 1);
                    const int check_hi = std::min(head_by, std::clamp(ly / 64, 0, m.h - 1));
                    const int check_lo = std::clamp((int(sax_y) - 16) / 64, 0, m.h - 1);
                    if (m.solid(cur_bx, head_by)) under_overhang_now = true;
                    for (int by = check_lo; by >= check_hi; --by) {
                        if (m.solid(next_bx, by) || m.solid(front_bx, by)) {
                            overhang_ahead = true;
                            break;
                        }
                    }
                }

                const int dx = lx - int(sax_x);
                int nudge = 0;
                if (overhang_ahead || under_overhang_now) {
                    // Cancel SaXMidAir's forward drift (set work3=0 -> 4 sub-px
                    // and pre-shift -4, or -8 if already clipping the lip) so
                    // she rises cleanly up the open shaft without bonking.
                    w8(gCurrentSprite + kWork3, 0);
                    nudge = under_overhang_now ? (-dir * 8) : (-dir * 4);
                } else if (int(sax_y) <= ly) {
                    // Feet have cleared target platform height: accelerate
                    // horizontally onto the ledge and settle squarely on lx.
                    const bool toward_lx = (facing_right && dx > 16) || (!facing_right && dx < -16);
                    const bool overshot = (facing_right && dx < -16) || (!facing_right && dx > 16);
                    if (toward_lx) {
                        if (w3 < 24u) w8(gCurrentSprite + kWork3, 24u);
                        if (std::abs(dx) > 32) nudge = dir * 4;
                    } else if (overshot) {
                        w8(gCurrentSprite + kWork3, 0);
                        nudge = -dir * 6;
                    } else {
                        // Centered above landing tile: cancel drift to drop cleanly.
                        w8(gCurrentSprite + kWork3, 0);
                        nudge = -dir * 4 + std::clamp(dx / 2, -3, 3);
                    }
                } else {
                    const bool vertical_jump = (w3 == 0) && (int(sax_y) > ly - 32);
                    if (vertical_jump) {
                        // Straight-up jump through a pass-through platform.
                        if (std::abs(dx) > 4) nudge = std::clamp(dx / 2, -4, 4);
                        else nudge = -dir * 4;
                    } else if (w4 >= 12) {
                        const bool overshot = (facing_right && dx < -16) || (!facing_right && dx > 16);
                        const bool undershot = (facing_right && dx > 28) || (!facing_right && dx < -28);
                        if (overshot) nudge = facing_right ? -5 : 5;
                        else if (undershot && int(sax_y) <= ly + 24) nudge = facing_right ? 4 : -4;
                    }
                }
                if (nudge != 0) {
                    const int nx = int(sax_x) + nudge;
                    const int probe_x = nx + (nudge > 0 ? 28 : -28);
                    const int nbx = std::clamp(probe_x / 64, 0, m.w - 1);
                    const int nby_lo = std::clamp((int(sax_y) - 20) / 64, 0, m.h - 1);
                    const int nby_hi = std::clamp((int(sax_y) - 72) / 64, 0, m.h - 1);
                    if (!m.solid(nbx, nby_lo) && !m.solid(nbx, nby_hi))
                        w16(gCurrentSprite + kX, static_cast<uint16_t>(nx));
                }
            } else if (pose == kPoseRolling) {
                // Keep Morph Ball rolling toward Samus inside tunnels rather than
                // rolling away if she doubles back.
                const int dx = int(tx) - int(sax_x);
                const bool behind = (facing_right && dx < -48) || (!facing_right && dx > 48);
                if (behind) {
                    const int back_bx = std::clamp((int(sax_x) + (facing_right ? -32 : 32)) / 64,
                                                   0, m.w - 1);
                    const int by = std::clamp((int(sax_y) - 32) / 64, 0, m.h - 1);
                    if (m.passable(back_bx, by)) {
                        status ^= kStatusFacingRight;
                        w16(gCurrentSprite + kStatus, status);
                        w16(gSaXData + 0x08, (status & kStatusFacingRight) ? kKeyRight : kKeyLeft);
                    }
                }
            }
        }
    }

    if (!boost_ran && (s.boost_run || s.boost_speed || s.boost_decided)) end_boost(s, true);  // it stopped running: keep a charge

    // Waiting in a doorway/elevator does not by itself make it chasing:
    // an SA-X that entered on its own stays unalerted until its vision
    // (or hearing) actually detects Samus. Only the detected flag does.
    if (status & kStatusDetected) {
        s.mode = kChasing;
        s.music = 1;
    }
    s.sax_x = r16(gCurrentSprite + kX);
    s.sax_y = r16(gCurrentSprite + kY);
    if (g_trace) {
        static int last_on = -1;
        const int on = (status & kStatusOnScreen) ? 1 : 0;
        const int scr_x = (int(s.sax_x) >> 2) - (r16(0x03001228u) >> 2);
        const int scr_y = (int(s.sax_y) >> 2) - (r16(0x0300122Au) >> 2);
        if (on != last_on || scr_x > 200 || scr_x < 0 || scr_y < 0 || scr_y > 160) {
            std::fprintf(stderr,
                         "[sax-trace] f=%u scr=(%d,%d) on=%d pose=0x%02X mode=%u det=%d spawn=%u\n",
                         static_cast<unsigned>(r16(gFrameCounter16)), scr_x, scr_y, on,
                         static_cast<unsigned>(r8(gCurrentSprite + kPose)),
                         static_cast<unsigned>(s.mode),
                         (status & kStatusDetected) ? 1 : 0,
                         static_cast<unsigned>(s.spawn));
            last_on = on;
        }
    }
    s.samus_x = samus_x;
    s.samus_y = samus_y;
    map_tile_of(s.sax_x, s.sax_y, &s.hunt_x, &s.hunt_y);
    s.hunt_area = r8(gCurrentArea);
    s.hunting = 1;
    save(s);
    return 0;
}

// Replaces ElevatorPad for our roaming SA-X, minimally: stock init runs
// stock (pose 0 returns 0 below); afterwards the pad sprite is hidden
// while Samus rides (stock) and while our SA-X rides the elevator into
// the room, because the skin layer composites the pad into the SA-X's
// front-facing ride art (mf_skin.cpp) and a second pad sitting at the
// destination would show through the glide.
int on_elevator_pad(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu) return 0;
    if (r8(gCurrentSprite + kPose) == 0) return 0;  // stock init
    w8(gCurrentSprite + kIgnoreSamusTimer, 1);
    State s{};
    const bool ride = load(s) && s.spawn == kElevatorRide;
    uint16_t status = r16(gCurrentSprite + kStatus);
    if (ride || r8(kSamusPose) == kSamusPoseUsingElevator)
        status |= kStatusNotDrawn;
    else
        status &= static_cast<uint16_t>(~kStatusNotDrawn);
    w16(gCurrentSprite + kStatus, status);
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

int answer_event(ArmCpuState* cpu, bool power_bombs_downloaded) {
    if (!g_enabled || !cpu) return 0;
    const uint32_t lr = cpu->R[14] & ~1u;
    if (lr < kSaXArcCodeBegin || lr >= kSaXArcCodeEnd) return 0;
    if (r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    State s{};
    if (!load(s)) return 0;
    // Only an already-chasing SA-X takes the engaged branch. A hunting
    // SA-X that steps into Samus's room on its own (dynamic door entry,
    // or an elevator arrival while lingering) gets the walk-in branch
    // and stays unalerted until it actually sees Samus.
    const bool follow = s.mode == kChasing &&
                        (s.spawn == kFollow || s.spawn == kFollowOpen ||
                         s.spawn == kFollowElevator || s.spawn == kEnterDoor);
    cpu->R[0] = (power_bombs_downloaded ? !follow : follow) ? 1u : 0u;
    cpu->R[15] = lr;
    return 1;
}
int on_event_power_bombs(uint32_t, int, ArmCpuState* cpu) { return answer_event(cpu, true); }
int on_event_engaged_arc(uint32_t, int, ArmCpuState* cpu) { return answer_event(cpu, false); }

int on_sprite_update(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu) return 0;
    if (g_skip_frame_hook) {
        g_skip_frame_hook = false;
        return 0;
    }
    State s{};
    if (!load(s) && !r8(gIsLoadingFile) && !r8(gDemoState)) {
        // Enabled mid-room (or an old save state): start the clock here.
        reset(s, g_debug ? 0 : g_pace->grace);
        s.prev_area = r8(gCurrentArea);
        s.prev_room = r8(gCurrentRoom);
    }
    if (s.magic == kMagic) {
        if (s.mode == kNone && s.timer) {
            --s.timer;
        } else if (s.mode == kLingering && !s.present) {
            if (s.timer) --s.timer;
            if (!s.timer) {
                s.mode = kNone;
                s.hp = 0;  // it rests, and comes back at full health
                s.timer = random_between(s, g_pace->rest_min, g_pace->rest_max);
            }
        }
        tick_hunter(s);
        save(s);
    }
    if (g_calls.empty() || g_in_call) return 0;
    const GuestCall call = g_calls.front();
    g_calls.pop_front();
    g_saved = *cpu;
    g_in_call = true;
    cpu->R[0] = call.a0;
    cpu->R[1] = call.a1;
    cpu->R[2] = call.a2;
    cpu->R[14] = kReturnTrap | 1u;
    cpu->R[15] = call.fn;
    return 1;
}

int on_return_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!g_in_call || !cpu) return 0;
    // Resume SpriteUpdate exactly as it was entered.
    std::memcpy(cpu->R, g_saved.R, sizeof(cpu->R));
    cpu->cpsr = g_saved.cpsr;
    if (!g_calls.empty()) {
        // More queued: run the next one from the same entry state first.
        const GuestCall call = g_calls.front();
        g_calls.pop_front();
        cpu->R[0] = call.a0;
        cpu->R[1] = call.a1;
        cpu->R[2] = call.a2;
        cpu->R[14] = kReturnTrap | 1u;
        cpu->R[15] = call.fn;
        return 1;
    }
    g_in_call = false;
    g_skip_frame_hook = true;
    return 1;
}

// The projectile hit checks and contact hits run with our SA-X carrying the
// boss's sprite ID, so the game's own code deals the boss's damage. The call
// is re-entered with a return trap that puts the ID back.
struct HitCall {
    bool active = false;
    uint32_t lr = 0;
    uint8_t slot = 0;
    uint16_t health = 0;
} g_hit;

// Our SA-X's slot when it can be hurt now, else -1.
int fightable_slot(int slot) {
    if (slot < 0 || slot >= kMaxSprites) return -1;
    const uint32_t base = gSpriteData + slot * kSpriteSize;
    if (!(r16(base + kStatus) & kStatusExists) || r8(base + kRoomSlot) != kMarker ||
        r8(base + kSpriteId) != kSaXArcId || (r8(base + kProperties) & kSecondarySprite))
        return -1;
    if (!(r8(kBeamStatus) & kBeamWave)) return -1;  // the boss is fought with the charged Wave Beam
    State s{};
    if (!load(s) || s.fight >= kFightDying) return -1;
    return slot;
}

int run_as_boss(uint32_t addr, ArmCpuState* cpu, int slot) {
    // SaXArc makes every jump a Screw Attack spin that beams bounce off. A
    // boost often ends in one, and it still glows then (boosting, or holding a
    // shinespark charge): those spins can be hurt, so shots at a glowing SA-X
    // always count. Its other spin jumps stay immune, as in the game.
    State s{};
    if (load(s) && (boosting(s) || s.spark_phase || s.spark_store)) {
        const uint32_t props = gSpriteData + slot * kSpriteSize + kProperties;
        w8(props, static_cast<uint8_t>(r8(props) & ~kImmuneToProjectiles));
    }
    g_hit.active = true;
    g_hit.lr = cpu->R[14];
    g_hit.slot = static_cast<uint8_t>(slot);
    g_hit.health = r16(gSpriteData + slot * kSpriteSize + kHealth);
    w8(gSpriteData + slot * kSpriteSize + kSpriteId, kSaXBossId);
    cpu->R[14] = kHitReturnTrap | 1u;
    cpu->R[15] = addr;  // run it again; the hooks decline while active
    return 1;
}

// ProjectileCheckHittingSprite: every projectile against every sprite.
int on_check_hitting(uint32_t addr, int, ArmCpuState* cpu) {
    if (!g_enabled || !g_fight_ok || !cpu || g_hit.active) return 0;
    // Fast skip when roaming SA-X is not present in the current room.
    State s{};
    if (!load(s) || !s.present) return 0;
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if ((r16(base + kStatus) & kStatusExists) && r8(base + kRoomSlot) == kMarker) {
            const int slot = fightable_slot(i);
            return slot < 0 ? 0 : run_as_boss(addr, cpu, slot);
        }
    }
    return 0;
}

// ProjectileContactDamageHitSprite(slot, y, x): Screw Attack and the like.
int on_contact_hit(uint32_t addr, int, ArmCpuState* cpu) {
    if (!g_enabled || !g_fight_ok || !cpu || g_hit.active) return 0;
    const int slot = fightable_slot(static_cast<int>(cpu->R[0] & 0xFFu));
    return slot < 0 ? 0 : run_as_boss(addr, cpu, slot);
}

int on_hit_return(uint32_t, int, ArmCpuState* cpu) {
    if (!g_hit.active || !cpu) return 0;
    const uint32_t base = gSpriteData + g_hit.slot * kSpriteSize;
    if (r8(base + kSpriteId) == kSaXBossId) w8(base + kSpriteId, kSaXArcId);
    if (g_debug && r16(base + kHealth) != g_hit.health)
        std::fprintf(stderr, "[sax] hit: health %u -> %u\n", g_hit.health, r16(base + kHealth));
    cpu->R[15] = g_hit.lr & ~1u;
    g_hit.active = false;
    return 1;
}

// A charged beam shot (one of the five charged projectile types) overlapping
// sprite `base`'s hitbox.
bool charged_shot_touching(uint32_t base) {
    const int sy = r16(base + kY), sx = r16(base + kX);
    const int top = sy + static_cast<int16_t>(r16(base + kHitboxTop));
    const int bottom = sy + static_cast<int16_t>(r16(base + kHitboxBottom));
    const int left = sx + static_cast<int16_t>(r16(base + kHitboxLeft));
    const int right = sx + static_cast<int16_t>(r16(base + kHitboxRight));
    for (int i = 0; i < kProjectileCount; ++i) {
        const uint32_t p = gProjectileData + i * kProjectileSize;
        if ((r8(p + kProjStatus) & kProjCanHit) != kProjCanHit) continue;
        const uint8_t type = r8(p + kProjType);
        if (type < kProjChargedFirst || type > kProjChargedLast) continue;
        const int py = r16(p + kProjY), px = r16(p + kProjX);
        if (py + static_cast<int16_t>(r16(p + kProjHitboxBottom)) < top ||
            py + static_cast<int16_t>(r16(p + kProjHitboxTop)) > bottom ||
            px + static_cast<int16_t>(r16(p + kProjHitboxRight)) < left ||
            px + static_cast<int16_t>(r16(p + kProjHitboxLeft)) > right)
            continue;
        return true;
    }
    return false;
}

// GetSpriteWeakness(slot). With the Ice Beam, the beam hit code freezes the
// boss instead of reaching its charged-shot damage. For our SA-X, a charged
// shot counts as an ordinary beam weakness, so the Ice Beam path deals the
// shot's damage and does not freeze it; uncharged shots still freeze it.
int on_get_weakness(uint32_t, int, ArmCpuState* cpu) {
    if (!g_hit.active || !cpu || (cpu->R[0] & 0xFFu) != g_hit.slot) return 0;
    if (!(r8(kBeamStatus) & kBeamIce)) return 0;
    if (!charged_shot_touching(gSpriteData + g_hit.slot * kSpriteSize)) return 0;
    cpu->R[0] = kWeaknessBeam;
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// --- Its Power Bombs ----------------------------------------------------------------
// SpriteUtilTakeDamageFromSprite(kbFlag, slot, multiplier). The SA-X Power Bomb
// (secondary 0x44) does 20 base damage with the 60/30 suit reduction, so 20 / 12 / 6.
// Ours hits for a flat 50 (25 on Easy, 75 on Hard), whatever the suit. We take
// all but 1 of it here and let the game deal that last point with a zero
// multiplier (it forces 1), so its knockback, hurt pose and death still run.
// A hook that declines has its register writes undone, so the zero multiplier
// takes a second pass: we restart the function with r2 = 0 and let that call
// (same return address, r2 = 0) through untouched.
constexpr uint32_t kTakeDamageFromSprite = 0x0800FE18;
constexpr int kSaXPowerBombDamage = 50;
bool g_pb_damage = false;
uint32_t g_pb_restart_lr = 0;  // return address of the call we restarted

int on_take_damage(uint32_t pc, int, ArmCpuState* cpu) {
    if (!cpu || !g_enabled) return 0;
    if (g_pb_restart_lr) {
        const bool restarted = cpu->R[14] == g_pb_restart_lr && cpu->R[2] == 0;
        g_pb_restart_lr = 0;
        if (restarted) return 0;
    }
    const uint32_t slot = cpu->R[1] & 0xFFu;
    if (slot >= kMaxSprites) return 0;
    const uint32_t base = gSpriteData + slot * kSpriteSize;
    if (!(r8(base + kProperties) & kSecondarySprite) ||
        r8(base + kSpriteId) != kSSpriteSaXPowerBomb)
        return 0;
    const uint8_t parent = r8(base + kRamSlot);
    if (parent >= kMaxSprites || r8(gSpriteData + parent * kSpriteSize + kRoomSlot) != kMarker)
        return 0;
    int damage = kSaXPowerBombDamage;
    if (mf_difficulty_current() == kMfEasy) damage /= 2;
    else if (mf_difficulty_current() == kMfHard) damage = damage * 3 / 2;
    const int energy = r16(gEquipment);
    w16(gEquipment, static_cast<uint16_t>(energy > damage - 1 ? energy - (damage - 1) : 1));
    if (g_debug) std::fprintf(stderr, "[sax] Power Bomb hit: %d damage\n", damage);
    g_pb_restart_lr = cpu->R[14];
    cpu->R[2] = 0;
    cpu->R[15] = pc;
    return 1;
}

// --- Radar source -----------------------------------------------------------------
// Our SA-X's sprite in this room, if any.
int sax_sprite() {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if ((r16(base + kStatus) & kStatusExists) && r8(base + kRoomSlot) == kMarker) return i;
    }
    return -1;
}

float danger_now(float held);
float g_last_danger = 0;
float danger() {
    const float v = danger_now(g_last_danger);
    g_last_danger = std::max(v, 0.0f);
    return v;
}

float danger_now(float held) {
    State s{};
    if (!load(s)) return 0;
    if (dormant(s)) return -1;  // not met yet, or it gave up on this file: no monitor
    if (r8(gEscapeStatus) || s.fight >= kFightDying) return 0;
    if (s.present) {
        const int i = sax_sprite();
        if (i >= 0) {
            const uint32_t base = gSpriteData + i * kSpriteSize;
            if (s.mode == kChasing || s.waiting || (r16(base + kStatus) & kStatusDetected)) return 1;
            const int dx = std::abs(r16(base + kX) - r16(kSamusX)) / 64;
            const int dy = std::abs(r16(base + kY) - r16(kSamusY)) / 64;
            return 0.82f + 0.18f * std::clamp(1.0f - std::max(dx, dy) / 20.0f, 0.0f, 1.0f);
        }
    }
    if (s.mode == kChasing) return 1;
    const bool located = s.mode == kLingering || (g_roaming && s.mode == kNone && !s.timer);
    if (!located || !s.hunting || s.hunt_area != r8(gCurrentArea)) return 0;
    const int d = map_distance(s);
    if (d < 0) return held;  // Samus is off the map for a moment
    return 0.78f * std::clamp(1.0f - (d - 1) / 11.0f, 0.0f, 1.0f);
}

bool is_thumb_push(const std::uint8_t* rom_bytes, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (off + 2 > size) return false;
    return (rom_bytes[off + 1] & 0xFE) == 0xB4;  // push {..} / push {.., lr}
}

uint32_t rom_u32_at(const std::uint8_t* rom_bytes, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (addr < 0x08000000u || off + 4 > size) return 0;
    return rom_bytes[off] | rom_bytes[off + 1] << 8 | rom_bytes[off + 2] << 16 |
           static_cast<uint32_t>(rom_bytes[off + 3]) << 24;
}
uint16_t rom_u16_at(const std::uint8_t* rom_bytes, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (addr < 0x08000000u || off + 2 > size) return 0;
    return static_cast<uint16_t>(rom_bytes[off] | rom_bytes[off + 1] << 8);
}

// Fighting it needs the boss's code where the USA game has it; its core-X
// needs the sprite tables and the core-X idle animation.
void init_fight(const std::uint8_t* rom_bytes, std::size_t size) {
    g_hit = {};
    g_fight_ok = g_core_ok = false;
    g_boss_health = kBossHealthFallback;
    for (uint32_t addr : {kProjectileCheckHittingSprite, kContactDamageHitSprite, kSaXBoss,
                          kGetSpriteWeakness}) {
        if (!is_thumb_push(rom_bytes, size, addr)) {
            std::fprintf(stderr, "roaming SA-X: can't be fought in this ROM (0x%08X)\n",
                         static_cast<unsigned>(addr));
            return;
        }
    }
    constexpr uint32_t kStatsSize = 7 * 2;
    if (rom_u16_at(rom_bytes, size, kPrimarySpriteStats + kSaXArcId * kStatsSize) == 64000) {
        const uint16_t h = rom_u16_at(rom_bytes, size, kPrimarySpriteStats + kSaXBossId * kStatsSize);
        if (h) g_boss_health = h;
    }
    // sSpritesGraphicsPointers / sSpritesPalettePointers start at sprite 0x10.
    const uint32_t arc_gfx = rom_u32_at(rom_bytes, size, kSpriteGfxPointers + (kSaXArcId - 0x10) * 4);
    const uint32_t arc_pal = rom_u32_at(rom_bytes, size, kSpritePalPointers + (kSaXArcId - 0x10) * 4);
    g_core_gfx = rom_u32_at(rom_bytes, size, kSpriteGfxPointers + (kIceBeamCoreXId - 0x10) * 4);
    g_core_pal = rom_u32_at(rom_bytes, size, kSpritePalPointers + (kIceBeamCoreXId - 0x10) * 4);
    // sBeamCoreXAbilityOam_Idle: eight {frame, timer 6} entries; frame 0 has 4 parts.
    const uint32_t frame0 = rom_u32_at(rom_bytes, size, kCoreXIdleOam);
    g_core_ok = arc_gfx == kSaXGfx && arc_pal == kSaXPal &&
                g_core_gfx >= 0x08000000u && g_core_gfx - 0x08000000u + kSaXRows * kRowBytes <= size &&
                g_core_pal >= 0x08000000u && g_core_pal - 0x08000000u + kPalRowBytes <= size &&
                (rom_u16_at(rom_bytes, size, kCoreXIdleOam + 4) & 0xFF) == 6 &&
                rom_u16_at(rom_bytes, size, frame0) == 4 &&
                rom_u16_at(rom_bytes, size, frame0 + 6) == 0x8208;
    gba_mod_register_function_entry_plugin("mf-sax-hit", kProjectileCheckHittingSprite, 1, &on_check_hitting);
    gba_mod_register_function_entry_plugin("mf-sax-hit", kContactDamageHitSprite, 1, &on_contact_hit);
    gba_mod_register_function_entry_plugin("mf-sax-hit", kHitReturnTrap, 1, &on_hit_return);
    gba_mod_register_function_entry_plugin("mf-sax-hit", kGetSpriteWeakness, 1, &on_get_weakness);
    gba_mod_set_function_hook_enabled("mf-sax-hit", 1);
    g_fight_ok = true;
    std::fprintf(stderr, "roaming SA-X: charged Wave Beam fights it (%u health)%s\n", g_boss_health,
                 g_core_ok ? "" : "; no core-X graphics, it just disappears");
}

// --- The SA-X on the pause screen map ---------------------------------------------
// The file select screen's front-facing Samus helmet marks where the SA-X is.
// It is added at ResetFreeOam entry (called by the pause handler right after
// PauseScreenProcessOam has written the pause screen's OAM), using OBJ tiles
// and a palette row the pause screen leaves empty. The pause screen loads its
// own graphics over the game's, and the game reloads its own when it unpauses.
// (Hooking that stable function entry, not ProcessOam's epilogue whose
// address varies on patched ROMs, is what keeps the red icon present.)
constexpr uint32_t kResetFreeOamAddr = 0x08000ADC;  // ResetFreeOam entry (stable across ROMs)
constexpr uint32_t kPauseScreenProcessOam = 0x080783F0;
constexpr uint32_t kFileSelectObjGfx = 0x0873DC20;  // LZ77, 0x4000 bytes from OBJ tile 0
constexpr uint32_t kFileSelectHelmetPal = 0x0873C544;  // its OBJ palette row 8
constexpr uint32_t kHelmetFront = 0xDE;  // 16x16, 2D mapping: +1, +32, +33
constexpr int kMapIconSize = 7;           // a little smaller than a map room block (8x8)
constexpr uint16_t kMapIconTile = 0x080;  // row 4, column 0: empty on the pause screen
constexpr uint32_t kMapIconPalRow = 15;   // unused on the pause screen
constexpr uint32_t gMainGameMode = 0x03000BDE;
constexpr uint32_t gPauseScreenFlag = 0x03000B84, gPausePhase = 0x03000B85;
constexpr uint32_t gPauseScreen = 0x03001484;  // +0 screen type, +0x28 sub state, +0x212 area
constexpr uint16_t kMainModePause = 3;

bool g_map_icon = false;
uint8_t g_map_icon_tile[32];  // the helmet shrunk into one 8x8 tile (4bpp)
uint8_t g_helmet_pal[32];

// The GBA BIOS's LZ77 format (type 0x10). Fails on anything malformed.
bool lz77_decompress(const uint8_t* src, std::size_t avail, std::vector<uint8_t>& out) {
    if (avail < 4 || src[0] != 0x10) return false;
    const std::size_t size = src[1] | src[2] << 8 | static_cast<std::size_t>(src[3]) << 16;
    out.clear();
    out.reserve(size);
    std::size_t i = 4;
    while (out.size() < size) {
        if (i >= avail) return false;
        const uint8_t flags = src[i++];
        for (int bit = 7; bit >= 0 && out.size() < size; --bit) {
            if (!(flags >> bit & 1)) {
                if (i >= avail) return false;
                out.push_back(src[i++]);
                continue;
            }
            if (i + 1 >= avail) return false;
            const std::size_t count = (src[i] >> 4) + 3u;
            const std::size_t distance = ((src[i] & 0xFu) << 8 | src[i + 1]) + 1u;
            i += 2;
            if (distance > out.size()) return false;
            for (std::size_t k = 0; k < count && out.size() < size; ++k)
                out.push_back(out[out.size() - distance]);
        }
    }
    return true;
}

// Shrinks the helmet's drawn area to kMapIconSize pixels square (aspect kept,
// centred) into the top-left of one 8x8 tile. Each pixel takes the colour
// most of its source pixels have, or stays clear when most are clear.
void shrink_icon(const uint8_t (&px)[16][16], uint8_t (&tile)[32]) {
    int x0 = 16, y0 = 16, x1 = 0, y1 = 0;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x)
            if (px[y][x]) {
                x0 = std::min(x0, x); x1 = std::max(x1, x + 1);
                y0 = std::min(y0, y); y1 = std::max(y1, y + 1);
            }
    std::memset(tile, 0, 32);
    if (x1 <= x0) return;
    constexpr int n = kMapIconSize;
    const double w = x1 - x0, h = y1 - y0, scale = std::max(w, h) / n;
    const double ox = (n - w / scale) / 2, oy = (n - h / scale) / 2;
    int count[n][n][16] = {};
    int first[n][n][16];  // scan order, to break ties
    int seen = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const int tx = static_cast<int>((x - x0 + 0.5) / scale + ox);
            const int ty = static_cast<int>((y - y0 + 0.5) / scale + oy);
            if (tx < 0 || ty < 0 || tx >= n || ty >= n) continue;
            const int c = px[y][x];
            if (count[ty][tx][c]++ == 0) first[ty][tx][c] = seen;
            ++seen;
        }
    }
    for (int ty = 0; ty < n; ++ty) {
        for (int tx = 0; tx < n; ++tx) {
            int total = 0, best = 0;
            for (int c = 0; c < 16; ++c) total += count[ty][tx][c];
            if (!total || count[ty][tx][0] * 2 > total) continue;
            for (int c = 1; c < 16; ++c) {
                if (!count[ty][tx][c]) continue;
                if (!best || count[ty][tx][c] > count[ty][tx][best] ||
                    (count[ty][tx][c] == count[ty][tx][best] && first[ty][tx][c] < first[ty][tx][best]))
                    best = c;
            }
            tile[ty * 4 + tx / 2] |= static_cast<uint8_t>((tx & 1) ? best << 4 : best);
        }
    }
}

bool load_map_icon(const std::uint8_t* rom_bytes, std::size_t size) {
    // Hook point is ResetFreeOam's stable entry (see above); failing the
    // epilogue check here used to leave only the stock blue marker.
    if (!is_thumb_push(rom_bytes, size, kResetFreeOamAddr))
        return false;
    const std::size_t gfx = kFileSelectObjGfx - 0x08000000u;
    const std::size_t pal = kFileSelectHelmetPal - 0x08000000u;
    if (gfx >= size || pal + sizeof(g_helmet_pal) > size) return false;
    std::vector<uint8_t> tiles;
    if (!lz77_decompress(rom_bytes + gfx, size - gfx, tiles) || tiles.size() != 0x4000) return false;
    // Unpack the 16x16 helmet (2D mapping: tiles +0, +1, +32, +33).
    uint8_t px[16][16];
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const uint32_t tile = kHelmetFront + (y / 8) * 32 + x / 8;
            const uint8_t b = tiles[tile * 32 + (y % 8) * 4 + (x % 8) / 2];
            px[y][x] = (x & 1) ? b >> 4 : b & 0xF;
        }
    }
    shrink_icon(px, g_map_icon_tile);
    std::memcpy(g_helmet_pal, rom_bytes + pal, sizeof(g_helmet_pal));
    // Proper red (not orange): the file-select row's dome shading is
    // blue. Shift blue-dominant entries to saturated red at the same
    // value (brightness), so the shading survives in red (mirrors the
    // replay viewer's helmet). The dome's non-blue shading entries
    // (13/14/15: grey-green cheek/outline tones that read blue-grey at
    // icon size) are reddened the same way; visor greens (2/7/11/12),
    // white (6) and black (1) are left alone.
    for (int i = 1; i < 16; ++i) {
        const uint16_t c = static_cast<uint16_t>(g_helmet_pal[i * 2] |
                                                 (g_helmet_pal[i * 2 + 1] << 8));
        const int r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;  // BGR555
        const bool dome = (i == 8 || i == 9 || i == 10 || i == 13 || i == 14 || i == 15);
        if (!dome && !(b > r && b > g)) continue;
        const int v = std::max({r, g, b});
        const int nr = v, ng = (v * 3 + 8) / 16, nb = (v + 15) / 16;
        const uint16_t out = static_cast<uint16_t>((nr << 10) | (ng << 5) | nb);
        g_helmet_pal[i * 2] = static_cast<uint8_t>(out);
        g_helmet_pal[i * 2 + 1] = static_cast<uint8_t>(out >> 8);
    }
    return true;
}

// The map screen tile the SA-X is on in `area`, when it is somewhere on the
// map: in Samus's room, lingering in its own, or walking the sector. Not
// while it rests between hunts, before the story meets it, after it retired,
// or once it is beaten.
bool map_location(uint8_t area, int* x, int* y) {
    State s{};
    if (!load(s) || dormant(s) || s.fight >= kFightDying) return false;
    if (!s.hunting || s.hunt_area != area || s.hunt_x >= kMapDim || s.hunt_y >= kMapDim) return false;
    if (!s.present && s.mode == kNone && s.timer) return false;  // resting off the map
    *x = s.hunt_x;
    *y = s.hunt_y;
    return true;
}

int signed9(uint16_t v) { v &= 0x1FF; return v >= 0x100 ? v - 0x200 : v; }

int on_pause_oam_end(uint32_t, int, ArmCpuState*) {
    if (!g_enabled || !g_map_icon) return 0;
    // The pause map (normal tab and its warp-menu variant), past fade-in.
    // The map sub-state varies (0 steady, download/warp transitions), so
    // it is not gated on here: gating on it left only the stock blue
    // Samus marker showing in those variants.
    if (r16(gMainGameMode) != kMainModePause || r8(gPauseScreenFlag) != 2 ||
        r8(gPausePhase) != 2 || r8(gPauseScreen) != 0)
        return 0;
    int tx, ty;
    if (!map_location(r8(gPauseScreen + 0x212), &tx, &ty)) return 0;
    gba::GbaBus* bus = gbarecomp::active_bus();
    const uint8_t slot = r8(gNextOamSlot);
    if (!bus || slot >= 128) return 0;
    // The map is BG3; its scroll moves the map under fixed OAM positions.
    const int cx = tx * 8 + 4 - signed9(bus->read16(0x0400001Cu));
    const int cy = ty * 8 + 4 - signed9(bus->read16(0x0400001Eu));
    if (cx < -8 || cx >= 248 || cy < -8 || cy >= 168) return 0;
    if (uint8_t* vram = ptr(0x06010000u + kMapIconTile * 32u, 32))
        std::memcpy(vram, g_map_icon_tile, 32);
    if (uint8_t* p = ptr(0x05000200u + kMapIconPalRow * 32u, 32)) std::memcpy(p, g_helmet_pal, 32);
    // Inside the room block: its 8x8 cell starts at (cx - 4, cy - 4).
    const int x = cx - 4, y = cy - 4;
    const uint32_t entry = gOamData + slot * 8u;
    w16(entry, static_cast<uint16_t>(y & 0xFF));  // square, 4bpp
    w16(entry + 2, static_cast<uint16_t>(x & 0x1FF));  // 8x8
    // Priority 0, later in OAM than the stock Samus marker: when the SA-X
    // shares Samus's map tile, its red helmet draws over the stock blue
    // one instead of hiding underneath it.
    w16(entry + 4, static_cast<uint16_t>(kMapIconTile | kMapIconPalRow << 12));
    w8(gNextOamSlot, static_cast<uint8_t>(slot + 1));
    return 0;
}

}  // namespace

bool mf_sax_elevator_riding() {
    if (!g_enabled) return false;
    State s{};
    return load(s) && s.spawn == kElevatorRide;
}

// Samus's frames for a shinespark (ROM offsets of the OAM list and the body /
// legs graphics, [right, left]): sSamusAnim_DelayBeforeShinesparking (its own
// first frame, then MidAir_None frames 0-2), then Shinesparking_Upwards or
// _Sideways (the diagonal spark uses the sideways one, as hers does) frame 0
// for 8 frames and frame 1 after, held through the stop like
// DelayAfterShinesparking's first frame.
struct SamusFrame { unsigned oam, body, legs; };
constexpr SamusFrame kDelayBeforeSpark[2] = {{0x2c3924, 0x2bffd6, 0x2c0098},
                                             {0x2c337e, 0x2bdfea, 0x2be08c}};
constexpr SamusFrame kMidAirNone[3][2] = {
    {{0x2c3944, 0x2c017a, 0x2be270}, {0x2c339e, 0x2be16e, 0x2be270}},
    {{0x2c3964, 0x2c027c, 0x2be454}, {0x2c33be, 0x2be352, 0x2be454}},
    {{0x2c397e, 0x2c037e, 0x2be618}, {0x2c33d8, 0x2be516, 0x2be618}}};
constexpr SamusFrame kSparkUpFrames[2][2] = {
    {{0x2c3eda, 0x2c29d0, 0x2c26ca}, {0x2c3ea6, 0x2c25c8, 0x2c26ca}},
    {{0x2c3ef4, 0x2c2ad2, 0x2c28ce}, {0x2c3ec0, 0x2c27cc, 0x2c28ce}}};
constexpr SamusFrame kSparkSideFrames[2][2] = {
    {{0x2c3f48, 0x2c307c, 0x2c2d16}, {0x2c3f0e, 0x2c2bd4, 0x2c2d16}},
    {{0x2c3f68, 0x2c323e, 0x2c2f5a}, {0x2c3f28, 0x2c2e18, 0x2c2f5a}}};

const SamusFrame& spark_samus_frame(const State& s, bool facing_right) {
    const int side = facing_right ? 0 : 1;
    const int t = s.spark_timer;
    if (s.spark_phase == kSparkWindup) {
        // Samus: 4, 4, 6 and 16 frames; ours winds up in 20.
        if (t < 4) return kDelayBeforeSpark[side];
        return kMidAirNone[t < 8 ? 0 : t < 14 ? 1 : 2][side];
    }
    const int frame = (s.spark_phase == kSparkFlying && t < 8) ? 0 : 1;
    return s.spark_dir == kSparkUp ? kSparkUpFrames[frame][side] : kSparkSideFrames[frame][side];
}

bool mf_sax_boost_view(MfSaxBoostView* out) {
    if (!out) return false;
    *out = {};
    if (!g_enabled) return false;
    State s{};
    if (!load(s) || (!boosting(s) && !s.boost_tail && !s.spark_phase && !s.spark_store))
        return false;
    uint32_t base = 0;
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t b = gSpriteData + static_cast<uint32_t>(i) * kSpriteSize;
        if ((r16(b + kStatus) & kStatusExists) && r8(b + kRoomSlot) == kMarker) {
            base = b;
            break;
        }
    }
    if (!base) return false;
    const uint16_t fc = r16(gFrameCounter16);
    out->glow = boosting(s) || s.spark_phase || s.spark_store;
    out->palette_phase = (fc & 8u) ? 0 : 1;  // sSamusPal_Speedboost0 / 1
    if (s.spark_phase) {
        const SamusFrame& f = spark_samus_frame(s, (r16(base + kStatus) & kStatusFacingRight) != 0);
        out->frame_oam = f.oam;
        out->frame_body = f.body;
        out->frame_legs = f.legs;
    }
    // One echo a frame, 3, 7, 11 or 15 frames back in turn (gSamusEcho).
    const int back = 3 + 4 * (fc & 3u);
    const bool moving = boosting(s) || s.boost_tail || s.spark_phase == kSparkFlying;
    if (moving && g_echo_count >= back && g_echo_area == r8(gCurrentArea) &&
        g_echo_room == r8(gCurrentRoom)) {
        const EchoPos& p = g_echo_hist[(g_echo_head - back) & 63];
        out->echo = true;
        out->echo_dx = (int(p.x) - int(r16(base + kX))) / 4;
        out->echo_dy = (int(p.y) - int(r16(base + kY))) / 4;
    }
    return true;
}

void mf_sax_init(const std::uint8_t* rom_bytes, std::size_t size, bool roaming,
                 int frequency, bool monitor, bool story_gate, bool map_icon) {
    g_enabled = false;
    g_map_icon = false;
    gba_mod_set_function_hook_enabled("mf-sax-map-icon", 0);
    g_story_gate = story_gate;
    g_roaming = roaming;
    g_pace = &kPaces[std::clamp(frequency, 0, 3)];
    g_last_danger = 0;
    g_calls.clear();
    g_in_call = false;
    g_skip_frame_hook = false;
    g_nav_cache = {};
    if (!roaming) return;
    if (const char* d = std::getenv("MF_SAX_DEBUG")) g_debug = d[0] == '1';
    if (const char* d = std::getenv("MF_SAX_TRACE")) g_trace = d[0] == '1';
    const uint32_t entries[] = {kSpriteLoadRoomSprites, kSpriteUpdate,
                                kSaXSeeAndLocateSamus, kSaXChaseCheck,
                                kSaXArcCheckCollisionRunning, kSaXArc,
                                kSaXArcDelayBeforeShootingBeamInit,
                                kSaXArcShootingBeamInit,
                                kEventPowerBombsDownloaded, kEventEngagedSaXArc,
                                kFadeToTrack, kElevatorPad};
    for (uint32_t addr : entries) {
        if (!rom_bytes || !is_thumb_push(rom_bytes, size, addr)) {
            std::fprintf(stderr, "roaming SA-X: ROM layout not recognized (0x%08X); disabled\n",
                         static_cast<unsigned>(addr));
            return;
        }
    }
    if (size < kSaXPal + kSaXRows * kPalRowBytes - 0x08000000u) return;
    gba_mod_register_function_entry_plugin("mf-sax-room-load", kSpriteLoadRoomSprites, 1, &on_room_load);
    gba_mod_register_function_entry_plugin("mf-sax-frame", kSpriteUpdate, 1, &on_sprite_update);
    gba_mod_register_function_entry_plugin("mf-sax-vision", kSaXSeeAndLocateSamus, 1, &on_sax_vision);
    gba_mod_register_function_entry_plugin("mf-sax-chase-check", kSaXChaseCheck, 1, &on_sax_chase_check);
    gba_mod_register_function_entry_plugin("mf-sax-run-col", kSaXArcCheckCollisionRunning, 1, &on_sax_run_collision);
    gba_mod_register_function_entry_plugin("mf-sax-ai", kSaXArc, 1, &on_sax_ai);
    gba_mod_register_function_entry_plugin("mf-sax-frozen-aim", kSaXArcDelayBeforeShootingBeamInit, 1, &on_sax_frozen_aim);
    gba_mod_register_function_entry_plugin("mf-sax-frozen-shoot", kSaXArcShootingBeamInit, 1, &on_sax_frozen_shoot);
    gba_mod_register_function_entry_plugin("mf-sax-event-pb", kEventPowerBombsDownloaded, 1, &on_event_power_bombs);
    gba_mod_register_function_entry_plugin("mf-sax-event-arc", kEventEngagedSaXArc, 1, &on_event_engaged_arc);
    gba_mod_register_function_entry_plugin("mf-sax-return", kReturnTrap, 1, &on_return_trap);
    gba_mod_register_function_entry_plugin("mf-sax-elev-pad", kElevatorPad, 1, &on_elevator_pad);
    for (const char* id : {"mf-sax-room-load", "mf-sax-frame", "mf-sax-vision",
                           "mf-sax-chase-check", "mf-sax-run-col", "mf-sax-ai",
                           "mf-sax-frozen-aim", "mf-sax-frozen-shoot", "mf-sax-event-pb",
                           "mf-sax-event-arc", "mf-sax-return", "mf-sax-elev-pad"})
        gba_mod_set_function_hook_enabled(id, 1);
    init_fight(rom_bytes, size);
    mf_radar_set_source(kMfRadarSaX, monitor ? &danger : nullptr);
    if (map_icon && load_map_icon(rom_bytes, size)) {
        gba_mod_register_function_entry_plugin("mf-sax-map-icon", kResetFreeOamAddr, 1,
                                               &on_pause_oam_end);
        gba_mod_set_function_hook_enabled("mf-sax-map-icon", 1);
        g_map_icon = true;
    }
    g_boost_sounds = is_thumb_push(rom_bytes, size, kSoundPlay) &&
                     is_thumb_push(rom_bytes, size, kSoundStop);
    g_boost_blocks = is_thumb_push(rom_bytes, size, kBlockApplySpeedBoosterDamage);
    g_spark_shake = is_thumb_push(rom_bytes, size, kScreenShakeStartVertical) &&
                    is_thumb_push(rom_bytes, size, kScreenShakeStartHorizontal);
    g_pb_damage = is_thumb_push(rom_bytes, size, kTakeDamageFromSprite);
    if (g_pb_damage) {
        gba_mod_register_function_entry_plugin("mf-sax-pb-damage", kTakeDamageFromSprite, 1, &on_take_damage);
        gba_mod_set_function_hook_enabled("mf-sax-pb-damage", 1);
    }
    g_echo_count = 0;
    g_echo_area = g_echo_room = 0xFF;
    g_enabled = true;
    static const char* const kNames[4] = {"rare", "normal", "frequent", "relentless"};
    std::fprintf(stderr, "roaming SA-X: enabled (%s, heart monitor %s, map icon %s%s)\n",
                 kNames[std::clamp(frequency, 0, 3)], monitor ? "on" : "off",
                 g_map_icon ? "on" : map_icon ? "unavailable" : "off",
                 story_gate ? ", after the elevator cutscene" : "");
}
