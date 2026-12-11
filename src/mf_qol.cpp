// mf_qol.cpp - optional gameplay and sound quality-of-life changes (see
// mf_qol.h). Addresses are the US release's; function names and structure
// offsets follow the Metroid Fusion decompilation.

#include "mf_qol.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

const char* const kMfQolKeys[9] = {
    "qol_skip_adam",        "qol_morph_ball_idle",   "qol_charge_spin",
    "qol_bomb_jump",        "qol_landing_momentum",  "qol_single_wall_jump",
    "qol_zazabi_weapons",   "qol_normal_beam_charge", "qol_skip_monologue",
};

namespace {

// IWRAM.
constexpr uint32_t gButtonInput = 0x030011E8;
constexpr uint32_t gChangedInput = 0x030011EC;
constexpr uint32_t gSamusData = 0x03001244;      // struct SamusData
constexpr uint32_t gSamusDataCopy = 0x03001270;  // last frame's
constexpr uint32_t gPauseScreen = 0x03001484;    // gNonGameplayRam.pauseScreen
constexpr uint32_t gLanguage = 0x03000011;
constexpr uint32_t gPreviousNavConversation = 0x03000B88;

// SamusData fields.
constexpr uint32_t kPose = 0x01, kNewProjectile = 0x09, kDirection = 0x12, kArmCannon = 0x07,
                   kForcedMovement = 0x03, kXVelocity = 0x1A, kAnimCounter = 0x21,
                   kAnimFrame = 0x22;
// PauseScreenData fields.
constexpr uint32_t kNavConvStatus = 0x04, kTimer = 0x06, kSubMenuStage = 0x07,
                   kScrollToTargetTimer = 0x08, kScrollToTargetStage = 0x09,
                   kTextCharIndex = 0x0C, kTextWork = 0x0E, kNavSpeaker = 0x17, kTextBox = 0x18,
                   kIgnoreHeldInput = 0x1A, kNavConvMode = 0x1C, kTextDelayTimer = 0x1F,
                   kConversationNumber = 0x220, kBslDiagramState = 0x240,
                   kBslRotationTimer = 0x242;
// navConvStatus bits.
constexpr uint16_t kConvSpeakers = 0x0007, kConvBottomBoxOpen = 0x0008, kConvTopBoxOpen = 0x0010,
                   kConvTargetScrollPending = 0x0200, kConvRevealingTarget = 0x0400;
// Text characters.
constexpr uint16_t kCharTerminator = 0xFF00, kCharTargetWait = 0xE001, kCharGameStart = 0xB003;
constexpr uint16_t kMusicCount = 0x64;  // MUSIC_COUNT: higher ids are sound effects

constexpr uint16_t kKeyA = 0x0001, kKeyRight = 0x0010, kKeyLeft = 0x0020, kKeyStart = 0x0008;

enum : uint8_t {
    SPOSE_STANDING = 0, SPOSE_RUNNING = 3, SPOSE_MID_AIR = 4, SPOSE_TURNING_AROUND_MID_AIR = 5,
    SPOSE_LANDING = 6, SPOSE_STARTING_SPIN_JUMP = 10, SPOSE_SPINNING = 11, SPOSE_MORPH_BALL = 13,
    SPOSE_ROLLING = 14, SPOSE_MORPH_BALL_MID_AIR = 16, SPOSE_WALL_JUMPING = 22,
    SPOSE_SPACE_JUMPING = 29, SPOSE_SCREW_ATTACKING = 30,
};
constexpr uint8_t kNewProjChargedBeam = 5;
constexpr uint8_t kAcdDiagonalUp = 2, kAcdUp = 4;

// --- Sites --------------------------------------------------------------------------
// NavConversationHandler (once a frame during a conversation) and the single
// return of NavConversationProcessText (bx r0).
constexpr uint32_t kNavHandler = 0x0807A3A4;
constexpr uint32_t kNavProcessText = 0x08079AFC;
constexpr uint32_t kNavProcessTextReturn = 0x0807A0F6;
// sNavConversationTextPointers and where NavConversationProcessText loads it.
constexpr uint32_t kNavTextPointers = 0x0879C0F0, kNavTextPointersLiteral = 0x08079D28;
// CutsceneMonologueProcessSpecialTextCharacters (once a frame while a
// monologue types) and gNonGameplayRam.monologue.pText.
constexpr uint32_t kMonologueSpecialChars = 0x0809C9F8;
constexpr uint32_t kMonologueText = 0x03001484 + 0x0C;
// SamusMorphBallGfx entry (Morph Ball, Rolling and mid-air Morph Ball).
constexpr uint32_t kMorphBallGfx = 0x08007558;
// SamusSetPose's one return (pop {r4}), after the new pose is set.
constexpr uint32_t kSetPoseEnd = 0x08009076;
// "if (gSamusData.shooting)" in SamusSpinning and SamusWallJumping: the beq
// over the drop to a plain mid-air pose, and where it goes.
constexpr uint32_t kSpinShootingBeq = 0x080071C8, kSpinShootingSkip = 0x080071D8;
constexpr uint32_t kWallJumpShootingBeq = 0x080078DC, kWallJumpShootingSkip = 0x080078F0;
// SamusSetMidAirPose, SPOSE_MORPH_BALL_MID_AIR case: the mid-air bomb bounce
// (Y velocity 0x40) and the grounded one it now shares (0x80).
constexpr uint32_t kMidAirBombBounce = 0x08009220, kGroundBombBounce = 0x08009268;
// SamusSetLandingPose, after the pose and arm cannon are chosen.
constexpr uint32_t kLandingTail = 0x08009704;
// SamusWallJumping: "yVelocity <= 0 &&" before turning back into a spin when
// the opposite direction is held.
constexpr uint32_t kWallJumpTurnCheck = 0x08007952, kWallJumpTurnDirection = 0x0800795A;
// SamusSpinning: "suitMiscStatus & SMF_SPACE_JUMP" (r2 = suitMiscStatus).
// With Space Jump (and so Screw Attack) the wall jump check below it, an
// else-if, never runs: the US game has no wall jumps once Space Jump is
// owned. kSpinWallJumpBlock is that check ("else if (walljumpTimer != 0)").
constexpr uint32_t kSpinSpaceJumpCheck = 0x08007204, kSpinWallJumpBlock = 0x08007258;
constexpr uint32_t gSamusPhysics = 0x03001330;  // +0x00 slowed
constexpr uint8_t kSmfSpaceJump = 0x04;
constexpr uint32_t kWalljumpTimer = 0x04, kLastWallTouched = 0x10;
// ZazabiProjectilesCollision: the projectile type check, the normal-missile
// path (after its type test) and the charged Charge Beam path (part test,
// then the damage).
constexpr uint32_t kZazabiType = 0x08045472, kZazabiMissile = 0x08045478,
                   kZazabiChargedPart = 0x08045498, kZazabiChargedHit = 0x0804549E;
// "beamStatus & BF_CHARGE_BEAM" in SamusCheckShooting and SamusCheckNewProjectile.
constexpr uint32_t kShootingNoChargeBeq = 0x08005CF0, kNewProjectileNoChargeBeq = 0x08005E86;

MfQolOptions g_opts;

gba::GbaBus* bus() { return gbarecomp::active_bus(); }
uint8_t r8(uint32_t a) { gba::GbaBus* b = bus(); return b ? b->read8(a) : 0; }
uint16_t r16(uint32_t a) { gba::GbaBus* b = bus(); return b ? b->read16(a) : 0; }
void w8(uint32_t a, uint8_t v) { if (gba::GbaBus* b = bus()) b->write8(a, v); }
void w16(uint32_t a, uint16_t v) { if (gba::GbaBus* b = bus()) b->write16(a, v); }

uint16_t rom16(const uint8_t* rom, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (!rom || addr < 0x08000000u || off + 2 > size) return 0;
    return static_cast<uint16_t>(rom[off] | (rom[off + 1] << 8));
}
uint32_t rom32(const uint8_t* rom, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (!rom || addr < 0x08000000u || off + 4 > size) return 0;
    uint32_t v;
    std::memcpy(&v, rom + off, 4);
    return v;
}

// --- Skip ADAM -------------------------------------------------------------------
// Start ends the conversation at once. The only lasting things a
// conversation does from its text are music changes (and the very first one
// starting the game's music), so those that are still ahead in the text are
// run first, in order, by the game's own text processor: each run is pointed
// at one of them (it then carries on through any that follow). Then the
// conversation is put on its closing stage, which records it as heard and
// updates the sound events, and the text boxes are dropped without their
// closing animation. The map's pan to the target, the sector diagram's
// turn and the pop-ups are cut short with it.
//
// While the map is swapping areas (a fade) the jump waits; until then the
// conversation is sped through as before: A pressed for it, the text
// processor run many times a frame, the map's pauses ended.
constexpr int kTextRunsPerFrame = 240;
constexpr int kMaxMusicCodes = 64;
bool g_skip = false;
bool g_jump = false;  // Start was pressed; the jump to the end is still to do
int g_text_runs = 0;
uint16_t g_music[kMaxMusicCodes];  // text indexes of the music codes left
int g_music_count = 0, g_music_next = 0;

uint32_t g_nav_text_table = 0;  // sNavConversationTextPointers, once checked

bool is_music_code(uint16_t c) {
    return (c >> 12) == 0x9 || (c >> 12) == 0xA || c == kCharGameStart;
}

// The text the conversation reads, as NavConversationProcessText picks it.
uint32_t nav_text() {
    const uint8_t conv = r8(gPauseScreen + kConversationNumber);
    if (!g_nav_text_table || conv == 0) return 0;
    const uint32_t lang_table = bus() ? bus()->read32(g_nav_text_table + 4u * (r8(gLanguage) & 7)) : 0;
    const uint32_t idx = (conv - 1u) * 2u + (conv == r8(gPreviousNavConversation) ? 1u : 0u);
    return lang_table && bus() ? bus()->read32(lang_table + 4u * idx) : 0;
}

void open_speaker_box() {
    const bool adam = r8(gPauseScreen + kNavSpeaker) == 0;
    w16(gPauseScreen + kNavConvStatus,
        r16(gPauseScreen + kNavConvStatus) | (adam ? kConvBottomBoxOpen : kConvTopBoxOpen));
}

// Set up NavConversationProcessText to read from text index `at` this call.
void prime_text_run(uint16_t at) {
    open_speaker_box();
    const uint8_t box = r8(gPauseScreen + kTextBox) & 1;
    w16(gPauseScreen + kTextWork + box * 2u, 0);  // no page arrow / wait pending
    w8(gPauseScreen + kTextDelayTimer, 0);
    w8(gPauseScreen + kIgnoreHeldInput, 0);
    w16(gButtonInput, r16(gButtonInput) | kKeyA);  // fast text: no letter sounds
    w16(gPauseScreen + kTextCharIndex, at);
}

void close_conversation() {
    uint16_t status = r16(gPauseScreen + kNavConvStatus);
    status &= static_cast<uint16_t>(~(kConvTargetScrollPending | kConvRevealingTarget));
    w16(gPauseScreen + kNavConvStatus, status);
    w8(gPauseScreen + kScrollToTargetStage, 0);  // the map stops where it is
    w8(gPauseScreen + kNavConvMode, 0);
    w8(gPauseScreen + kSubMenuStage, 3);
    w8(gPauseScreen + kTimer, 0);
    // TextClearGraphics(0): both text boxes' tiles (a music run may have
    // drawn the letter after its code).
    if (gba::GbaBus* b = bus())
        for (uint32_t a = 0x06006000; a < 0x06008000; a += 4) b->write32(a, 0);
}

// Whether the jump can be made now: not before the text has set up (stage
// 0, 1), not once it is closing (3-7), and not while the map swaps areas.
bool can_jump(uint8_t stage) {
    if (!g_nav_text_table) return false;  // text not found: only speed it up
    if (stage < 2 || (stage >= 3 && stage <= 7) || (stage >= 11 && stage <= 14)) return false;
    const uint8_t scroll = r8(gPauseScreen + kScrollToTargetStage);
    return scroll < 7 || scroll > 10;
}

void start_jump(uint8_t stage) {
    g_jump = false;
    g_music_count = g_music_next = 0;
    // A repeat conversation's text only runs if its prompt is answered yes.
    const uint32_t text = stage >= 17 ? 0 : nav_text();
    if (text && bus()) {
        for (uint32_t i = r16(gPauseScreen + kTextCharIndex); i < 0x2000; ++i) {
            const uint16_t c = bus()->read16(text + 2 * i);
            if (c == kCharTerminator) break;
            if (!is_music_code(c)) continue;
            // A sound effect (not music) that the text stops again later
            // leaves nothing behind: drop both.
            if ((c >> 12) == 0xA && (c & 0xFFF) >= kMusicCount) {
                bool paired = false;
                for (int k = g_music_count - 1; k >= 0 && !paired; --k) {
                    if (bus()->read16(text + 2u * g_music[k]) == (0x9000 | (c & 0xFFF))) {
                        for (int j = k; j + 1 < g_music_count; ++j) g_music[j] = g_music[j + 1];
                        --g_music_count;
                        paired = true;
                    }
                }
                if (paired) continue;
            }
            if (g_music_count < kMaxMusicCodes) g_music[g_music_count++] = static_cast<uint16_t>(i);
        }
    }
    if (g_music_count == 0) {
        close_conversation();
        return;
    }
    // Run the text processor from this frame's stage 2 (see on_nav_text_return).
    w8(gPauseScreen + kSubMenuStage, 2);
    w8(gPauseScreen + kNavConvMode, 0);
    prime_text_run(g_music[g_music_next++]);
}

int on_nav_handler(uint32_t, int, ArmCpuState*) {
    if (!g_opts.skip_adam) return 0;
    const uint8_t stage = r8(gPauseScreen + kSubMenuStage);
    if (stage == 0) g_skip = g_jump = false;  // a new conversation
    const uint16_t pressed = r16(gChangedInput);
    if ((pressed & kKeyStart) && !g_skip) g_skip = g_jump = true;
    g_text_runs = 0;
    if (!g_skip) return 0;
    if (g_jump && can_jump(stage)) {
        start_jump(stage);
        return 0;
    }
    if (g_music_next < g_music_count) return 0;  // music codes still running
    if (stage == 4) w8(gPauseScreen + kTimer, 0x10);  // the closing pause
    if (stage == 6) {
        // The text boxes would play their closing animations first.
        w16(gPauseScreen + kNavConvStatus,
            r16(gPauseScreen + kNavConvStatus) & static_cast<uint16_t>(~kConvSpeakers));
        return 0;
    }
    if (!g_jump) return 0;
    // Waiting to jump: hurry the conversation along meanwhile.
    w16(gChangedInput, pressed | kKeyA);
    // The map's scroll to an objective: end each pause (stages 4, 6, 9, 11
    // wait on scrollToTargetTimer) at once.
    const uint8_t scroll = r8(gPauseScreen + kScrollToTargetStage);
    if (scroll == 4 || scroll == 6 || scroll == 9 || scroll == 11)
        w8(gPauseScreen + kScrollToTargetTimer, 0x80);
    if (r8(gPauseScreen + kBslDiagramState) == 6) w8(gPauseScreen + kBslRotationTimer, 0x80);
    return 0;
}

bool text_can_continue() {
    if (r8(gPauseScreen + kSubMenuStage) != 2 || r8(gPauseScreen + kNavConvMode) != 0) return false;
    const uint16_t status = r16(gPauseScreen + kNavConvStatus);
    const bool adam = r8(gPauseScreen + kNavSpeaker) == 0;
    if (!(status & (adam ? kConvBottomBoxOpen : kConvTopBoxOpen))) return false;  // still opening
    const uint8_t box = r8(gPauseScreen + kTextBox);
    if (box > 1) return false;
    return r16(gPauseScreen + kTextWork + box * 2u) != kCharTargetWait;
}

int on_nav_text_return(uint32_t, int, ArmCpuState* cpu) {
    if (!g_skip || !g_opts.skip_adam || !cpu) return 0;
    if (g_music_count > 0) {
        // One run done; it went past any music codes right after the one it
        // was pointed at.
        const uint16_t at = r16(gPauseScreen + kTextCharIndex);
        while (g_music_next < g_music_count && g_music[g_music_next] < at) ++g_music_next;
        if (g_music_next >= g_music_count) {
            g_music_count = g_music_next = 0;
            close_conversation();
            return 0;
        }
        prime_text_run(g_music[g_music_next++]);
    } else if (!g_jump || ++g_text_runs >= kTextRunsPerFrame || !text_can_continue()) {
        return 0;
    }
    cpu->R[14] = cpu->R[0];  // the caller, as the bx would have used
    cpu->R[15] = kNavProcessText;
    return 1;
}

// --- Skip monologues ----------------------------------------------------------------
// Monologue text only draws letters, so Start points it at its terminator;
// CutsceneMonologueProcessSpecialTextCharacters then ends it (the fade-out
// follows).
int on_monologue_text(uint32_t, int, ArmCpuState*) {
    if (!g_opts.skip_monologue || !(r16(gChangedInput) & kKeyStart) || !bus()) return 0;
    uint32_t p = bus()->read32(kMonologueText);
    if (p < 0x08000000u || p >= 0x0A000000u) return 0;
    for (int i = 0; i < 0x2000 && bus()->read16(p) != kCharTerminator; ++i) p += 2;
    if (bus()->read16(p) == kCharTerminator) bus()->write32(kMonologueText, p);
    return 0;
}

// --- Morph Ball --------------------------------------------------------------------
bool is_ball_pose(uint8_t pose) {
    return pose == SPOSE_MORPH_BALL || pose == SPOSE_ROLLING || pose == SPOSE_MORPH_BALL_MID_AIR;
}

int on_morph_ball_gfx(uint32_t, int, ArmCpuState*) {
    // Only on the ground: in the air (a ball jump, a bomb bounce, a fall)
    // the ball keeps spinning. Zazabi's grab keeps its own animation.
    const uint8_t pose = r8(gSamusData + kPose);
    if (pose != SPOSE_MORPH_BALL && pose != SPOSE_ROLLING) return 0;
    if (r16(gSamusData + kXVelocity) == 0) w8(gSamusData + kAnimCounter, 0);  // hold the frame
    return 0;
}

// End of SamusSetPose. Stopping, starting, a fall or a landing changes the
// pose, and every pose change restarts the animation (SamusCopyData). The
// three ball poses share one animation, so carry on from the frame the ball
// was showing: gSamusDataCopy is Samus just before the change.
int on_set_pose_end(uint32_t, int, ArmCpuState*) {
    if (is_ball_pose(r8(gSamusData + kPose)) && is_ball_pose(r8(gSamusDataCopy + kPose))) {
        w8(gSamusData + kAnimFrame, r8(gSamusDataCopy + kAnimFrame));
        w8(gSamusData + kAnimCounter, r8(gSamusDataCopy + kAnimCounter));
    }
    return 0;
}

// --- Charged shot keeps the spin ------------------------------------------------
int on_spin_shooting(uint32_t pc, int, ArmCpuState* cpu) {
    if (!cpu || cpu->R[0] == 0 || r8(gSamusData + kNewProjectile) != kNewProjChargedBeam) return 0;
    cpu->R[15] = pc == kSpinShootingBeq ? kSpinShootingSkip : kWallJumpShootingSkip;
    return 1;
}

// --- Infinite Bomb Jump ------------------------------------------------------------
int on_mid_air_bomb_bounce(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    const uint8_t fm = r8(gSamusDataCopy + kForcedMovement);
    if (fm < 10 || fm > 12) return 0;  // FORCED_MOVEMENT_BOMB_JUMP_RIGHT/UP/LEFT
    cpu->R[15] = kGroundBombBounce;
    return 1;
}

// --- Landing momentum --------------------------------------------------------------
bool spin_or_jump_pose(uint8_t pose) {
    switch (pose) {
    case SPOSE_MID_AIR: case SPOSE_TURNING_AROUND_MID_AIR: case SPOSE_STARTING_SPIN_JUMP:
    case SPOSE_SPINNING: case SPOSE_WALL_JUMPING: case SPOSE_SPACE_JUMPING:
    case SPOSE_SCREW_ATTACKING:
        return true;
    default:
        return false;
    }
}

int on_landing(uint32_t, int, ArmCpuState*) {
    const uint8_t pose = r8(gSamusData + kPose);
    const uint8_t from = r8(gSamusDataCopy + kPose);
    const int16_t velocity = static_cast<int16_t>(r16(gSamusDataCopy + kXVelocity));
    const uint16_t direction = r16(gSamusData + kDirection);
    if (velocity == 0 || !(r16(gButtonInput) & direction & (kKeyRight | kKeyLeft))) return 0;
    if ((velocity > 0) != ((direction & kKeyRight) != 0)) return 0;  // moving the other way
    if ((pose == SPOSE_STANDING || pose == SPOSE_LANDING) && spin_or_jump_pose(from)) {
        w8(gSamusData + kPose, SPOSE_RUNNING);
        if (r8(gSamusData + kArmCannon) == kAcdUp) w8(gSamusData + kArmCannon, kAcdDiagonalUp);
    } else if (pose == SPOSE_MORPH_BALL && from == SPOSE_MORPH_BALL_MID_AIR) {
        w8(gSamusData + kPose, SPOSE_ROLLING);
    } else {
        return 0;
    }
    w16(gSamusData + kXVelocity, static_cast<uint16_t>(velocity));
    return 0;
}

// --- Single-wall wall jump -------------------------------------------------------
int on_wall_jump_turn(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    cpu->R[15] = kWallJumpTurnDirection;  // skip only the rising check
    return 1;
}

// With Space Jump or Screw Attack, run the wall jump check as well. A fresh A
// press facing away from the wall still tries the wall jump first; any other
// fresh A press is a Space Jump, as before. Without an A press the check
// only counts the timer down and eases the drift, which the Space Jump
// branch would not have done anything with.
int on_spin_space_jump(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !(cpu->R[2] & kSmfSpaceJump) || r8(gSamusPhysics) != 0) return 0;
    const uint8_t timer = r8(gSamusData + kWalljumpTimer);
    if (timer == 0) return 0;
    const bool press_a = (r16(gChangedInput) & kKeyA) != 0;
    const bool away_from_wall =
        (r16(gSamusData + kDirection) & r16(gSamusData + kLastWallTouched)) != 0;
    if (press_a && !away_from_wall) {
        w8(gSamusData + kWalljumpTimer, static_cast<uint8_t>(timer - 1));
        return 0;  // a Space Jump
    }
    cpu->R[15] = kSpinWallJumpBlock;
    return 1;
}

// --- Zazabi ------------------------------------------------------------------------
int on_zazabi_type(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    const uint8_t type = r8(cpu->R[4] + 0x0F);
    if (type >= 0x0B && type <= 0x0E) {  // Super, Ice, Diffusion, charged Diffusion
        cpu->R[15] = kZazabiMissile;     // as the Missile: hurts unless tumbling
        return 1;
    }
    if (type >= 7 && type <= 9) {  // charged Wide / Plasma / Wave: the side parts, like Charge
        cpu->R[15] = kZazabiChargedPart;
        return 1;
    }
    if (type == 5) {  // charged Normal Beam: a single part
        cpu->R[15] = kZazabiChargedHit;
        return 1;
    }
    return 0;
}

// --- Normal Beam charge ------------------------------------------------------------
int on_no_charge_beam(uint32_t pc, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    cpu->R[15] = pc + 2;  // charge as if the Charge Beam were owned
    return 1;
}

// --- Registration ------------------------------------------------------------------
struct Hook {
    const char* id;
    uint32_t addr;
    uint16_t insn;  // the US instruction there
    bool MfQolOptions::*flag;
    GBAModFunctionEntryCallback fn;
};
const Hook kHooks[] = {
    {"mf-qol-skip-adam", kNavHandler, 0xB5F0, &MfQolOptions::skip_adam, &on_nav_handler},
    {"mf-qol-skip-adam", kNavProcessTextReturn, 0x4700, &MfQolOptions::skip_adam, &on_nav_text_return},
    {"mf-qol-morph-ball", kMorphBallGfx, 0xB510, &MfQolOptions::morph_ball_idle, &on_morph_ball_gfx},
    {"mf-qol-morph-ball", kSetPoseEnd, 0xBC10, &MfQolOptions::morph_ball_idle, &on_set_pose_end},
    {"mf-qol-charge-spin", kSpinShootingBeq, 0xD006, &MfQolOptions::charge_spin, &on_spin_shooting},
    {"mf-qol-charge-spin", kWallJumpShootingBeq, 0xD008, &MfQolOptions::charge_spin, &on_spin_shooting},
    {"mf-qol-bomb-jump", kMidAirBombBounce, 0x78D9, &MfQolOptions::bomb_jump, &on_mid_air_bomb_bounce},
    {"mf-qol-landing", kLandingTail, 0x2001, &MfQolOptions::landing_momentum, &on_landing},
    {"mf-qol-wall-jump", kWallJumpTurnCheck, 0x211C, &MfQolOptions::single_wall_jump, &on_wall_jump_turn},
    {"mf-qol-wall-jump", kSpinSpaceJumpCheck, 0x2004, &MfQolOptions::single_wall_jump, &on_spin_space_jump},
    {"mf-qol-zazabi", kZazabiType, 0x7BE0, &MfQolOptions::zazabi_weapons, &on_zazabi_type},
    {"mf-qol-beam-charge", kShootingNoChargeBeq, 0xD01A, &MfQolOptions::normal_beam_charge, &on_no_charge_beam},
    {"mf-qol-beam-charge", kNewProjectileNoChargeBeq, 0xD02D, &MfQolOptions::normal_beam_charge, &on_no_charge_beam},
    {"mf-qol-skip-monologue", kMonologueSpecialChars, 0xB570, &MfQolOptions::skip_monologue, &on_monologue_text},
};
// Each (id, address) pair is registered once; a ROM that differs at a site
// leaves that site unregistered.
bool g_registered[std::size(kHooks)] = {};

const char* const kHookIds[] = {
    "mf-qol-skip-adam", "mf-qol-morph-ball", "mf-qol-charge-spin", "mf-qol-bomb-jump",
    "mf-qol-landing", "mf-qol-wall-jump", "mf-qol-zazabi", "mf-qol-beam-charge",
    "mf-qol-skip-monologue",
};

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

}  // namespace

MfQolOptions mf_qol_read(const char* config_path) {
    MfQolOptions o;
    bool* const fields[] = {&o.skip_adam, &o.morph_ball_idle, &o.charge_spin,
                            &o.bomb_jump, &o.landing_momentum, &o.single_wall_jump,
                            &o.zazabi_weapons, &o.normal_beam_charge, &o.skip_monologue};
    if (!config_path || !config_path[0]) return o;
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
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        for (std::size_t i = 0; i < std::size(kMfQolKeys); ++i)
            if (key == kMfQolKeys[i]) *fields[i] = value == "1";
    }
    return o;
}

void mf_qol_init(const std::uint8_t* rom, std::size_t size, const MfQolOptions& options) {
    for (const char* id : kHookIds) gba_mod_set_function_hook_enabled(id, 0);
    g_opts = options;
    g_skip = g_jump = false;
    g_text_runs = 0;
    g_music_count = g_music_next = 0;
    g_nav_text_table = rom32(rom, size, kNavTextPointersLiteral) == kNavTextPointers ? kNavTextPointers : 0;
    int skipped = 0;
    for (std::size_t i = 0; i < std::size(kHooks); ++i) {
        const Hook& h = kHooks[i];
        if (rom16(rom, size, h.addr) != h.insn) {
            if (g_opts.*h.flag)
                std::fprintf(stderr, "qol: 0x%08X differs in this ROM; %s stays off\n",
                             static_cast<unsigned>(h.addr), h.id);
            g_opts.*h.flag = false;  // every site of a change must match
            ++skipped;
        }
    }
    for (std::size_t i = 0; i < std::size(kHooks); ++i) {
        const Hook& h = kHooks[i];
        if (!(g_opts.*h.flag)) continue;
        if (!g_registered[i]) {
            gba_mod_register_function_entry_plugin(h.id, h.addr, 1, h.fn);
            g_registered[i] = true;
        }
        gba_mod_set_function_hook_enabled(h.id, 1);
    }
    std::fprintf(stderr,
                 "qol: skip_adam=%d morph_ball=%d charge_spin=%d bomb_jump=%d landing=%d "
                 "wall_jump=%d zazabi=%d beam_charge=%d monologue=%d (%d sites differ)\n",
                 g_opts.skip_adam, g_opts.morph_ball_idle, g_opts.charge_spin, g_opts.bomb_jump,
                 g_opts.landing_momentum, g_opts.single_wall_jump, g_opts.zazabi_weapons,
                 g_opts.normal_beam_charge, g_opts.skip_monologue, skipped);
}
