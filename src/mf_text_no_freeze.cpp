// mf_text_no_freeze.cpp - in-memory "No Text Freeze" ROM patch.
//
// Port of the standalone Python no-text-freeze patcher. The port applies this
// to the runtime's ROM buffer when the launcher Options checkbox is on; the
// ROM file on disk is never modified. Save rooms, recharge rooms and
// story/escape scenes keep their vanilla freeze.
//
// The patch works at MessageBanner_Displaying's per-frame timer store. For
// every banner whose room slot is not in the save/recharge/escape range
// (0x0A..0x11) it stores 0 instead of 1000. Download-room messages use room
// slot 0 and are therefore unfrozen too. Tank pickups are recorded at pickup
// time so leaving during the banner cannot lose the collection.

#include "mf_text_no_freeze.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kRomBase = 0x08000000u;
constexpr std::size_t kRomBytes = 8u * 1024u * 1024u;
constexpr std::size_t kMaxRomBytes = 32u * 1024u * 1024u;

// ---------------------------------------------------------------------------
// Patch locations (Metroid Fusion USA, AMTE; same layout in MARS seeds)
// ---------------------------------------------------------------------------

constexpr std::uint32_t kCave = 0x08007DFCu;
constexpr std::uint8_t kCaveGuard[] = {
    0x00, 0xB5, 0x06, 0x48, 0x01, 0x21, 0x01, 0x70};

constexpr std::uint32_t kDisplaySite = 0x0802AB22u;
constexpr std::uint8_t kDisplayGuard[] = {
    0xFA, 0x23, 0x9B, 0x00, 0x18, 0x1C, 0x28, 0x80};

struct TimerSite {
    std::uint32_t addr;
    const char* name;
};
// Each value is the 2-byte strh instruction replaced with nop.
constexpr TimerSite kTimerSites[] = {
    {0x080212C8u, "SecurityPad_FinishedUnlocking"},
    {0x08025BF0u, "CoreXAbility_WaitingAtTarget"},
    {0x0802B384u, "DataPadSides_DownloadingData"},
    {0x0802D134u, "AtmosphericStabilizer event"},
    {0x0802DD3Eu, "BeamCoreX_FloatingAtTarget"},
    {0x08039670u, "MiscPadAfterInteraction (habitation pad)"},
    {0x08058D5Eu, "IceBeamAbilityGettingAbsorbed (100-frame freeze)"},
    {0x080641F2u, "RecoveringSuitCutscene timer 1"},
    {0x08064326u, "RecoveringSuitCutscene timer 2"},
};
constexpr std::uint8_t kTimerGuard[] = {0x08, 0x80};

constexpr std::uint32_t kMarsTankTimer = 0x0806C404u;
constexpr std::uint32_t kMarsTankGuardAddr = kMarsTankTimer - 4u;
constexpr std::uint8_t kMarsTankGuard[] = {
    0x0C, 0x20, 0xC0, 0x00, 0x08, 0x80};

// Signature the patch never changes, so an already-patched ROM is still
// recognised as MARS on a second run.
constexpr std::uint32_t kMarsMinorLocationAddr = 0x08083BD8u;
constexpr std::uint8_t kMarsMinorLocationSig[] = {
    0x04, 0x49, 0x00, 0x01, 0x09, 0x18, 0x08, 0x7A, 0x03, 0x4B,
    0x18, 0x70, 0x48, 0x79, 0xC9, 0x79, 0x50, 0xE0};

// MessageBanner_Displaying timer cave.
constexpr std::uint8_t kDisplayCaveBytes[] = {
    0x0A, 0x2C,        // cmp  r4, #0x0a
    0x05, 0xD3,        // blo  clear
    0x12, 0x2C,        // cmp  r4, #0x12
    0x03, 0xD2,        // bhs  clear
    0xFA, 0x23,        // movs r3, #0xfa
    0x9B, 0x00,        // lsls r3, r3, #2
    0x2B, 0x80,        // strh r3, [r5]      (save/recharge/escape freeze)
    0x02, 0xE0,        // b    done
    0x00, 0x23,        // clear: movs r3, #0
    0x2B, 0x80,        // strh r3, [r5]      (no movement freeze)
    0xCB, 0x80,        // strh r3, [r1, #6]  (clear MARS sprite timer, so A closes)
    0x01, 0x48,        // done: ldr r0, [pc, #4] -> 0x0802AB2B
    0x00, 0x47,        // bx   r0
    0x00, 0xBF,        // nop
    0x2B, 0xAB, 0x02, 0x08,  // MessageBanner_Displaying resume 0x0802AB2B
};

constexpr std::uint32_t kTankInitSite = 0x0802A99Eu;
constexpr std::uint8_t kTankInitGuard[] = {0x28, 0x80, 0x03, 0xE0};

constexpr std::uint32_t kCaveTank = 0x08007E2Cu;
constexpr std::uint8_t kCaveTankGuard[] = {
    0x10, 0xB5, 0x0D, 0x48, 0x03, 0x1C, 0x21, 0x33};

constexpr std::uint32_t kRoomloadHook = 0x08064C4Au;
constexpr std::uint8_t kRoomloadGuard[] = {0x50, 0x48, 0x02, 0x70};
constexpr std::uint32_t kCaveRoomload = 0x08002250u;
constexpr std::uint8_t kCaveRoomloadGuard[] = {0x00, 0xB5, 0x09, 0x06};
constexpr std::uint8_t kRoomloadCaveBytes[] = {
    0x10, 0xB5,        // push {r4, lr}
    0x08, 0x4C,        // ldr  r4, [pc, #0x20] -> 0x03004FA4
    0x20, 0x88,        // ldrh r0, [r4]
    0x00, 0x28,        // cmp  r0, #0
    0x07, 0xD0,        // beq  skip_music
    0x00, 0x21,        // movs r1, #0
    0x21, 0x80,        // strh r1, [r4]      (clear stale last-tank record)
    0x06, 0x48,        // ldr  r0, [pc, #0x18] -> CurrArea
    0x00, 0x78,        // ldrb r0, [r0]
    0x06, 0x49,        // ldr  r1, [pc, #0x18] -> DestinationRoom
    0x09, 0x78,        // ldrb r1, [r1]
    0x6F, 0xF0, 0xA1, 0xF9,  // bl   0x080715AC  SetRoomMusic
    0x00, 0x21,        // skip_music: movs r1, #0
    0x21, 0x80,        // strh r1, [r4]
    0x04, 0x48,        // ldr  r0, [pc, #0x10] -> gCollectingTank
    0x00, 0x22,        // movs r2, #0
    0x10, 0xBD,        // pop  {r4, pc}
    0xA4, 0x4F, 0x00, 0x03,  // gLastTankCollected      0x03004FA4
    0x2C, 0x00, 0x00, 0x03,  // CurrArea                0x0300002C
    0x3C, 0x4E, 0x00, 0x03,  // DestinationRoom         0x03004E3C
    0x26, 0x00, 0x00, 0x03,  // gCollectingTank         0x03000026
};

// Widescreen sprite culling: extend SpriteCheckOnScreen's horizontal draw
// distance into the margins. 0x58 is the 22px authored margin; 0xF0 covers
// the adaptive view (32px/side) plus a wide sprite's half-width so an object
// is already active when its leading edge enters the view.
constexpr std::uint32_t kSpriteCullSite = 0x0800F5D4u;
constexpr std::uint8_t kSpriteCullOriginal[] = {
    0xF8, 0x18, 0x00, 0x04, 0x00, 0x0C, 0x00, 0x99, 0xCB, 0x18,
    0x1B, 0x04, 0x61, 0x46, 0x29, 0x31, 0x09, 0x78, 0x89, 0x00,
    0x42, 0x1A, 0x12, 0x04, 0x1C, 0x0C, 0xF0, 0x27, 0xBF, 0x00,
    0xC9, 0x19, 0x40, 0x18, 0x00, 0x04, 0x00, 0x0C};
constexpr std::uint8_t kSpriteCullPatched[] = {
    0xF8, 0x18, 0x00, 0x99, 0xCB, 0x18, 0x1B, 0x04, 0x61, 0x46,
    0x29, 0x31, 0x09, 0x78, 0x89, 0x00, 0x58, 0x31, 0x42, 0x1A,
    0x12, 0x04, 0x1C, 0x0C, 0xF0, 0x27, 0xBF, 0x00, 0xC9, 0x19,
    0x40, 0x18, 0x00, 0x04, 0x00, 0x0C, 0xC0, 0x46};
constexpr std::uint8_t kSpriteCullWide[] = {
    0xF8, 0x18, 0x00, 0x99, 0xCB, 0x18, 0x1B, 0x04, 0x61, 0x46,
    0x29, 0x31, 0x09, 0x78, 0x89, 0x00, 0xF0, 0x31, 0x42, 0x1A,
    0x12, 0x04, 0x1C, 0x0C, 0xF0, 0x27, 0xBF, 0x00, 0xC9, 0x19,
    0x40, 0x18, 0x00, 0x04, 0x00, 0x0C, 0xC0, 0x46};

// Projectile despawn: ProjectileCheckOnScreen drops a projectile once it is
// more than 192px from Samus horizontally, even if the wide view still shows
// it. Raise that threshold to 320px (wider than the 304px adaptive view) so
// beam shots and missiles can cross the full authored margin instead of
// vanishing at the native edge. The y threshold stays at its stock 160px.
constexpr std::uint32_t kProjectileCullSite = 0x08081CD8u;
constexpr std::uint8_t kProjectileCullOriginal[] = {
    0xC0, 0x20, 0x80, 0x00, 0x85, 0x42, 0x02, 0xD8,
    0x80, 0x38, 0x84, 0x42, 0x01, 0xD9};
constexpr std::uint8_t kProjectileCullWide[] = {
    0xA0, 0x20, 0xC0, 0x00, 0x85, 0x42, 0x02, 0xD8,
    0x40, 0x08, 0x84, 0x42, 0x01, 0xD9};

// MARS tank pickup: keep ObtainMinorLocation, then record the tank bit and
// minimap square immediately so leaving during the banner cannot lose it.
constexpr std::uint32_t kMarsTankPickupSite = 0x0806C3D8u;
constexpr std::uint8_t kMarsTankPickupGuard[] = {
    0x17, 0xF0, 0xFE, 0xFB};  // bl ObtainMinorLocation

constexpr std::uint8_t kMarsTankCaveTemplate[] = {
    0x10, 0xB4,        // push {r4}
    0x09, 0x4C,        // ldr  r4, [pc, #0x24] -> gLastTankCollected
    0x7B, 0xF0, 0xD2, 0xFE,  // bl   0x08083BD8 ObtainMinorLocation (caller r0)
    0xA0, 0x78,        // ldrb r0, [r4, #2]  x
    0xE1, 0x78,        // ldrb r1, [r4, #3]  y
    0x00, 0x22,        // movs r2, #0
    0x64, 0xF0, 0x5D, 0xFF,  // bl   0x0806CCF8 SetTankAsCollected
    0xE1, 0x78,        // ldrb r1, [r4, #3]  y
    0xA2, 0x78,        // ldrb r2, [r4, #2]  x
    0x00, 0x20,        // movs r0, #0        CLIPDATA_AIR
    0x64, 0xF0, 0xF2, 0xFC,  // bl   0x0806C82C BgClipSetClipdataBlockValue
    0x03, 0x48,        // ldr  r0, [pc, #0xc] -> gCollectingTank
    0x00, 0x21,        // movs r1, #0
    0x01, 0x70,        // strb r1, [r0]      (clear gCollectingTank)
    0x10, 0xBC,        // pop  {r4}
    0x02, 0x48,        // ldr  r0, [pc, #8]  -> tank pickup resume
    0x00, 0x47,        // bx   r0
    0xA4, 0x4F, 0x00, 0x03,  // gLastTankCollected 0x03004FA4
    0x26, 0x00, 0x00, 0x03,  // gCollectingTank    0x03000026
    0xDD, 0xC3, 0x06, 0x08,  // tank pickup resume 0x0806C3DD
};
constexpr std::uint32_t kObtainMinorLocation = 0x08083BD8u;
constexpr std::uint32_t kSetTankAsCollected = 0x0806CCF8u;
constexpr std::uint32_t kSetClipdataBlockValue = 0x0806C82Cu;

// Vanilla tank init: finish the tank immediately. The close-time finish call
// is NOPed below, so this is the only finish.
constexpr std::uint8_t kVanillaTankCaveTemplate[] = {
    0x8C, 0xF4, 0xCA, 0xF1,  // bl   0x0806C498 FinishCollectingTank
    0x02, 0x48,        // ldr  r0, [pc, #8]  -> 0x03004FA4
    0x00, 0x21,        // movs r1, #0
    0x01, 0x80,        // strh r1, [r0]      (clear last-tank behavior)
    0x02, 0x48,        // ldr  r0, [pc, #8]  -> 0x0802A9AB
    0x00, 0x47,        // bx   r0
    0x00, 0xBF,        // nop
    0xA4, 0x4F, 0x00, 0x03,  // gLastTankCollected 0x03004FA4
    0xAB, 0xA9, 0x02, 0x08,  // MessageBanner_Init epilogue 0x0802A9AB
};
constexpr std::uint32_t kFinishCollectingTank = 0x0806C498u;

constexpr std::uint32_t kMarsRemovalCallSite = 0x0802ABB0u;
constexpr std::uint32_t kVanillaRemovalCallSite = 0x0802ABBCu;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

template <typename Container>
bool matches(const std::vector<std::uint8_t>& rom, std::uint32_t addr,
             const Container& want) {
    const std::size_t off = static_cast<std::size_t>(addr - kRomBase);
    const std::size_t n = std::size(want);
    return off + n <= rom.size() &&
           std::equal(std::data(want), std::data(want) + n, rom.begin() + off);
}

template <typename Container>
void put(std::vector<std::uint8_t>& rom, std::uint32_t addr,
         const Container& data) {
    const std::size_t off = static_cast<std::size_t>(addr - kRomBase);
    const std::size_t n = std::size(data);
    std::copy(std::data(data), std::data(data) + n, rom.begin() + off);
}

void put_zero(std::vector<std::uint8_t>& rom, std::uint32_t addr,
              std::size_t count) {
    const std::size_t off = static_cast<std::size_t>(addr - kRomBase);
    std::fill(rom.begin() + off, rom.begin() + off + count, 0u);
}

std::array<std::uint8_t, 4> thumb_bl(std::uint32_t src, std::uint32_t dst) {
    const std::int32_t offset =
        static_cast<std::int32_t>(dst) - static_cast<std::int32_t>(src + 4u);
    const std::uint32_t u = static_cast<std::uint32_t>(offset);
    const unsigned s = (u >> 24) & 1u;
    const unsigned i1 = (u >> 23) & 1u;
    const unsigned i2 = (u >> 22) & 1u;
    const unsigned j1 = (i1 ^ s) ? 0u : 1u;
    const unsigned j2 = (i2 ^ s) ? 0u : 1u;
    const unsigned imm10 = (u >> 12) & 0x3FFu;
    const unsigned imm11 = (u >> 1) & 0x7FFu;
    const std::uint16_t hw1 =
        static_cast<std::uint16_t>(0xF000u | (s << 10) | imm10);
    const std::uint16_t hw2 = static_cast<std::uint16_t>(
        0xD000u | (j1 << 13) | (j2 << 11) | imm11);
    return {static_cast<std::uint8_t>(hw1 & 0xFF),
            static_cast<std::uint8_t>(hw1 >> 8),
            static_cast<std::uint8_t>(hw2 & 0xFF),
            static_cast<std::uint8_t>(hw2 >> 8)};
}

// Thumb-2 BL is a pair of halfwords: 11110 S imm10 / 11 J1 1 J2 imm11.
bool is_thumb_bl(const std::array<std::uint8_t, 4>& raw) {
    const std::uint16_t hw1 =
        static_cast<std::uint16_t>(raw[0] | (raw[1] << 8));
    const std::uint16_t hw2 =
        static_cast<std::uint16_t>(raw[2] | (raw[3] << 8));
    return (hw1 & 0xF800u) == 0xF000u && (hw2 & 0xD000u) == 0xD000u;
}

std::uint32_t thumb_bl_target(std::uint32_t src,
                              const std::array<std::uint8_t, 4>& raw) {
    const std::uint16_t hw1 =
        static_cast<std::uint16_t>(raw[0] | (raw[1] << 8));
    const std::uint16_t hw2 =
        static_cast<std::uint16_t>(raw[2] | (raw[3] << 8));
    const std::uint32_t s = (hw1 >> 10) & 1u;
    const std::uint32_t imm10 = hw1 & 0x3FFu;
    const std::uint32_t j1 = (hw2 >> 13) & 1u;
    const std::uint32_t j2 = (hw2 >> 11) & 1u;
    const std::uint32_t imm11 = hw2 & 0x7FFu;
    const std::uint32_t i1 = (j1 ^ s) ? 0u : 1u;
    const std::uint32_t i2 = (j2 ^ s) ? 0u : 1u;
    std::uint32_t offset = (s << 24) | (i1 << 23) | (i2 << 22) |
                           (imm10 << 12) | (imm11 << 1);
    if (s) offset |= 0xFE000000u;  // sign-extend the 25-bit displacement
    return src + 4u + offset;
}

bool in_rom(std::uint32_t addr, std::size_t size) {
    return addr >= kRomBase &&
           static_cast<std::size_t>(addr - kRomBase) + 2u <= size;
}

// The no-freeze patcher has shipped with different SpriteCheckOnScreen
// margins (0x58 in this port and Randovania's "No Text Freeze" output, 0x80
// in some external builds, 0xF0 for the adaptive view). They all produce the
// same instruction sequence with only the `adds r1, #imm` byte differing, so
// accept any of them as already extended instead of rejecting the ROM.
bool sprite_cull_extended(const std::vector<std::uint8_t>& rom) {
    constexpr std::size_t kMarginByte = 16;
    const std::size_t off = kSpriteCullSite - kRomBase;
    if (off + std::size(kSpriteCullPatched) > rom.size()) return false;
    for (std::size_t i = 0; i < std::size(kSpriteCullPatched); ++i) {
        if (i == kMarginByte) continue;
        if (rom[off + i] != kSpriteCullPatched[i]) return false;
    }
    return true;
}

std::vector<std::uint8_t> build_mars_tank_cave(std::uint32_t addr) {
    std::vector<std::uint8_t> blob(std::begin(kMarsTankCaveTemplate),
                                   std::end(kMarsTankCaveTemplate));
    struct Bl { std::size_t off; std::uint32_t target; };
    constexpr Bl bls[] = {
        {0x04, kObtainMinorLocation},
        {0x0E, kSetTankAsCollected},
        {0x18, kSetClipdataBlockValue},
    };
    for (const Bl& bl : bls) {
        const auto encoded = thumb_bl(addr + static_cast<std::uint32_t>(bl.off),
                                      bl.target);
        std::copy(encoded.begin(), encoded.end(), blob.begin() + bl.off);
    }
    return blob;
}

std::vector<std::uint8_t> build_vanilla_tank_cave(std::uint32_t addr) {
    std::vector<std::uint8_t> blob(std::begin(kVanillaTankCaveTemplate),
                                   std::end(kVanillaTankCaveTemplate));
    const auto encoded = thumb_bl(addr, kFinishCollectingTank);
    std::copy(encoded.begin(), encoded.end(), blob.begin());
    return blob;
}

bool detect_mars(const std::vector<std::uint8_t>& rom) {
    if (matches(rom, kMarsTankGuardAddr, kMarsTankGuard)) return true;
    return matches(rom, kMarsMinorLocationAddr, kMarsMinorLocationSig);
}

// ---------------------------------------------------------------------------
// ROM patch
// ---------------------------------------------------------------------------

struct PatchResult {
    std::vector<std::uint8_t> bytes;
    bool already = false;
};

bool patch_rom(const std::vector<std::uint8_t>& src, bool mars,
               PatchResult* out, std::string* error) {
    const auto fail = [&](std::string text) {
        if (error) *error = std::move(text);
        return false;
    };

    // Hacks of the USA game may be expanded up to 32 MiB; every site below is
    // in the first 8 MiB and checked before it is changed.
    if (src.size() < kRomBytes || src.size() > kMaxRomBytes)
        return fail("not a supported GBA ROM size");
    if (src[0xAC] != 'A' || src[0xAD] != 'M' || src[0xAE] != 'T' ||
        src[0xAF] != 'E')
        return fail("this is not Metroid Fusion (USA): missing AMTE code");

    std::vector<std::uint8_t> tank_cave =
        mars ? build_mars_tank_cave(kCaveTank)
             : build_vanilla_tank_cave(kCaveTank);
    const std::uint32_t tank_site = mars ? kMarsTankPickupSite : kTankInitSite;
    const bool tank_guard_matches =
        mars ? matches(src, kMarsTankPickupSite, kMarsTankPickupGuard)
             : matches(src, kTankInitSite, kTankInitGuard);

    const auto read_bl_at = [&](std::uint32_t addr) {
        std::array<std::uint8_t, 4> value{};
        const std::size_t off = addr - kRomBase;
        std::copy_n(src.begin() + off, 4, value.begin());
        return value;
    };
    // MARS relocates the MessageBanner_RemovalInit finish helper
    // (@MessageBoxClosingHijack) whenever its injected code layout changes
    // (the 0.19 music/SFX shuffle release moved it from 0x08104D6A to
    // 0x08087D00), so recognise the MARS call by its Thumb BL encoding and a
    // target inside the ROM instead of a fixed helper address. The patch
    // leaves this call untouched.
    const auto mars_removal_bl = read_bl_at(kMarsRemovalCallSite);
    const bool removal_is_mars =
        is_thumb_bl(mars_removal_bl) &&
        in_rom(thumb_bl_target(kMarsRemovalCallSite, mars_removal_bl),
               src.size());
    const bool removal_is_vanilla =
        read_bl_at(kVanillaRemovalCallSite) == thumb_bl(kVanillaRemovalCallSite, kFinishCollectingTank);

    const auto display_bl = thumb_bl(kDisplaySite, kCave);
    const auto tank_bl = thumb_bl(tank_site, kCaveTank);
    const auto roomload_bl = thumb_bl(kRoomloadHook, kCaveRoomload);
    const std::size_t tank_init_off = kTankInitSite - kRomBase;
    const bool tank_init_cleared =
        src[tank_init_off] == 0 && src[tank_init_off + 1] == 0;

    // Already patched?
    if (matches(src, kDisplaySite, display_bl) &&
        matches(src, kCave, kDisplayCaveBytes) &&
        matches(src, tank_site, tank_bl) &&
        matches(src, kCaveTank, tank_cave) &&
        sprite_cull_extended(src) &&
        (!mars || (matches(src, kRoomloadHook, roomload_bl) &&
                   matches(src, kCaveRoomload, kRoomloadCaveBytes))) &&
        (!mars || tank_init_cleared)) {
        out->bytes = src;
        out->already = true;
        return true;
    }

    // Validate every write site before touching anything.
    if (!matches(src, kDisplaySite, kDisplayGuard))
        return fail("unsupported ROM: message-banner timer store does not match "
                    "at 0x0802AB22");
    if (!tank_guard_matches)
        return fail(mars ? "unsupported ROM: MARS tank pickup site does not match "
                           "at 0x0806C3D8"
                         : "unsupported ROM: vanilla tank init site does not "
                           "match at 0x0802A99E");
    const bool sprite_already = sprite_cull_extended(src);
    if (!sprite_already &&
        !matches(src, kSpriteCullSite, kSpriteCullOriginal))
        return fail("unsupported ROM: sprite culling code does not match at "
                    "0x0800F5D4");
    if (mars && !matches(src, kTankInitSite, kTankInitGuard))
        return fail("unsupported ROM: MessageBanner_Init tank branch does not "
                    "match at 0x0802A99E");
    if (!removal_is_mars && !removal_is_vanilla)
        return fail("unsupported ROM: MessageBanner_RemovalInit finish call does "
                    "not match at 0x0802ABB0 or 0x0802ABBC");
    if (mars && !removal_is_mars)
        return fail("MARS tank finish helper call does not match at 0x0802ABB0");
    if (!mars && !removal_is_vanilla)
        return fail("vanilla tank finish call layout does not match");

    for (const TimerSite& site : kTimerSites) {
        if (!matches(src, site.addr, kTimerGuard))
            return fail(std::string("unsupported ROM: expected freeze store for ") +
                        site.name);
    }
    if (mars && !matches(src, kMarsTankGuardAddr, kMarsTankGuard))
        return fail("MARS tank-pickup timer pattern does not match");

    if (!matches(src, kCave, kCaveGuard))
        return fail("unexpected code at the display cave site 0x08007DFC");
    if (!matches(src, kCaveTank, kCaveTankGuard))
        return fail("unexpected code at the tank cave site 0x08007E2C");
    if (mars) {
        if (!matches(src, kRoomloadHook, kRoomloadGuard))
            return fail("unexpected code at the room-load hook 0x08064C4A");
        if (!matches(src, kCaveRoomload, kCaveRoomloadGuard))
            return fail("unexpected code at the room-load cave 0x08002250");
    }

    std::vector<std::uint8_t> rom = src;

    // 0. Extend the guest's sprite culling to the widescreen margins.
    if (!sprite_already) put(rom, kSpriteCullSite, kSpriteCullPatched);

    // 1. Conditional per-frame timer store.
    {
        const auto bl = thumb_bl(kDisplaySite, kCave);
        std::array<std::uint8_t, 8> site{};
        std::copy(bl.begin(), bl.end(), site.begin());
        put(rom, kDisplaySite, site);
    }

    // 2. Record tank/major-item collection before the player can leave.
    put(rom, tank_site, tank_bl);
    put(rom, kCaveTank, tank_cave);
    if (mars) {
        put_zero(rom, kTankInitSite, 2);
        put(rom, kRoomloadHook, roomload_bl);
        put(rom, kCaveRoomload, kRoomloadCaveBytes);
    }
    // Vanilla: the init cave already finished the tank, so skip the second
    // finish call in MessageBanner_RemovalInit.
    if (removal_is_vanilla) put_zero(rom, kVanillaRemovalCallSite, 4);

    // 3. Remove the direct freeze stores for unfrozen popups.
    for (const TimerSite& site : kTimerSites) put_zero(rom, site.addr, 2);

    // 4. MARS tank pickup timer.
    if (mars) put_zero(rom, kMarsTankTimer, 2);

    // 5. Display cave + literals.
    put(rom, kCave, kDisplayCaveBytes);

    out->bytes = std::move(rom);
    out->already = false;
    return true;
}

}  // namespace

bool mf_apply_text_no_freeze(std::uint8_t* rom, std::size_t size,
                             std::string* error) {
    if (!rom || size < kRomBytes || size > kMaxRomBytes) {
        if (error) *error = "not a supported GBA ROM size";
        return false;
    }
    std::vector<std::uint8_t> src(rom, rom + size);
    const bool mars = detect_mars(src);
    PatchResult result;
    if (!patch_rom(src, mars, &result, error)) return false;
    if (!result.already)
        std::copy(result.bytes.begin(), result.bytes.end(), rom);
    return true;
}

bool mf_apply_wide_sprite_cull(std::uint8_t* rom, std::size_t size,
                               std::string* error) {
    if (!rom || size < kRomBytes || size > kMaxRomBytes) {
        if (error) *error = "not a supported GBA ROM size";
        return false;
    }
    std::vector<std::uint8_t> src(rom, rom + size);
    const bool sprite_wide = matches(src, kSpriteCullSite, kSpriteCullWide);
    const bool projectile_wide =
        matches(src, kProjectileCullSite, kProjectileCullWide);
    if (sprite_wide && projectile_wide) return true;

    if (!sprite_wide) {
        if (!matches(src, kSpriteCullSite, kSpriteCullPatched) &&
            !matches(src, kSpriteCullSite, kSpriteCullOriginal)) {
            if (error)
                *error = "unrecognized SpriteCheckOnScreen code at 0x0800F5D4";
            return false;
        }
        const std::size_t off = kSpriteCullSite - kRomBase;
        std::copy(std::begin(kSpriteCullWide), std::end(kSpriteCullWide),
                  rom + off);
    }
    if (!projectile_wide) {
        if (!matches(src, kProjectileCullSite, kProjectileCullOriginal)) {
            if (error)
                *error =
                    "unrecognized ProjectileCheckOnScreen code at 0x08081CD8";
            return false;
        }
        const std::size_t off = kProjectileCullSite - kRomBase;
        std::copy(std::begin(kProjectileCullWide),
                  std::end(kProjectileCullWide), rom + off);
    }
    return true;
}
