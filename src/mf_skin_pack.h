#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

class MfSkinPack {
public:
    static constexpr std::size_t max_bytes = 4 * 1024 * 1024;
    static constexpr std::uint32_t palette_key = 0x80000000u;
    static constexpr unsigned max_scale = 4;
    static constexpr unsigned max_sprites = 1024;   // was 512 before MFS4 missile variants
    static constexpr unsigned max_sprite_dim = 256;
    static constexpr unsigned max_bindings = 4096;
    static constexpr std::uint8_t flag_hide_arm_cannon = 4;
    // MFS4 flag bit 3: while missiles are armed, draw the game's (open) arm
    // cannon over the art anyway, for art whose closed cannon lines up with
    // the game's.
    static constexpr std::uint8_t flag_armed_cannon = 8;
    // MFS4 flag bit 4: a missile-mode variant. It shares its frame key with a
    // plain binding and is drawn instead of it while missiles are armed (art
    // with the cannon drawn open).
    static constexpr std::uint8_t flag_armed_variant = 16;

    struct ResolvedFrame {
        const std::uint8_t* pixels_4bpp = nullptr;
        std::uint16_t width = 0;
        std::uint16_t height = 0;
        std::int16_t offset_x = 0;
        std::int16_t offset_y = 0;
        bool hflip = false;
        bool vflip = false;
        // MFS4 flag bit 2: also blank the arm-cannon layer (OBJ tiles 64-79
        // and 96-111), for art that draws its own cannon and effects.
        bool hide_arm_cannon = false;
        bool armed_cannon = false;   // flag_armed_cannon
        std::uint8_t replace_tile_end = 64;
    };

    bool load(std::string_view bytes);
    const std::uint8_t* find(std::uint32_t key) const;
    const std::uint8_t* find_1x(std::uint32_t key) const;
    // MFS4 bindings can also name the frame's body and legs graphics (the
    // ROM offsets Fusion stores in gSamusGraphicsInfo), because several
    // animation frames share one OAM layout but draw different art. Zero
    // means "any". The most specific binding wins.
    // With `armed` (missiles armed) a flag_armed_variant binding wins over the
    // plain one at each step.
    bool find_frame(std::uint32_t oam_offset, ResolvedFrame& out,
                    std::uint32_t body_gfx = 0, std::uint32_t legs_gfx = 0,
                    bool armed = false) const;
    unsigned scale() const { return scale_; }
    std::size_t tile_byte_size() const { return 32u * scale_ * scale_; }
    bool has_frames() const { return !bindings_.empty(); }
    bool empty() const { return records_.empty() && bindings_.empty(); }

private:
    struct Record {
        std::uint32_t key = 0;
        std::size_t data_offset = 0;
        std::size_t data_size = 0;
        std::size_t fallback_1x_offset = 0; // valid for non-palette records when scale_ > 1
    };
    struct FullSprite {
        std::uint16_t width = 0;
        std::uint16_t height = 0;
        std::size_t data_offset = 0;
    };
    struct FrameBinding {
        std::uint32_t oam_offset = 0;
        std::uint32_t body_gfx = 0;
        std::uint32_t legs_gfx = 0;
        std::uint16_t sprite_id = 0;
        std::int16_t offset_x = 0;
        std::int16_t offset_y = 0;
        std::uint8_t flags = 0;
        std::uint8_t replace_tile_end = 64;
    };
    unsigned scale_ = 1;
    std::vector<Record> records_;
    std::vector<std::uint8_t> blob_;
    std::vector<std::uint8_t> fallback_1x_;
    std::vector<FullSprite> sprites_;
    std::vector<std::uint8_t> sprite_blob_;
    std::vector<FrameBinding> bindings_;
};

void mf_load_local_skin(const std::filesystem::path& path);
const std::string& mf_local_skin_bytes();
const MfSkinPack& mf_local_skin();
const MfSkinPack& mf_peer_skin(unsigned seat);

// The SA-X enemy's own pack (sax.mfs next to the EXE): a full-body pack drawn
// over the SA-X, or just colours. Without one the SA-X is drawn as the
// cartridge Samus (mf_sax_cartridge_frame) in the SA-X suit colours.
void mf_load_local_sax_skin(const std::filesystem::path& path);
const MfSkinPack& mf_local_sax_skin();

// One SA-X body frame (ROM offsets of its OAM list and top-gfx data, as in
// gSaXData +0x20 / +0x14) and the Samus frame drawn in its place.
struct MfSaxFrameMap {
    std::uint32_t sax_oam, sax_gfx;
    std::uint32_t samus_oam, samus_body, samus_legs;
    std::int8_t dx, dy;   // GBA pixels from the SA-X origin to the Samus one
    std::uint8_t flags;   // mf_sax_frame_armed, mf_sax_frame_no_cannon
    // The Samus arm cannon drawn with that frame (arm_oam 0: none): its OAM
    // list and top/bottom graphics, plain and with missiles armed.
    std::uint32_t arm_oam, arm_top, arm_bottom, arm_top_armed, arm_bottom_armed;
};
inline constexpr std::uint8_t mf_sax_frame_armed = 1;
inline constexpr std::uint8_t mf_sax_frame_no_cannon = 2;
const MfSaxFrameMap* mf_sax_frame_map(std::uint32_t sax_oam, std::uint32_t sax_gfx);

// The art `pack` gives one SA-X frame: a binding keyed by the SA-X frame itself
// (oam = its OAM list, body = its top gfx), else the matching Samus frame when
// that art draws its own arm cannon (the SA-X has no separate cannon layer).
// `offset_x`/`offset_y` in the result are relative to the SA-X's OAM origin.
bool mf_sax_resolve_frame(const MfSkinPack& pack, std::uint32_t sax_oam,
                          std::uint32_t sax_gfx, bool armed,
                          MfSkinPack::ResolvedFrame& out);
// The cartridge Samus frame one SA-X frame is drawn as when no pack art
// covers it: body, legs and arm cannon from `rom` (the USA layout) at 1x,
// offsets relative to the SA-X's OAM origin. False for SA-X frames with no
// Samus counterpart (they keep the SA-X's own sprite).
bool mf_sax_cartridge_frame(const std::uint8_t* rom, std::size_t rom_size,
                            std::uint32_t sax_oam, std::uint32_t sax_gfx,
                            MfSkinPack::ResolvedFrame& out);

// Samus's front-facing elevator frame (SPOSE_USING_ELEVATOR frame 2): the
// roaming SA-X's elevator ride draws this in place of the side-facing
// standing frame the game's SA-X poses give it. The pack form is the
// binding the SA-X pack carries for that Samus frame; the baked form is
// the same frame from the author's sprite pack (mf_sax_elevator_art.inc),
// used when no SA-X pack provides it. Neither carries the pad (in game
// it rides in Samus's arm-cannon slot); mf_skin composites it under the
// feet. Offsets are relative to the sprite origin, which the elevator
// frame shares with the standing frames it replaces.
bool mf_sax_pack_elevator_frame(const MfSkinPack& pack,
                                MfSkinPack::ResolvedFrame& out);
bool mf_sax_pack_has_elevator_frame(const MfSkinPack& pack);
bool mf_sax_cartridge_elevator_frame(const std::uint8_t* rom,
                                     std::size_t rom_size,
                                     MfSkinPack::ResolvedFrame& out);
// The front-facing elevator frame baked in from the author's sprite
// pack (src/mf_sax_elevator_art.inc), for SA-X rides when the installed
// SA-X pack has no elevator frame of its own. `scale` receives the
// art's pixels per GBA pixel.
bool mf_sax_baked_elevator_frame(MfSkinPack::ResolvedFrame& out, unsigned& scale);
// The elevator pad's native 32x8 pixels (4bpp, stride 16), from the
// arm-cannon elevator graphics the game draws Samus's ride pad with.
bool mf_sax_elevator_pad_pixels(const std::uint8_t* rom, std::size_t rom_size,
                                std::vector<std::uint8_t>& pixels);
void mf_set_peer_skin(unsigned seat, MfSkinPack pack);
void mf_clear_peer_skins();
