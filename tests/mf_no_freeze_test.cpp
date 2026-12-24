// mf_no_freeze_test - "No item/event freeze" ROM patch layout detection.
//
// The patch is applied in memory to retail, AMTE hacks and MARS randomizer
// ROMs. MARS moves its MessageBanner_RemovalInit finish helper whenever its
// injected code layout changes (the 0.19 music/SFX shuffle release moved it
// from 0x08104D6A to 0x08087D00), so these synthetic fixtures carry the guard
// bytes of each supported layout and check that a relocated helper is still
// accepted while unrecognised layouts are still rejected.

#include "mf_text_no_freeze.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    std::exit(1); \
} } while (0)

constexpr std::uint32_t kBase = 0x08000000u;
constexpr std::size_t kSize = 8u * 1024u * 1024u;

constexpr std::uint32_t kDisplaySite = 0x0802AB22u;
constexpr std::uint32_t kDisplayCave = 0x08007DFCu;
constexpr std::uint32_t kCaveTank = 0x08007E2Cu;
constexpr std::uint32_t kTankInitSite = 0x0802A99Eu;
constexpr std::uint32_t kMarsTankPickupSite = 0x0806C3D8u;
constexpr std::uint32_t kMarsTankTimer = 0x0806C404u;
constexpr std::uint32_t kMarsRemovalCallSite = 0x0802ABB0u;
constexpr std::uint32_t kVanillaRemovalCallSite = 0x0802ABBCu;
constexpr std::uint32_t kRoomloadHook = 0x08064C4Au;
constexpr std::uint32_t kCaveRoomload = 0x08002250u;
constexpr std::uint32_t kSpriteCullSite = 0x0800F5D4u;
constexpr std::uint32_t kFinishCollectingTank = 0x0806C498u;
constexpr std::uint32_t kMarsMinorLocation = 0x08083BD8u;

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

void put(std::vector<std::uint8_t>& rom, std::uint32_t addr,
         const std::uint8_t* data, std::size_t n) {
    std::memcpy(rom.data() + (addr - kBase), data, n);
}

template <std::size_t N>
void put(std::vector<std::uint8_t>& rom, std::uint32_t addr,
         const std::uint8_t (&data)[N]) {
    put(rom, addr, data, N);
}

void put_bl(std::vector<std::uint8_t>& rom, std::uint32_t src,
            std::uint32_t dst) {
    const auto bl = thumb_bl(src, dst);
    put(rom, src, bl.data(), bl.size());
}

std::uint8_t byte_at(const std::vector<std::uint8_t>& rom, std::uint32_t addr) {
    return rom[addr - kBase];
}

bool bytes_at(const std::vector<std::uint8_t>& rom, std::uint32_t addr,
              const std::uint8_t* data, std::size_t n) {
    return std::memcmp(rom.data() + (addr - kBase), data, n) == 0;
}

bool bl_at(const std::vector<std::uint8_t>& rom, std::uint32_t src,
           std::uint32_t dst) {
    const auto bl = thumb_bl(src, dst);
    return bytes_at(rom, src, bl.data(), bl.size());
}

constexpr std::uint8_t kDisplayGuard[] = {
    0xFA, 0x23, 0x9B, 0x00, 0x18, 0x1C, 0x28, 0x80};
constexpr std::uint8_t kTankInitGuard[] = {0x28, 0x80, 0x03, 0xE0};
constexpr std::uint8_t kMarsTankGuard[] = {
    0x0C, 0x20, 0xC0, 0x00, 0x08, 0x80};
constexpr std::uint8_t kMarsTankPickupGuard[] = {
    0x17, 0xF0, 0xFE, 0xFB};
constexpr std::uint8_t kMarsMinorLocationSig[] = {
    0x04, 0x49, 0x00, 0x01, 0x09, 0x18, 0x08, 0x7A, 0x03, 0x4B,
    0x18, 0x70, 0x48, 0x79, 0xC9, 0x79, 0x50, 0xE0};
constexpr std::uint8_t kCaveGuard[] = {
    0x00, 0xB5, 0x06, 0x48, 0x01, 0x21, 0x01, 0x70};
constexpr std::uint8_t kCaveTankGuard[] = {
    0x10, 0xB5, 0x0D, 0x48, 0x03, 0x1C, 0x21, 0x33};
constexpr std::uint8_t kRoomloadGuard[] = {0x50, 0x48, 0x02, 0x70};
constexpr std::uint8_t kCaveRoomloadGuard[] = {0x00, 0xB5, 0x09, 0x06};
constexpr std::uint8_t kTimerGuard[] = {0x08, 0x80};
constexpr std::uint8_t kSpriteCullOriginal[] = {
    0xF8, 0x18, 0x00, 0x04, 0x00, 0x0C, 0x00, 0x99, 0xCB, 0x18,
    0x1B, 0x04, 0x61, 0x46, 0x29, 0x31, 0x09, 0x78, 0x89, 0x00,
    0x42, 0x1A, 0x12, 0x04, 0x1C, 0x0C, 0xF0, 0x27, 0xBF, 0x00,
    0xC9, 0x19, 0x40, 0x18, 0x00, 0x04, 0x00, 0x0C};
constexpr std::uint32_t kTimerSites[] = {
    0x080212C8u, 0x08025BF0u, 0x0802B384u, 0x0802D134u, 0x0802DD3Eu,
    0x08039670u, 0x08058D5Eu, 0x080641F2u, 0x08064326u};

std::vector<std::uint8_t> base_rom() {
    std::vector<std::uint8_t> rom(kSize, 0xFF);
    const std::uint8_t header[] = {'A', 'M', 'T', 'E'};
    put(rom, kBase + 0xAC, header, 4);
    put(rom, kDisplaySite, kDisplayGuard);
    put(rom, kTankInitSite, kTankInitGuard);
    put(rom, kSpriteCullSite, kSpriteCullOriginal);
    put(rom, kDisplayCave, kCaveGuard);
    put(rom, kCaveTank, kCaveTankGuard);
    for (std::uint32_t site : kTimerSites) put(rom, site, kTimerGuard);
    return rom;
}

std::vector<std::uint8_t> mars_rom(std::uint32_t helper) {
    auto rom = base_rom();
    put(rom, kMarsTankPickupSite, kMarsTankPickupGuard);
    put(rom, kMarsTankTimer - 4u, kMarsTankGuard);
    put(rom, kMarsMinorLocation, kMarsMinorLocationSig);
    put(rom, kRoomloadHook, kRoomloadGuard);
    put(rom, kCaveRoomload, kCaveRoomloadGuard);
    put_bl(rom, kMarsRemovalCallSite, helper);
    const std::uint8_t helper_code[] = {0x00, 0xB5, 0x00, 0xBD};
    put(rom, helper, helper_code, 4);
    return rom;
}

void check_mars_patched(const std::vector<std::uint8_t>& rom) {
    CHECK(bl_at(rom, kDisplaySite, kDisplayCave));
    CHECK(bl_at(rom, kMarsTankPickupSite, kCaveTank));
    CHECK(byte_at(rom, kTankInitSite) == 0 &&
          byte_at(rom, kTankInitSite + 1) == 0);
    CHECK(byte_at(rom, kMarsTankTimer) == 0 &&
          byte_at(rom, kMarsTankTimer + 1) == 0);
    CHECK(bl_at(rom, kRoomloadHook, kCaveRoomload));
    for (std::uint32_t site : kTimerSites) {
        CHECK(byte_at(rom, site) == 0 && byte_at(rom, site + 1) == 0);
    }
    CHECK(byte_at(rom, kSpriteCullSite + 16) == 0x58);
}

void check_vanilla_patched(const std::vector<std::uint8_t>& rom) {
    CHECK(bl_at(rom, kDisplaySite, kDisplayCave));
    CHECK(bl_at(rom, kTankInitSite, kCaveTank));
    for (std::uint32_t i = 0; i < 4; ++i)
        CHECK(byte_at(rom, kVanillaRemovalCallSite + i) == 0);
    CHECK(bl_at(rom, kCaveTank, kFinishCollectingTank));
    const std::uint8_t finish_tail[] = {
        0x02, 0x48, 0x00, 0x21, 0x01, 0x80, 0x02, 0x48,
        0x00, 0x47, 0x00, 0xBF};
    CHECK(bytes_at(rom, kCaveTank + 4, finish_tail, sizeof(finish_tail)));
    for (std::uint32_t site : kTimerSites) {
        CHECK(byte_at(rom, site) == 0 && byte_at(rom, site + 1) == 0);
    }
    CHECK(byte_at(rom, kRoomloadHook) == 0xFF);  // MARS-only hook left alone
    CHECK(byte_at(rom, kSpriteCullSite + 16) == 0x58);
}

void test_mars_layout(std::uint32_t helper) {
    auto rom = mars_rom(helper);
    std::string error;
    CHECK(mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
    CHECK(error.empty());
    check_mars_patched(rom);
    // The relocated finish helper is called as-is and must not be touched.
    CHECK(byte_at(rom, helper) == 0x00 && byte_at(rom, helper + 1) == 0xB5);
    const auto once = rom;
    CHECK(mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
    CHECK(error.empty());
    CHECK(rom == once);  // already patched: recognised and left unchanged
}

void test_vanilla_layout() {
    auto rom = base_rom();
    put_bl(rom, kVanillaRemovalCallSite, kFinishCollectingTank);
    const std::uint8_t pre[] = {0x10, 0x1C, 0x12, 0x38};
    put(rom, kMarsRemovalCallSite, pre, 4);
    std::string error;
    CHECK(mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
    CHECK(error.empty());
    check_vanilla_patched(rom);
    const auto once = rom;
    CHECK(mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
    CHECK(error.empty());
    CHECK(rom == once);
}

void test_rejects_unrecognized_layout() {
    // MARS guards without a BL at the removal site (e.g. a hybrid layout).
    {
        auto rom = mars_rom(0x08087D00u);
        const std::uint8_t nop[] = {0x00, 0xBF, 0x00, 0xBF};
        put(rom, kMarsRemovalCallSite, nop, 4);
        std::string error;
        CHECK(!mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
        CHECK(error.find("0x0802ABB0") != std::string::npos);
    }
    // A BL whose target falls outside the 8 MiB image.
    {
        auto rom = mars_rom(0x08087D00u);
        put_bl(rom, kMarsRemovalCallSite, 0x08800010u);
        std::string error;
        CHECK(!mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
        CHECK(error.find("0x0802ABB0") != std::string::npos);
    }
    // Vanilla ROM whose finish call moved.
    {
        auto rom = base_rom();
        const std::uint8_t nop[] = {0x00, 0xBF, 0x00, 0xBF};
        put(rom, kVanillaRemovalCallSite, nop, 4);
        std::string error;
        CHECK(!mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
        CHECK(!error.empty());
    }
    // Not an AMTE image.
    {
        auto rom = mars_rom(0x08087D00u);
        rom[0xAC] = 'X';
        std::string error;
        CHECK(!mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
        CHECK(error.find("AMTE") != std::string::npos);
    }
}

void test_external_sprite_margin_is_already_patched() {
    for (std::uint8_t margin : {std::uint8_t{0x80}, std::uint8_t{0xF0}}) {
        auto rom = mars_rom(0x08087D00u);
        CHECK(mf_apply_text_no_freeze(rom.data(), rom.size(), nullptr));
        rom[kSpriteCullSite - kBase + 16] = margin;
        const auto once = rom;
        std::string error;
        CHECK(mf_apply_text_no_freeze(rom.data(), rom.size(), &error));
        CHECK(error.empty());
        CHECK(rom == once);  // recognised as already patched, left as-is
    }
}

}  // namespace

int main() {
    test_mars_layout(0x08104D6Au);  // MARS <= 0.18 finish helper
    test_mars_layout(0x08087D00u);  // MARS 0.19 (music/SFX shuffle) helper
    test_mars_layout(0x08010000u);  // relocated below the call site (negative BL)
    test_vanilla_layout();
    test_rejects_unrecognized_layout();
    test_external_sprite_margin_is_already_patched();
    std::printf("mf_no_freeze_tests: ok\n");
    return 0;
}
