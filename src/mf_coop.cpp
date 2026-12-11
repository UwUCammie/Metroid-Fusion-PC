#include "mf_coop.h"
#include "mf_lighting.h"
#include "mf_music.h"
#include "mf_options.h"
#include "mf_quit.h"
#include "mf_skin.h"
#include "mf_skin_pack.h"
#include "mf_hooks.h"
#include "mf_text_no_freeze.h"
#include "mf_widescreen.h"
#include "gba_audio.h"
#include "gba_ppu.h"
#include "runtime_bus_bridge.h"
#include "../gbarecomp/src/gba/sha1.h"
#include "multiplayer_launch.h"
#include "multiplayer_session.h"

namespace gbarecomp_seam { bool mf_local_coop_active(); }

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <span>
#include <stdexcept>
#include <string>
#include <cstring>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace {
using gba::GbaBus;
using gbarecomp::GbaMultiplayerSession;
using Byte = std::uint8_t;
using Word = std::uint16_t;

// AMTE USA RAM layout, with separate progress handling for the MARS patch.
constexpr unsigned samus_on_top_offset = 0x001a;
constexpr unsigned area_offset = 0x002c;
constexpr unsigned room_offset = 0x002d;
constexpr unsigned minimap_x_offset = 0x0031;
constexpr unsigned minimap_y_offset = 0x0032;
constexpr unsigned spriteset_offset = 0x0052;
constexpr unsigned disable_soft_reset_offset = 0x0025;
constexpr unsigned sprites_offset = 0x0140;
constexpr unsigned sprite_size = 56;
constexpr unsigned sprite_count = 24;
constexpr unsigned subsprite_data1_offset = 0x0784;
constexpr unsigned subsprite_data_size = 16;
constexpr unsigned boss_work1_offset = 0x07f2;
constexpr unsigned boss_work5_offset = 0x07f6;
constexpr unsigned projectiles_offset = 0x0960;
constexpr unsigned projectile_size = 32;
constexpr unsigned projectile_count = 16;
constexpr unsigned map_reason_offset = 0x0b84;
constexpr unsigned pause_phase_offset = 0x0b85;
constexpr unsigned event_offset = 0x0b87;
constexpr unsigned cutscene_offset = 0x0bdc;
constexpr unsigned mode_offset = 0x0bde;
constexpr unsigned submode_offset = 0x0be0;
constexpr unsigned submode2_offset = 0x0be2;
constexpr unsigned camera_offset = 0x1228;
constexpr unsigned pose_lock_offset = 0x1243;
constexpr unsigned samus_offset = 0x1244;
constexpr unsigned equipment_offset = 0x1310;
constexpr unsigned prevent_movement_offset = 0x1348;
constexpr unsigned hide_samus_offset = 0x134a;
constexpr unsigned pause_data_offset = 0x1484;
constexpr unsigned color_fading_offset = 0x4e58;
constexpr unsigned collected_tanks_offset = 0x37200;
constexpr unsigned tank_counts_offset = 0x003b;
constexpr unsigned collecting_tank_offset = 0x0026;
constexpr unsigned area_count = 7;
constexpr Byte pose_dying = 62;
constexpr Byte pose_on_save_pad = 0x20;
constexpr Word submode_dying = 5;
constexpr Word mode_game_over = 8;
constexpr Word mode_ending = 9;
constexpr Word mode_sr388_death = 10;
constexpr Word mode_credits = 11;
constexpr Byte color_fading_final_escape = 18;
constexpr Byte psprite_omega_husk = 0x4c;
constexpr Byte psprite_omega_metroid = 0xc3;
constexpr Byte psprite_gunship_end = 0xc4;
constexpr Byte event_orbit_change = 0x67;
constexpr Byte event_ice_beam_recovered = 0x6b;
constexpr Byte event_escaped_on_ship = 0x6d;
constexpr Byte omega_hangar_area = 0;
constexpr Byte omega_hangar_room = 63;

// Active multiplayer session options (agreed via lobby/handshake).
std::uint32_t g_coop_options = 0;
unsigned g_coop_local_seat = 0;
bool g_local_coop_active = false;  // two-window loopback session (per-player devices sampled by the runner)
bool g_pickup_alerts_enabled = true;

// Host-only pickup alert queue (presentation only; never enters guest state).
struct PickupAlert {
    unsigned seat = 0;
    std::string label;
    int frames_left = 240;
};
constexpr int kPickupAlertFrames = 240;
constexpr int kPickupAlertFadeFrames = 30;
constexpr std::size_t kMaxVisibleAlerts = 3;
std::deque<PickupAlert> g_pickup_alerts;
std::unordered_set<std::uint64_t> g_seen_pickup_keys;

void reset_pickup_alerts() {
    g_pickup_alerts.clear();
    g_seen_pickup_keys.clear();
}

void push_pickup_alert(unsigned picker_seat, std::string_view item_name, std::uint64_t dedupe_key) {
    if (!g_pickup_alerts_enabled || item_name.empty()) return;
    if (!g_seen_pickup_keys.insert(dedupe_key).second) return;
    if (g_pickup_alerts.size() >= 8) g_pickup_alerts.pop_front();
    g_pickup_alerts.push_back(PickupAlert{picker_seat, std::string(item_name), kPickupAlertFrames});
}

std::string format_picker_tag(unsigned seat) {
    if (const char* raw = mf_coop_seat_name(seat); raw && raw[0]) {
        std::string clean;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p) {
            if (std::isalnum(*p) || *p == '-' || *p == '_') {
                clean.push_back(static_cast<char>(std::toupper(*p)));
                if (clean.size() >= 10) break;
            }
        }
        if (!clean.empty()) return clean;
    }
    return "P" + std::to_string(seat + 1);
}

constexpr std::array<std::string_view, 5> kBeamNames = {
    "CHARGE BEAM", "WIDE BEAM", "PLASMA BEAM", "WAVE BEAM", "ICE BEAM"
};
constexpr std::array<std::string_view, 6> kWeaponNames = {
    "MISSILE DATA", "SUPER MISSILE", "ICE MISSILE",
    "DIFFUSION MISSILE", "BOMB DATA", "POWER BOMB DATA"
};
constexpr std::array<std::string_view, 7> kSuitNames = {
    "HI-JUMP", "SPEED BOOSTER", "SPACE JUMP", "SCREW ATTACK",
    "VARIA SUIT", "GRAVITY SUIT", "MORPH BALL"
};
constexpr std::array<std::string_view, 7> kMapNames = {
    "MAIN DECK MAP", "SECTOR 1 MAP", "SECTOR 2 MAP", "SECTOR 3 MAP",
    "SECTOR 4 MAP", "SECTOR 5 MAP", "SECTOR 6 MAP"
};
constexpr std::array<std::string_view, 5> kSecurityNames = {
    "LEVEL 0 LOCK", "LEVEL 1 LOCK", "LEVEL 2 LOCK", "LEVEL 3 LOCK", "LEVEL 4 LOCK"
};

struct SeatProgressSnapshot {
    Byte beams = 0;
    Byte weapons = 0;
    Byte suits = 0;
    Byte maps = 0;
    Byte security = 0;
    std::array<Byte, area_count> tank_counts{};
    std::array<Byte, 13> mars_minors{};
    std::array<Byte, 3> mars_majors{};
};

Word read16(const Byte* bytes) {
    return Word(bytes[0] | unsigned(bytes[1]) << 8);
}

std::uint32_t read32(const Byte* bytes) {
    return read16(bytes) | std::uint32_t(read16(bytes + 2)) << 16;
}

constexpr unsigned mars_minor_count=103, mars_minor_stride=16;
constexpr unsigned mars_major_count=24, mars_major_stride=4;
constexpr unsigned mars_minor_ptr=0x7ff004, mars_major_ptr=0x7ff008;
constexpr unsigned mars_increments_ptr=0x7ff00c;
constexpr unsigned mars_permanent_upgrades=0x003b;
constexpr unsigned mars_major_locations=0x06b4, mars_story_flags=0x06b8;
constexpr unsigned mars_reload_weapon_gfx=0x5731;

const Byte* mars_table(std::span<const Byte> rom, unsigned pointer, std::size_t length) {
    constexpr std::uint32_t base=0x08000000;
    if (rom.size()<pointer+4) return nullptr;
    const auto addr=read32(rom.data()+pointer);
    if (addr<base || addr-base>rom.size() || length>rom.size()-(addr-base)) return nullptr;
    return rom.data()+(addr-base);
}

int verify_mars_rom(const Byte* bytes, std::size_t size) {
    // Match fixed code from the MARS 0.18.1 USA patch. The patcher can change
    // the start, items, graphics, and layout tables without touching this code.
    if (size<8*1024*1024 || std::string_view(reinterpret_cast<const char*>(bytes+0xac),4)!="AMTE" ||
        gba::sha1(bytes+0x803e4,16).hex()!="2ecc39f01dff5c9d024aa8f692f55674af7668cf" ||
        gba::sha1(bytes+0x6c498,16).hex()!="2ac0b99fbb59652f3ec82e86fb2a9f3d0d2aa17b") return 0;
    const auto rom=std::span(bytes,size);
    const auto* minors=mars_table(rom,mars_minor_ptr,mars_minor_count*mars_minor_stride);
    const auto* majors=mars_table(rom,mars_major_ptr,mars_major_count*mars_major_stride);
    if (!minors || !majors || !mars_table(rom,mars_increments_ptr,10)) return 0;
    for (unsigned i=0; i<mars_minor_count; ++i) {
        const auto* item=minors+i*mars_minor_stride;
        if (item[0]>=area_count || (item[5]>28 && item[5]!=0xff)) return 0;
    }
    for (unsigned i=0; i<mars_major_count; ++i) {
        const Byte item=majors[i*mars_major_stride];
        if (item>28 && item!=0xff) return 0;
    }
    return 1;
}

// A romhack of the USA game that keeps what co-op's retail mode relies on:
// the game code, the save slot table and header (shared saves), and an event
// table the game's own pointer leads to (room triggers). Progress is shared
// through RAM, which hacks of the USA engine leave where it was.
constexpr unsigned event_table_literal=0x074da4;  // EventCheckAdvance's pool word
constexpr unsigned stock_event_table=0x575a60;
constexpr unsigned event_count=110, event_record_size=12;
bool verify_usa_hack(const Byte* bytes, std::size_t size) {
    static constexpr Byte slot_table[16]={0x00,0x82,0x03,0x02,0x00,0xa6,0x03,0x02,
                                          0x00,0xca,0x03,0x02,0x00,0x94,0x03,0x02};
    if (size<8*1024*1024 || size>32*1024*1024 ||
        std::string_view(reinterpret_cast<const char*>(bytes+0xac),4)!="AMTE") return false;
    if (std::memcmp(bytes+0x58225c,slot_table,sizeof(slot_table))!=0 ||
        std::string_view(reinterpret_cast<const char*>(bytes+0x582200),16)!="MetroidEpisode4A") return false;
    Word lo=0, hi=0;
    std::memcpy(&lo,bytes+event_table_literal,2);
    std::memcpy(&hi,bytes+event_table_literal+2,2);
    const std::uint32_t table=lo|(std::uint32_t(hi)<<16);
    return table>=0x08000000 && table-0x08000000+event_count*event_record_size<=size;
}

// Non-zero = supported for co-op. The value names the ROM in the launcher
// (see LauncherModel::compatibility_netplay_kind): 1 randomizer (MARS),
// 2 Fusion Debug, 3 other USA-layout image (e.g. padded retail dump),
// 4 romhack of the USA game.
int verify_alternate_rom(const Byte* bytes, std::size_t size) {
    if (verify_mars_rom(bytes,size)) return 1;
    if (mf_has_usa_coop_layout(bytes,size)) return mf_is_usa_debug_rom(bytes,size) ? 2 : 3;
    return verify_usa_hack(bytes,size) ? 4 : 0;
}

void write16(Byte* bytes, Word value) {
    bytes[0] = static_cast<Byte>(value);
    bytes[1] = static_cast<Byte>(value >> 8);
}

struct Room {
    Word mode;
    Word phase;
    Byte area;
    Byte number;
    Byte spriteset;

    explicit Room(const GbaBus& bus) : mode(read16(bus.iwram_ptr()+mode_offset)),
        phase(read16(bus.iwram_ptr()+submode_offset)), area(bus.iwram_ptr()[area_offset]),
        number(bus.iwram_ptr()[room_offset]), spriteset(bus.iwram_ptr()[spriteset_offset]) {}

    bool playing() const { return mode==1 && phase==2 && area<area_count; }
    bool same_location(const Room& other) const {
        return area==other.area && number==other.number;
    }
    bool shares_enemies(const Room& other) const {
        return playing() && other.playing() && same_location(other) && spriteset==other.spriteset;
    }
};

template <bool mars>
SeatProgressSnapshot snapshot_progress(const GbaBus& bus) {
    SeatProgressSnapshot s{};
    const auto* ram = bus.iwram_ptr();
    const auto* eq = ram + equipment_offset;
    s.beams = eq[10];
    s.weapons = eq[11];
    s.suits = Byte(eq[12] & 0x7fu);
    s.maps = eq[14];
    if constexpr (mars) {
        const bool outage = ram[event_offset] >= 0x47 && ram[event_offset] < 0x4e;
        s.security = Byte(ram[outage ? 0x001d : equipment_offset + 13] & 0x1fu);
        std::copy_n(bus.ewram_ptr() + collected_tanks_offset, s.mars_minors.size(), s.mars_minors.begin());
        std::copy_n(ram + mars_major_locations, s.mars_majors.size(), s.mars_majors.begin());
    } else {
        s.security = eq[13];
        std::copy_n(ram + tank_counts_offset, area_count, s.tank_counts.begin());
    }
    return s;
}

template <bool mars>
void detect_coop_pickups(GbaMultiplayerSession& session, unsigned seats,
                         const std::vector<Room>& before, const std::vector<Room>& after,
                         const std::vector<SeatProgressSnapshot>& snap_before) {
    if (!g_pickup_alerts_enabled || g_coop_local_seat >= seats) return;
    const unsigned local = g_coop_local_seat;
    if (!before[local].playing() || !after[local].playing()) return;
    const auto& local_bus = session.input_machine(local).bus;
    const auto local_after = snapshot_progress<mars>(local_bus);
    const auto& local_before = snap_before[local];

    const auto rom = std::span(local_bus.rom_ptr(), local_bus.rom_size());
    const Byte* mars_minors_tbl = mars ? mars_table(rom, mars_minor_ptr, mars_minor_count * mars_minor_stride) : nullptr;
    const Byte* mars_majors_tbl = mars ? mars_table(rom, mars_major_ptr, mars_major_count * mars_major_stride) : nullptr;

    for (unsigned s = 0; s < seats; ++s) {
        if (s == local || !before[s].playing() || !after[s].playing()) continue;
        const auto& peer_bus = session.input_machine(s).bus;
        const auto peer_after = snapshot_progress<mars>(peer_bus);
        const auto& peer_before = snap_before[s];

        auto check_bits = [&](Byte p_before, Byte p_after, Byte l_have,
                              std::uint64_t tag, auto const& names) {
            const unsigned gained = unsigned(p_after & ~p_before) & ~unsigned(l_have);
            for (unsigned b = 0; b < names.size(); ++b) {
                if (gained & (1u << b))
                    push_pickup_alert(s, names[b], (tag << 32) | b);
            }
        };
        check_bits(peer_before.beams, peer_after.beams, local_after.beams, 1, kBeamNames);
        check_bits(peer_before.weapons, peer_after.weapons, local_after.weapons, 2, kWeaponNames);
        check_bits(peer_before.suits, peer_after.suits, local_after.suits, 3, kSuitNames);
        check_bits(peer_before.maps, peer_after.maps, local_after.maps, 4, kMapNames);

        if constexpr (mars) {
            check_bits(peer_before.security, peer_after.security, local_after.security, 5, kSecurityNames);
            if (mars_minors_tbl) {
                for (unsigned byte = 0; byte < local_after.mars_minors.size(); ++byte) {
                    unsigned gained = unsigned(peer_after.mars_minors[byte] & ~peer_before.mars_minors[byte]) &
                                      ~unsigned(local_after.mars_minors[byte]);
                    while (gained) {
                        const unsigned bit = std::countr_zero(gained);
                        gained &= gained - 1;
                        const unsigned idx = byte * 8 + bit;
                        if (idx >= mars_minor_count) continue;
                        const Byte kind = mars_minors_tbl[idx * mars_minor_stride + 5];
                        std::string_view label;
                        switch (kind) {
                        case 24: label = "MISSILE TANK"; break;
                        case 25: label = "ENERGY TANK"; break;
                        case 26: label = "POWER BOMB TANK"; break;
                        case 28: label = "INFANT METROID"; break;
                        default: break;
                        }
                        if (!label.empty())
                            push_pickup_alert(s, label, (std::uint64_t{6} << 32) | idx);
                    }
                }
            }
            if (mars_majors_tbl) {
                for (unsigned byte = 0; byte < local_after.mars_majors.size(); ++byte) {
                    unsigned gained = unsigned(peer_after.mars_majors[byte] & ~peer_before.mars_majors[byte]) &
                                      ~unsigned(local_after.mars_majors[byte]);
                    while (gained) {
                        const unsigned bit = std::countr_zero(gained);
                        gained &= gained - 1;
                        const unsigned idx = byte * 8 + bit;
                        if (idx >= mars_major_count) continue;
                        const Byte kind = mars_majors_tbl[idx * mars_major_stride];
                        std::string_view label;
                        switch (kind) {
                        case 24: label = "MISSILE TANK"; break;
                        case 25: label = "ENERGY TANK"; break;
                        case 26: label = "POWER BOMB TANK"; break;
                        case 28: label = "INFANT METROID"; break;
                        default: break;
                        }
                        if (!label.empty())
                            push_pickup_alert(s, label, (std::uint64_t{7} << 32) | idx);
                    }
                }
            }
        } else {
            if (peer_after.security > peer_before.security &&
                peer_after.security > local_before.security &&
                peer_after.security < kSecurityNames.size()) {
                push_pickup_alert(s, kSecurityNames[peer_after.security],
                                  (std::uint64_t{5} << 32) | peer_after.security);
            }
            constexpr unsigned stride = 4, section_size = 256, per_section = section_size / stride;
            for (unsigned area = 0; area < area_count; ++area) {
                const unsigned limit = area == 0 ? per_section * 2 : per_section;
                const unsigned offset = collected_tanks_offset + (area == 0 ? 0 : (area + 1) * section_size);
                const auto* peer_list = peer_bus.ewram_ptr() + offset;
                const auto* local_list = local_bus.ewram_ptr() + offset;
                unsigned local_size = 0;
                while (local_size < limit && local_list[local_size * stride] != 0xff) ++local_size;
                for (unsigned i = 0; i < limit; ++i) {
                    const auto* rec = peer_list + i * stride;
                    if (rec[0] == 0xff) break;
                    if (rec[1] < 1 || rec[1] > 3) continue;
                    bool local_has = false;
                    for (unsigned j = 0; j < local_size; ++j) {
                        if (std::equal(rec, rec + stride, local_list + j * stride)) {
                            local_has = true;
                            break;
                        }
                    }
                    if (local_has) continue;
                    const std::string_view label =
                        rec[1] == 1 ? "MISSILE TANK" :
                        rec[1] == 2 ? "ENERGY TANK" : "POWER BOMB TANK";
                    const std::uint64_t key = (std::uint64_t{8} << 32) |
                        (std::uint64_t(area) << 24) | (std::uint64_t(rec[0]) << 16) |
                        (std::uint64_t(rec[2]) << 8) | std::uint64_t(rec[3]);
                    push_pickup_alert(s, label, key);
                }
            }
        }
    }
}

struct Enemy {
    static constexpr Word exists = 1;
    static constexpr Byte destroyed = 0x10;
    static constexpr Byte secondary = 0x80;
    Byte id;
    Byte room_slot;
    Byte parent_slot;
    Byte properties;
    Word health;
    Word status;
    Byte flash;
    Byte frozen;

    Enemy() = default;
    explicit Enemy(const Byte* sprite) : id(sprite[0x1d]), room_slot(sprite[0x1e]),
        parent_slot(sprite[0x23]), properties(sprite[0x34]), health(read16(sprite+0x14)),
        status(read16(sprite)), flash(sprite[0x2c]), frozen(sprite[0x32]) {}

    bool active() const { return status&exists; }
    bool combatant() const { return active() && (health || (properties&destroyed)); }
    bool same_actor(const Enemy& other) const {
        return id==other.id && room_slot==other.room_slot && parent_slot==other.parent_slot &&
            ((properties ^ other.properties)&secondary)==0;
    }
};

using EnemyList = std::array<Enemy, sprite_count>;

EnemyList sample_enemies(const GbaBus& bus) {
    EnemyList result;
    for (unsigned i=0; i<sprite_count; ++i)
        result[i] = Enemy(bus.iwram_ptr()+sprites_offset+i*sprite_size);
    return result;
}

void update_sprite_visibility(Byte* sprite, const Byte* ram) {
    const int x=(int(read16(sprite+4))-read16(ram+camera_offset))/4;
    const int y=(int(read16(sprite+2))-read16(ram+camera_offset+2))/4;
    const bool visible=(read16(sprite)&Enemy::exists) &&
        x+sprite[0x29]>=0 && x-sprite[0x29]<240 && y+sprite[0x28]>=0 && y-sprite[0x27]<160;
    write16(sprite,Word((read16(sprite)&~2u)|(visible ? 2 : 0)));
}

void finish_combined_hit(Byte* sprite, Byte* ram) {
    // A simultaneous hit can exhaust HP even if neither individual shot was
    // lethal. Supply the native death flags so the enemy AI can finish it.
    sprite[0x34]|=Enemy::destroyed;
    sprite[0x32]=0;
    sprite[0x20]=0;
    const bool turns_into_x=sprite[0x2a]>=0x20 && sprite[0x2a]<0x50;
    if (turns_into_x) sprite[0x24]=0x57;
    sprite[0x26]=turns_into_x ? 1 : 40;
    if (sprite[0x33] && ram[samus_offset+32]==1) ram[samus_offset+32]=2;
}

void share_enemies(GbaBus& a, GbaBus& b, const EnemyList& before_a, const EnemyList& before_b,
                   bool a_was_here, bool b_was_here) {
    auto* left=a.iwram_ptr();
    auto* right=b.iwram_ptr();
    for (unsigned i=0; i<sprite_count; ++i) {
        auto* sa=left+sprites_offset+i*sprite_size;
        auto* sb=right+sprites_offset+i*sprite_size;
        const Enemy ea(sa), eb(sb);
        const auto& old_a=before_a[i];
        const auto& old_b=before_b[i];
        const bool same_before=a_was_here && b_was_here && old_a.combatant() &&
            old_b.combatant() && old_a.same_actor(old_b);
        const bool removed_a=same_before && !ea.active() && eb.same_actor(old_b);
        const bool removed_b=same_before && !eb.active() && ea.same_actor(old_a);
        if (removed_a || removed_b) {
            // Native death animations and despawn may clear the whole slot.
            if (ea.active()!=eb.active())
                write16(ea.active() ? sa : sb, 0);
            continue;
        }
        if (!ea.combatant() || !eb.combatant() || !ea.same_actor(eb)) continue;
        if (same_before && (!ea.same_actor(old_a) || !eb.same_actor(old_b))) continue;
        const bool a_hit=same_before && (ea.health<old_a.health ||
            ea.frozen>old_a.frozen || ((ea.flash&0x7f)>(old_a.flash&0x7f)));
        const bool b_hit=same_before && (eb.health<old_b.health ||
            eb.frozen>old_b.frozen || ((eb.flash&0x7f)>(old_b.flash&0x7f)));
        // A cartridge which registered the hit supplies the entire resulting
        // native actor state, including the kill pose, freeze and hit flash.
        const bool use_b=a_was_here!=b_was_here ? b_was_here :
            ea.health!=eb.health ? eb.health<ea.health : b_hit && !a_hit;
        auto* source=use_b ? sb : sa;
        auto* destination=use_b ? sa : sb;
        const Byte local_collision_timer=destination[0x26];
        const Byte local_standing=destination[0x33];
        constexpr Word contact_bits=0x1800;
        const Word local_contact=read16(destination)&contact_bits;
        std::copy_n(source,sprite_size,destination);
        if (!(destination[0x34]&Enemy::destroyed)) {
            destination[0x26]=local_collision_timer;
            destination[0x33]=local_standing;
            write16(destination,Word((read16(destination)&~contact_bits)|local_contact));
        }
        if (a_hit && b_hit && old_a.health==old_b.health && ea.health<old_a.health &&
            eb.health<old_b.health && ea.health && eb.health) {
            const int remaining=int(ea.health)+eb.health-old_a.health;
            const auto shared=Word(std::max(0,remaining));
            write16(sa+0x14,shared);
            write16(sb+0x14,shared);
            if (!shared) {
                finish_combined_hit(sa,left);
                finish_combined_hit(sb,right);
            }
        }
        update_sprite_visibility(destination,use_b ? left : right);
    }
}

void share_ability(Byte* a, Byte* b, unsigned offset) {
    a[offset] = b[offset] = Byte(a[offset] | b[offset]);
}

void increase16(Byte* current, unsigned learned, unsigned maximum, bool refill) {
    const unsigned capacity=read16(current+2);
    if (capacity+learned>maximum) return;
    write16(current+2,Word(capacity+learned));
    write16(current,Word(refill ? capacity+learned : std::min(capacity+learned,read16(current)+learned)));
}

void increase_bombs(Byte* equipment, unsigned learned) {
    if (equipment[9]+learned>254) return;
    equipment[9]=Byte(equipment[9]+learned);
    equipment[8]=Byte(std::min<unsigned>(equipment[9],equipment[8]+learned));
}

void apply_tank(GbaBus& bus, Byte kind) {
    auto* equipment=bus.iwram_ptr()+equipment_offset;
    switch (kind) {
    case 1: increase16(equipment+4,5,255,false); break;
    case 2: increase16(equipment,100,2099,true); break;
    case 3: increase_bombs(equipment,2); break;
    }
}

void copy_room_tile(GbaBus& destination, const GbaBus& source, unsigned x, unsigned y) {
    auto* ram=destination.iwram_ptr();
    const auto* remote=source.iwram_ptr();
    constexpr unsigned layers[]={0x8c,0x9c}; // BG1, clipdata
    constexpr unsigned maps[]={0x2c000,0x26000};
    constexpr unsigned map_capacity=0x3000/2;
    for (unsigned i=0; i<2; ++i) {
        const auto width=read16(ram+layers[i]+4);
        const auto height=read16(ram+layers[i]+6);
        const unsigned index=y*width+x;
        if (x>=width || y>=height || index>=map_capacity ||
            read16(remote+layers[i]+4)!=width || read16(remote+layers[i]+6)!=height ||
            read32(ram+layers[i])!=0x02000000u+maps[i] ||
            read32(remote+layers[i])!=0x02000000u+maps[i]) return;
    }
    for (unsigned i=0; i<2; ++i) {
        const unsigned index=y*read16(ram+layers[i]+4)+x;
        const auto value=read16(source.ewram_ptr()+maps[i]+index*2);
        write16(destination.ewram_ptr()+maps[i]+index*2,value);
    }
    const int screen_x=int(x)-read16(ram+camera_offset)/64;
    const int screen_y=int(y)-read16(ram+camera_offset+2)/64;
    if (screen_x < -4 || screen_x > 18 || screen_y < -4 || screen_y > 13) return;
    // Refresh the visible BG1 tile from the local tileset.
    const auto tilemap=read32(ram+0x4ddc);
    const auto index=y*read16(ram+layers[0]+4)+x;
    const auto tile=read16(destination.ewram_ptr()+maps[0]+index*2);
    if (tilemap<0x08000000 || tilemap-0x08000000+tile*8u+8>destination.rom_size()) return;
    const auto* metatile=destination.rom_ptr()+tilemap-0x08000000+tile*8u;
    auto* target=destination.vram_ptr()+0x1000+(x&16)*0x80+(y&15)*128+(x&15)*4;
    std::copy_n(metatile,4,target);
    std::copy_n(metatile+4,4,target+64);
}

template <unsigned stride, unsigned section_size, unsigned list_offset, unsigned count_offset,
          typename Apply>
void merge_room_records(GbaBus& a, GbaBus& b, const Apply& apply) {
    for (unsigned area=0; area<area_count; ++area) {
        constexpr unsigned per_section=section_size/stride;
        const unsigned limit=area==0 ? per_section*2 : per_section;
        const unsigned offset=list_offset+(area==0 ? 0 : (area+1)*section_size);
        auto* left=a.ewram_ptr()+offset;
        auto* right=b.ewram_ptr()+offset;
        if (std::equal(left,left+limit*stride,right)) continue;
        const auto merge=[&](Byte* to, const Byte* from, GbaBus& dest, const GbaBus& source) {
            unsigned size=0;
            while (size<limit && to[size*stride]!=0xff) ++size;
            for (unsigned i=0; i<limit && size<limit; ++i) {
                const auto* record=from+i*stride;
                if (record[0]==0xff) break;
                if constexpr (stride==4) {
                    if (record[1]<1 || record[1]>3) continue;
                }
                unsigned j=0;
                while (j<size && !std::equal(record,record+stride,to+j*stride)) ++j;
                if (j!=size) continue;
                std::copy_n(record,stride,to+size*stride);
                ++size;
                apply(dest,source,area,record);
            }
            dest.iwram_ptr()[count_offset+area]=Byte(size);
            // Simultaneous pickups can be appended in opposite order. Use
            // the same deterministic ordering once both records are shared.
            std::array<std::array<Byte,stride>,per_section*2> records;
            for (unsigned i=0; i<size; ++i) std::copy_n(to+i*stride,stride,records[i].data());
            std::sort(records.begin(),records.begin()+size);
            for (unsigned i=0; i<size; ++i) std::copy_n(records[i].data(),stride,to+i*stride);
        };
        merge(left,right,a,b);
        merge(right,left,b,a);
    }
}

bool four_tile_block(const GbaBus& bus, unsigned x, unsigned y) {
    const auto* ram=bus.iwram_ptr();
    const auto width=read16(ram+0xa0);
    const auto index=y*width+x;
    if (x>=width || y>=read16(ram+0xa2) || index>=0x3000/2 ||
        read32(ram+0x9c)!=0x02026000) return false;
    const auto block=read16(bus.ewram_ptr()+0x26000+2*index);
    const auto behaviors=read32(ram+0x4de4);
    if (block&0x8000 || behaviors<0x08000000 ||
        behaviors-0x08000000+2*block+2>bus.rom_size()) return false;
    return read16(bus.rom_ptr()+behaviors-0x08000000+2*block)==17;
}

void refresh_room_trigger(GbaBus& bus, const Room& room) {
    auto* ram=bus.iwram_ptr();
    constexpr unsigned trigger=0x0b8a;
    constexpr unsigned events=event_count, record_size=event_record_size;
    ram[trigger]=0;
    // Follow the game's pointer: romhacks may move the table.
    unsigned event_table=stock_event_table;
    if (bus.rom_size()>=event_table_literal+4) {
        const std::uint32_t table=read32(bus.rom_ptr()+event_table_literal);
        if (table>=0x08000000 && table-0x08000000+events*record_size<=bus.rom_size())
            event_table=table-0x08000000;
    }
    if (bus.rom_size()<event_table+events*record_size) return;
    for (unsigned event=ram[event_offset]+1; event<events; ++event) {
        const auto* record=bus.rom_ptr()+event_table+event*record_size;
        const unsigned flags=record[8];
        if (!record[7] && !(flags&1) && record[0]==room.area && record[1]==room.number+1) {
            // Position triggers are safe in an already-loaded room. The
            // native room loader handles entry-only events and their effects.
            if (record[2]!=0xff) ram[trigger]=Byte(event);
            break;
        }
        if (!(flags&2)) break;
    }
}

void apply_mars_item(GbaBus& bus, Byte kind, const Byte* increments) {
    auto* ram=bus.iwram_ptr();
    auto* equipment=ram+equipment_offset;
    const auto step=[&](unsigned index) { return std::bit_cast<std::int16_t>(read16(increments+index*2)); };
    const auto increase=[&](unsigned offset,int amount,int maximum) {
        write16(equipment+offset,Word(std::clamp(read16(equipment+offset)+amount,0,maximum)));
    };
    switch (kind) {
    case 2: // missile data
    case 24: {
        const int amount=step(kind==2 ? 3 : 0);
        increase(4,amount,999);
        increase(6,amount,999);
        break;
    }
    case 25:
        increase(2,step(1),9999);
        write16(equipment,read16(equipment+2));
        break;
    case 15: // power bomb data
    case 26: {
        const int amount=step(kind==15 ? 4 : 2);
        equipment[8]=Byte(std::clamp(equipment[8]+amount,0,99));
        equipment[9]=Byte(std::clamp(equipment[9]+amount,0,99));
        break;
    }
    case 28: ++ram[mars_permanent_upgrades+3]; break; // infant Metroid count
    }
}

void share_mars_progress(GbaBus& a, GbaBus& b, const Room& room_a, const Room& room_b) {
    auto* left=a.iwram_ptr();
    auto* right=b.iwram_ptr();
    // MARS backs up permanent ability flags for equipment reloads.
    for (unsigned i=0; i<3; ++i) share_ability(left,right,mars_permanent_upgrades+i);
    for (unsigned offset=0x06ae; offset<mars_major_locations; ++offset) share_ability(left,right,offset);
    share_ability(left,right,mars_story_flags);
    share_ability(left,right,mars_story_flags+1);

    // Endgame escape sequence events (0x67..0x6D) still live in gEventCounter
    // in MARS (room-states.s CheckEvent(0x67), open-escape.s, and
    // CheckOmegaMetroidVulnerable >= 0x6B). Sync them once any player triggers
    // the Operations Room orbit change so every player enters the final hangar
    // bay (Room 63) together instead of splitting between Room 0 and Room 63.
    if (left[event_offset] >= event_orbit_change || right[event_offset] >= event_orbit_change) {
        const Byte max_event = std::max(left[event_offset], right[event_offset]);
        left[event_offset] = right[event_offset] = max_event;
    }

    // Security upgrades are independent bits. A seed can start with no
    // unlocks. The reactor-outage event, rather than the mask, identifies
    // whether this console is temporarily disabling its locks.
    constexpr unsigned security=equipment_offset+13;
    const auto during_outage=[](const Byte* ram) {
        return ram[event_offset]>=0x47 && ram[event_offset]<0x4e;
    };
    const Byte unlocked=Byte((left[during_outage(left) ? 0x001d : security] |
                              right[during_outage(right) ? 0x001d : security])&0x1f);
    for (auto* ram : {left,right}) {
        if (during_outage(ram)) ram[0x001d]=unlocked;
        else ram[security]=ram[0x001c]=unlocked;
    }

    if (left[collecting_tank_offset] || right[collecting_tank_offset]) return;
    auto* tanks_a=a.ewram_ptr()+collected_tanks_offset;
    auto* tanks_b=b.ewram_ptr()+collected_tanks_offset;
    const bool minors_changed=!std::equal(tanks_a,tanks_a+(mars_minor_count+7)/8,tanks_b);
    const bool majors_changed=!std::equal(left+mars_major_locations,left+mars_major_locations+3,
                                          right+mars_major_locations);
    if (!minors_changed && !majors_changed) return;
    const auto rom=std::span(a.rom_ptr(),a.rom_size());
    const auto* minors=mars_table(rom,mars_minor_ptr,mars_minor_count*mars_minor_stride);
    const auto* majors=mars_table(rom,mars_major_ptr,mars_major_count*mars_major_stride);
    const auto* increments=mars_table(rom,mars_increments_ptr,10);
    const auto share_items=[&](Byte* l,Byte* r,unsigned count,const Byte* table,
                               unsigned stride,unsigned kind_offset,bool minor) {
        for (unsigned byte=0; byte<(count+7)/8; ++byte) {
            unsigned changed=l[byte]^r[byte];
            const Byte combined=Byte(l[byte]|r[byte]);
            while (changed) {
                const unsigned bit=std::countr_zero(changed);
                const unsigned index=byte*8+bit;
                changed&=changed-1;
                if (index>=count) continue;
                const bool from_left=l[byte]&(1u<<bit);
                auto& source=from_left ? a : b;
                auto& destination=from_left ? b : a;
                const auto* item=table+index*stride;
                apply_mars_item(destination,item[kind_offset],increments);
                if (minor && room_a.same_location(room_b) &&
                    room_a.area==item[0] && room_a.number==item[1])
                    copy_room_tile(destination,source,item[3],item[4]);
            }
            l[byte]=r[byte]=combined;
        }
    };
    if (minors_changed)
        share_items(tanks_a,tanks_b,mars_minor_count,minors,mars_minor_stride,5,true);
    if (majors_changed)
        share_items(left+mars_major_locations,right+mars_major_locations,
                    mars_major_count,majors,mars_major_stride,0,false);
}

template <bool mars>
void share_progress(GbaBus& a, GbaBus& b, const Room& room_a, const Room& room_b) {
    auto* left=a.iwram_ptr();
    auto* right=b.iwram_ptr();
    auto* eq_a=left+equipment_offset;
    auto* eq_b=right+equipment_offset;
    for (unsigned offset : {10u,11u,14u}) {
        if constexpr (mars) {
            if (offset!=14) {
                if (eq_a[offset]!=(eq_a[offset]|eq_b[offset])) left[mars_reload_weapon_gfx]=1;
                if (eq_b[offset]!=(eq_a[offset]|eq_b[offset])) right[mars_reload_weapon_gfx]=1;
            }
        }
        share_ability(eq_a,eq_b,offset);
    }
    // Bit 7 describes a local scene transformation, not a suit unlock.
    const Byte suit_upgrades=Byte((eq_a[12]|eq_b[12])&0x7f);
    if constexpr (mars) {
        if ((eq_a[12]&0x7f)!=suit_upgrades) left[mars_reload_weapon_gfx]=1;
        if ((eq_b[12]&0x7f)!=suit_upgrades) right[mars_reload_weapon_gfx]=1;
    }
    eq_a[12]=Byte((eq_a[12]&0x80)|suit_upgrades);
    eq_b[12]=Byte((eq_b[12]&0x80)|suit_upgrades);
    const auto same_room=[&](unsigned area,Byte room) {
        return room_a.same_location(room_b) && room_a.area==area && room_a.number==room;
    };
    if constexpr (mars) share_mars_progress(a,b,room_a,room_b);
    else if (!left[collecting_tank_offset] && !right[collecting_tank_offset])
        merge_room_records<4,256,collected_tanks_offset,tank_counts_offset>(a,b,
            [&](GbaBus& dest,const GbaBus& source,unsigned area,const Byte* record) {
                apply_tank(dest,record[1]);
                if (same_room(area,record[0])) copy_room_tile(dest,source,record[2],record[3]);
            });
    merge_room_records<3,512,0x36000,0x0033>(a,b,
        [&](GbaBus& dest,const GbaBus& source,unsigned area,const Byte* record) {
            if (!same_room(area,record[0])) return;
            const unsigned width=four_tile_block(dest,record[1],record[2]) ? 2 : 1;
            for (unsigned y=0; y<width; ++y)
                for (unsigned x=0; x<width; ++x)
                    copy_room_tile(dest,source,record[1]+x,record[2]+y);
        });
    constexpr unsigned visited_map=0x37c00;
    for (unsigned i=0; i<area_count*128; ++i)
        share_ability(a.ewram_ptr()+visited_map,b.ewram_ptr()+visited_map,i);
    if constexpr (mars) return;
    // Story events encode the order of the common campaign. Gate security
    // state follows the later event, including the temporary power outage.
    if (left[event_offset]!=right[event_offset]) {
        auto* source=left[event_offset]>right[event_offset] ? left : right;
        auto* dest=source==left ? right : left;
        for (unsigned offset : {event_offset,0x001cu,0x001du,0x0b88u,equipment_offset+13})
            dest[offset]=source[offset];
        refresh_room_trigger(source==left ? b : a,source==left ? room_b : room_a);
    }
    if (eq_a[13]==eq_b[13] && (left[0x1c]==eq_a[13] || right[0x1c]==eq_b[13]))
        left[0x1c]=right[0x1c]=eq_a[13];
    for (unsigned offset=0x06ae; offset<0x06b8; offset+=2) {
        const auto combined=Word(read16(left+offset)|read16(right+offset));
        write16(left+offset,combined);
        write16(right+offset,combined);
    }
    share_ability(left,right,0x06b9); // lowered water
}

unsigned native_save_in_progress(GbaMultiplayerSession& session);

void share_cartridge_save(GbaBus& source, GbaBus& destination) {
    const auto bytes=source.save().sram_bytes();
    if (!destination.save().load_sram_bytes(bytes.data(),bytes.size()))
        throw std::runtime_error("could not share the completed cartridge save");

    // Continue on the Game Over screen reads the cached slot in RAM.
    // The primary and backup copies live together in the EWRAM SRAM mirror.
    constexpr unsigned current_slot=0x0b8d, slot_headers=0x0b94;
    constexpr unsigned slot_count=3, header_size=20;
    constexpr unsigned slot_data=0x38200, slot_pair_size=0x2400;
    const auto slot=source.iwram_ptr()[current_slot];
    if (slot>=slot_count) return;
    const auto header=slot_headers+slot*header_size;
    const auto data=slot_data+slot*slot_pair_size;
    destination.iwram_ptr()[current_slot]=slot;
    std::copy_n(source.iwram_ptr()+header,header_size,destination.iwram_ptr()+header);
    std::copy_n(source.ewram_ptr()+data,slot_pair_size,destination.ewram_ptr()+data);
}

bool is_omega_hangar(const Room& room) {
    return room.area == omega_hangar_area && room.number == omega_hangar_room;
}

unsigned find_primary_sprite(const Byte* ram, Byte sprite_id) {
    for (unsigned i = 0; i < sprite_count; ++i) {
        const auto* s = ram + sprites_offset + i * sprite_size;
        if ((read16(s) & Enemy::exists) && !(s[0x34] & Enemy::secondary) && s[0x1d] == sprite_id)
            return i;
    }
    return sprite_count;
}

struct OmegaRank {
    unsigned stage = 0;
    unsigned sub = 0;
    bool operator>(const OmegaRank& o) const {
        return stage != o.stage ? stage > o.stage : sub > o.sub;
    }
};

bool omega_in_sax_cutscene(Byte pose) {
    return pose >= 0x07 && pose <= 0x0f;
}

bool omega_in_dying_pose(Byte pose) {
    return pose == 0x44 || pose == 0x46 || pose == 0x48 || pose == 0x4a;
}

OmegaRank rank_omega_state(const Byte* ram, unsigned omega_slot, unsigned ship_slot) {
    if (ship_slot < sprite_count) {
        const auto* ship = ram + sprites_offset + ship_slot * sprite_size;
        return {7u, ship[0x24]};
    }
    if (omega_slot >= sprite_count) return {0u, 0u};
    const auto* s = ram + sprites_offset + omega_slot * sprite_size;
    const Byte pose = s[0x24];
    const Word hp = read16(s + 0x14);
    const Word sub_hp = read16(ram + subsprite_data1_offset + 12);
    if (omega_in_dying_pose(pose) || hp == 0 || sub_hp == 0) {
        unsigned phase = 0;
        if (pose == 0x44) phase = 1;
        else if (pose == 0x46) phase = 2;
        else if (pose == 0x48) phase = 3;
        else if (pose == 0x4a) phase = 4;
        return {6u, (phase << 8) | (255u - s[0x2e])};
    }
    const bool immune = (s[0x34] & 0x40u) != 0;
    if (pose == 0x10 || !immune || ram[event_offset] >= event_ice_beam_recovered) {
        const unsigned combat = pose == 0x10 ? 0u : 1u;
        return {5u, (combat << 16) | (0xffffu - hp)};
    }
    if (omega_in_sax_cutscene(pose)) {
        unsigned order = 0;
        switch (pose) {
        case 0x07: order = 0; break;
        case 0x08: order = 1; break;
        case 0x0b: order = 2; break;
        case 0x0c: order = 3; break;
        case 0x09: order = 4; break;
        case 0x0a: order = 5; break;
        case 0x0d: order = 6; break;
        case 0x0e: order = 7; break;
        case 0x0f: order = 8; break;
        }
        return {4u, (order << 8) | s[0x2d]};
    }
    if (pose == 0x37) {
        if (s[0x31] == 0) return {1u, 255u - s[0x2e]};
        return {0u, 0u};
    }
    if (pose == 0x38 || pose == 0x3a || pose == 0x3c || pose == 0x3e || pose == 0x40)
        return {2u, pose};
    return {3u, pose};
}

void copy_omega_sprite(Byte* dest_ram, unsigned dest_slot, unsigned dest_husk_slot,
                       const Byte* src_ram, unsigned src_slot, bool preserve_husk_slot) {
    auto* dst = dest_ram + sprites_offset + dest_slot * sprite_size;
    const auto* src = src_ram + sprites_offset + src_slot * sprite_size;
    const Byte local_gfx = dst[0x1f];
    const Byte local_primary = dst[0x23];
    const Byte local_collision_timer = dst[0x26];
    const Byte local_standing = dst[0x33];
    const Byte local_claw = dst[0x37];
    constexpr Word contact_bits = 0x1800;
    const Word local_contact = read16(dst) & contact_bits;
    std::copy_n(src, sprite_size, dst);
    dst[0x1f] = local_gfx;
    dst[0x23] = local_primary;
    dst[0x37] = local_claw;
    if (preserve_husk_slot && dest_husk_slot < sprite_count)
        dst[0x2f] = Byte(dest_husk_slot);
    dst[0x26] = local_collision_timer;
    dst[0x33] = local_standing;
    write16(dst, Word((read16(dst) & ~contact_bits) | local_contact));
    std::copy_n(src_ram + subsprite_data1_offset, subsprite_data_size,
                dest_ram + subsprite_data1_offset);
    dest_ram[boss_work1_offset] = src_ram[boss_work1_offset];
    dest_ram[boss_work5_offset] = src_ram[boss_work5_offset];
    update_sprite_visibility(dst, dest_ram);
}

void start_omega_dying3_for_ship(Byte* ram, unsigned omega_slot, unsigned husk_slot) {
    auto* s = ram + sprites_offset + omega_slot * sprite_size;
    write16(s, Word(read16(s) | 0x0004u)); // SPRITE_STATUS_NOT_DRAWN
    write16(s + 0x14, 0);
    write16(ram + subsprite_data1_offset + 12, 0);
    s[0x24] = 0x4a; // OMEGA_METROID_POSE_DYING_3
    s[0x2e] = 29;   // loads GunshipEnd palette + 28 GFX chunks then spawns ship
    if (husk_slot < sprite_count)
        write16(ram + sprites_offset + husk_slot * sprite_size, 0);
}

void board_gunship_end(Byte* ram, unsigned ship_slot) {
    auto* ship = ram + sprites_offset + ship_slot * sprite_size;
    auto* samus = ram + samus_offset;
    samus[1] = pose_on_save_pad;
    samus[5] = 0; // invincibilityTimer
    write16(samus + 22, read16(ship + 4)); // xPosition
    write16(samus + 24, Word(read16(ship + 2) + 0x120)); // yPosition + 0x120
    write16(samus + 26, 0); // xVelocity
    write16(samus + 28, 0); // yVelocity
    samus[33] = 0; // animationDurationCounter
    samus[34] = 0; // currentAnimationFrame
    ship[0x24] = 0x37; // GunshipEndLockingSamus
    ship[0x2e] = 0x1e; // work1 = 30
    ship[0x22] = 4;    // drawOrder
    ram[event_offset] = std::max<Byte>(ram[event_offset], event_escaped_on_ship);
}

void sync_omega_hangar(GbaMultiplayerSession& session, unsigned seats,
                       const std::vector<Room>& before, const std::vector<Room>& after,
                       const std::vector<EnemyList>& enemies_before) {
    std::vector<unsigned> hangar_seats;
    hangar_seats.reserve(seats);
    for (unsigned s = 0; s < seats; ++s) {
        if (after[s].playing() && is_omega_hangar(after[s]))
            hangar_seats.push_back(s);
    }
    if (hangar_seats.size() >= 2) {
        std::vector<unsigned> omega_slot(seats, sprite_count);
        std::vector<unsigned> husk_slot(seats, sprite_count);
        std::vector<unsigned> ship_slot(seats, sprite_count);
        std::vector<OmegaRank> ranks(seats);
        unsigned leader = hangar_seats[0];
        bool any_ship_boarded = false;
        for (unsigned s : hangar_seats) {
            auto* ram = session.input_machine(s).bus.iwram_ptr();
            omega_slot[s] = find_primary_sprite(ram, psprite_omega_metroid);
            husk_slot[s] = find_primary_sprite(ram, psprite_omega_husk);
            ship_slot[s] = find_primary_sprite(ram, psprite_gunship_end);
            ranks[s] = rank_omega_state(ram, omega_slot[s], ship_slot[s]);
            if (ship_slot[s] < sprite_count) {
                const auto* ship = ram + sprites_offset + ship_slot[s] * sprite_size;
                if (ship[0x24] >= 0x37) any_ship_boarded = true;
            }
            if (ranks[s] > ranks[leader]) leader = s;
        }

        // If any player enters the Gunship at the end of the hangar bay, pull
        // every teammate in the hangar bay into the ship on the same frame so
        // everyone takes off together into the ending and credits.
        if (any_ship_boarded) {
            for (unsigned s : hangar_seats) {
                if (ship_slot[s] >= sprite_count) continue;
                auto* ram = session.input_machine(s).bus.iwram_ptr();
                const auto* ship = ram + sprites_offset + ship_slot[s] * sprite_size;
                if (ship[0x24] < 0x37) board_gunship_end(ram, ship_slot[s]);
            }
            return;
        }

        const auto* leader_ram = session.input_machine(leader).bus.iwram_ptr();
        const OmegaRank leader_rank = ranks[leader];

        if (leader_rank.stage == 7) {
            // Leader already spawned GunshipEnd; advance any latecomer's Omega
            // into DYING_3 so its native code DMAs GunshipEnd GFX/PAL and spawns it.
            for (unsigned s : hangar_seats) {
                if (s == leader || ship_slot[s] < sprite_count || omega_slot[s] >= sprite_count)
                    continue;
                auto* ram = session.input_machine(s).bus.iwram_ptr();
                if (ram[sprites_offset + omega_slot[s] * sprite_size + 0x24] != 0x4a)
                    start_omega_dying3_for_ship(ram, omega_slot[s], husk_slot[s]);
            }
            return;
        }

        if (omega_slot[leader] < sprite_count && leader_rank.stage > 0) {
            // In vulnerable combat (stage 5), accumulate simultaneous hits from
            // multiple players into one shared HP pool, and prefer a seat that
            // actually landed a hit on tie-break.
            unsigned shared_source = leader;
            Word combined_hp = read16(leader_ram + sprites_offset + omega_slot[leader] * sprite_size + 0x14);
            bool combined_hit = false;
            if (leader_rank.stage == 5) {
                Word common_before_hp = 0;
                int total_damage = 0;
                unsigned hitters = 0;
                for (unsigned s : hangar_seats) {
                    if (ranks[s].stage != 5 || omega_slot[s] >= sprite_count) continue;
                    const bool was_here = before[s].playing() && is_omega_hangar(before[s]);
                    if (!was_here) continue;
                    const auto& old_e = enemies_before[s][omega_slot[s]];
                    if (!old_e.active() || old_e.id != psprite_omega_metroid) continue;
                    const auto* ram = session.input_machine(s).bus.iwram_ptr();
                    const auto* sp = ram + sprites_offset + omega_slot[s] * sprite_size;
                    const Word cur_hp = read16(sp + 0x14);
                    if (cur_hp < old_e.health) {
                        if (hitters == 0) common_before_hp = old_e.health;
                        if (old_e.health == common_before_hp) {
                            total_damage += int(old_e.health) - int(cur_hp);
                            ++hitters;
                        }
                        if (cur_hp == combined_hp && s != shared_source &&
                            !(before[shared_source].playing() && is_omega_hangar(before[shared_source]) &&
                              enemies_before[shared_source][omega_slot[shared_source]].health > combined_hp)) {
                            shared_source = s;
                        }
                    }
                }
                if (hitters >= 2 && total_damage > 0) {
                    combined_hp = Word(std::max(0, int(common_before_hp) - total_damage));
                    combined_hit = true;
                }
            }

            auto* src_ram = session.input_machine(shared_source).bus.iwram_ptr();
            const unsigned src_omega = omega_slot[shared_source];
            if (combined_hit) {
                write16(src_ram + sprites_offset + src_omega * sprite_size + 0x14, combined_hp);
                if (combined_hp == 0 && read16(src_ram + subsprite_data1_offset + 12) == 0)
                    write16(src_ram + subsprite_data1_offset + 12, 1);
            }

            const Byte src_pose = src_ram[sprites_offset + src_omega * sprite_size + 0x24];
            for (unsigned s : hangar_seats) {
                if (s == shared_source || omega_slot[s] >= sprite_count) continue;
                auto* ram = session.input_machine(s).bus.iwram_ptr();
                const unsigned dst_omega = omega_slot[s];
                const OmegaRank dst_rank = ranks[s];

                if (leader_rank.stage == 6) {
                    if (dst_rank.stage == 6) continue; // let DYING_1/2/3 finish natively
                    if (src_pose == 0x4a)
                        start_omega_dying3_for_ship(ram, dst_omega, husk_slot[s]);
                    else
                        copy_omega_sprite(ram, dst_omega, husk_slot[s], src_ram, src_omega, false);
                } else if (leader_rank.stage == 4) {
                    if (dst_rank.stage == 4) continue; // let SA-X cutscene + VRAM load run natively
                    copy_omega_sprite(ram, dst_omega, husk_slot[s], src_ram, src_omega, false);
                    ram[sprites_offset + dst_omega * sprite_size + 0x24] = 0x07; // WAITING_FOR_SA_X_INIT
                } else {
                    const bool keep_husk = leader_rank.stage <= 2;
                    copy_omega_sprite(ram, dst_omega, husk_slot[s], src_ram, src_omega, keep_husk);
                    if (leader_rank.stage == 5) {
                        ram[sprites_offset + dst_omega * sprite_size + 0x34] &= ~Byte(0x40);
                        if (ram[pose_lock_offset] & 0x80u) ram[pose_lock_offset] = 0;
                    }
                }
            }

            // Sync the Omega Metroid Husk so whichever player triggers the
            // boss spawn (Host or Client) crushes/removes the husk cleanly
            // without prematurely walling off a teammate still walking in.
            const unsigned leader_husk_slot = husk_slot[shared_source];
            const Byte leader_husk_pose = leader_husk_slot < sprite_count
                ? src_ram[sprites_offset + leader_husk_slot * sprite_size + 0x24]
                : Byte(0xff);
            for (unsigned s : hangar_seats) {
                if (s == shared_source || husk_slot[s] >= sprite_count) continue;
                auto* ram = session.input_machine(s).bus.iwram_ptr();
                auto* husk = ram + sprites_offset + husk_slot[s] * sprite_size;
                const Byte hp = husk[0x24];
                const int samus_x = int(read16(ram + samus_offset + 22));
                const int husk_x = int(read16(husk + 4));
                const bool in_arena = hp >= 2 || samus_x >= husk_x - 13 * 64;
                if (leader_husk_slot >= sprite_count || leader_husk_pose >= 0x17) {
                    if (leader_rank.stage >= 3) {
                        write16(husk, 0);
                    } else if (in_arena && hp < 0x17) {
                        husk[0x24] = 0x17; // OmegaMetroidHuskGettingCrushedInit
                    }
                } else if (leader_husk_pose == 8 && in_arena && (hp == 1 || hp == 2)) {
                    husk[0x24] = 8;
                }
            }
        }
    }
}

void sync_ending_credits(GbaMultiplayerSession& session, unsigned seats,
                         const std::vector<Room>& after) {
    bool any_ending_or_credits = false;
    for (unsigned s = 0; s < seats; ++s) {
        if (after[s].mode == mode_ending || after[s].mode == mode_credits) {
            any_ending_or_credits = true;
            break;
        }
    }
    if (!any_ending_or_credits) return;

    for (unsigned s = 0; s < seats; ++s) {
        const Word m = after[s].mode;
        // Only pull seats that are still in active gameplay/pause/cutscene/death;
        // never yank a player who already finished credits back from Title/File Select.
        const bool pullable = m == 1 || m == 3 || m == 4 || m == 5 ||
                              m == mode_game_over || m == mode_sr388_death;
        if (!pullable) continue;
        auto* ram = session.input_machine(s).bus.iwram_ptr();
        ram[event_offset] = std::max<Byte>(ram[event_offset], event_escaped_on_ship);
        if (m == 1 && after[s].phase == 3 &&
            ram[color_fading_offset] == color_fading_final_escape) {
            continue; // already fading into GAME_MODE_ENDING
        }
        if (m == 1 && after[s].phase == 2) {
            // Native 2-frame final escape fade -> FadeMusic -> GAME_MODE_ENDING -> CREDITS.
            auto* cf = ram + color_fading_offset;
            std::fill_n(cf, 8, Byte(0));
            cf[0] = color_fading_final_escape;
            ram[map_reason_offset] = 0;
            write16(ram + submode_offset, 3); // SUB_GAME_MODE_LOADING_ROOM
        } else {
            // Paused, in transition, cutscene, or death: jump straight to GAME_MODE_ENDING.
            write16(ram + mode_offset, mode_ending);
            write16(ram + submode_offset, 0);
            write16(ram + submode2_offset, 0);
            ram[map_reason_offset] = 0;
            ram[cutscene_offset] = 0x80;
            ram[hide_samus_offset] = 0;
            write16(ram + prevent_movement_offset, 0);
            ram[pose_lock_offset] = 0;
        }
    }
}

unsigned coop_game_input_mask(GbaMultiplayerSession& session) {
    const unsigned seats=session.input_count();
    const auto& host=session.input_machine(0).bus;
    const auto mode=Room(host).mode;
    const bool briefing=mode==3 && host.iwram_ptr()[map_reason_offset]==1;
    const unsigned all_seats=(1u<<seats)-1u;
    if (mode!=0 && mode!=7 && !briefing) return all_seats;
    for (unsigned seat=1;seat<seats;++seat) {
        const auto& peer=session.input_machine(seat).bus;
        if (Room(peer).mode!=mode || (briefing && peer.iwram_ptr()[map_reason_offset]!=1))
            return all_seats;
    }
    return 1u;
}

template <bool mars>
void coop_frame(GbaMultiplayerSession& session, const Word* buttons, std::size_t count) {
    if (count<2 || count>4 || count!=session.input_count())
        throw std::invalid_argument("Fusion co-op requires two to four controller inputs");
    const auto seats=static_cast<unsigned>(count);
    const auto bus=[&](unsigned seat) -> GbaBus& { return session.input_machine(seat).bus; };
    const auto saving=native_save_in_progress(session);

    std::vector<Room> before;
    std::vector<EnemyList> enemies_before;
    std::vector<Word> energy_before;
    std::vector<Word> max_energy_before;
    std::vector<Byte> pose_before;
    std::vector<SeatProgressSnapshot> progress_before;
    before.reserve(seats);
    enemies_before.reserve(seats);
    energy_before.reserve(seats);
    max_energy_before.reserve(seats);
    pose_before.reserve(seats);
    if (g_pickup_alerts_enabled) progress_before.reserve(seats);
    for (unsigned seat=0; seat<seats; ++seat) {
        const auto& b = bus(seat);
        before.emplace_back(b);
        enemies_before.push_back(sample_enemies(b));
        const auto* ram = b.iwram_ptr();
        energy_before.push_back(read16(ram + equipment_offset));
        max_energy_before.push_back(read16(ram + equipment_offset + 2));
        pose_before.push_back(ram[samus_offset + 1]);
        if (g_pickup_alerts_enabled) progress_before.push_back(snapshot_progress<mars>(b));
    }

    std::vector<Word> inputs(buttons,buttons+count);
    // Menus, file select and the pause map are shared screens. Mirrors the
    // two-player behavior for every additional seat.
    if (coop_game_input_mask(session)==1)
        for (unsigned seat=1; seat<seats; ++seat) inputs[seat]=inputs[0];

    session.run_frame(inputs);
    std::vector<Room> after;
    std::vector<Word> energy_post_run;
    std::vector<Word> max_energy_post_run;
    std::vector<Byte> pose_after;
    after.reserve(seats);
    energy_post_run.reserve(seats);
    max_energy_post_run.reserve(seats);
    pose_after.reserve(seats);
    for (unsigned seat=0; seat<seats; ++seat) {
        const auto& b = bus(seat);
        after.emplace_back(b);
        const auto* ram = b.iwram_ptr();
        energy_post_run.push_back(read16(ram + equipment_offset));
        max_energy_post_run.push_back(read16(ram + equipment_offset + 2));
        pose_after.push_back(ram[samus_offset + 1]);
    }
    if (const char* trace=std::getenv("GBARECOMP_COOP_TRACE"); trace && *trace) {
        static unsigned last_mode=~0u;
        if (after[0].mode!=last_mode) {
            last_mode=after[0].mode;
            std::fprintf(stderr,"coop: seat0 mode=%u phase=%u area=%u room=%u seats=%u\n",
                         after[0].mode,after[0].phase,after[0].area,after[0].number,seats);
        }
        static bool last_playing=false;
        const bool playing=after[0].playing();
        if (playing && !last_playing)
            std::fprintf(stderr,"coop: gameplay seats=%u area=%u room=%u save_mask=%u\n",
                         seats,after[0].area,after[0].number,saving);
        last_playing=playing;
    }

    // Enemies belong to the room, not the pair. The lowest seat in a room is
    // its merge hub; each other player in that room folds into the hub in
    // seat order, so an actor damaged by any player keeps the most advanced
    // native state. The hub's live pre-merge snapshot is used for each fold,
    // preserving the existing hit/despawn rules.
    for (unsigned hub=0; hub<seats; ++hub) {
        if (!after[hub].playing() || is_omega_hangar(after[hub])) continue;
        bool is_hub=true;
        for (unsigned earlier=0; earlier<hub; ++earlier)
            if (after[earlier].shares_enemies(after[hub])) { is_hub=false; break; }
        if (!is_hub) continue;
        bool merged=false;
        for (unsigned other=hub+1; other<seats; ++other) {
            if (!after[hub].shares_enemies(after[other])) continue;
            // The first fold compares the hub's pre-frame snapshot; later
            // folds compare its already-advanced state so damage accumulates.
            const auto hub_before=merged ? sample_enemies(bus(hub)) : enemies_before[hub];
            share_enemies(bus(hub),bus(other),hub_before,enemies_before[other],
                before[hub].shares_enemies(after[hub]),before[other].shares_enemies(after[other]));
            merged=true;
        }
    }

    // Detect teammate item/upgrade/tank pickups before share_progress merges
    // them so multi-player attribution identifies the true picker.
    if (g_pickup_alerts_enabled && !progress_before.empty())
        detect_coop_pickups<mars>(session, seats, before, after, progress_before);

    // Permanent progress is global. The lowest playing seat is the hub; two
    // passes let a pickup found on any player reach every other player the
    // same frame without O(N^2) full-RAM comparisons.
    unsigned hub=seats;
    for (unsigned seat=0; seat<seats; ++seat)
        if (after[seat].playing()) { hub=seat; break; }
    if (hub<seats) {
        for (unsigned other=0; other<seats; ++other)
            if (other!=hub && after[other].playing())
                share_progress<mars>(bus(hub),bus(other),after[hub],after[other]);
        for (unsigned other=0; other<seats; ++other)
            if (other!=hub && after[other].playing())
                share_progress<mars>(bus(hub),bus(other),after[hub],after[other]);
    }

    sync_omega_hangar(session, seats, before, after, enemies_before);
    sync_ending_credits(session, seats, after);

    // Healthlink: share one energy pool across all players (off by default).
    if (g_coop_options & MF_COOP_OPT_HEALTHLINK) {
        bool max_increased = false;
        Word highest_max = 0;
        for (unsigned seat = 0; seat < seats; ++seat) {
            const Word cur_max = read16(bus(seat).iwram_ptr() + equipment_offset + 2);
            if (cur_max > max_energy_before[seat]) max_increased = true;
            if (after[seat].playing()) highest_max = std::max(highest_max, cur_max);
        }
        if (max_increased && highest_max > 0) {
            for (unsigned seat = 0; seat < seats; ++seat) {
                const bool syncable = (after[seat].mode == 1 && after[seat].phase != submode_dying) ||
                                      after[seat].mode == 3;
                if (!syncable) continue;
                auto* eq = bus(seat).iwram_ptr() + equipment_offset;
                const Word cap = read16(eq + 2);
                if (cap > 0) write16(eq, cap);
            }
        } else {
            unsigned active_ref = seats;
            int total_delta = 0;
            for (unsigned seat = 0; seat < seats; ++seat) {
                const bool active = before[seat].playing() && energy_before[seat] > 0 &&
                    (after[seat].playing() ||
                     (after[seat].mode == 1 && after[seat].phase == submode_dying));
                if (!active) continue;
                if (active_ref == seats) active_ref = seat;
                total_delta += int(energy_post_run[seat]) - int(energy_before[seat]);
            }
            if (active_ref < seats) {
                const int ref_cap = int(read16(bus(active_ref).iwram_ptr() + equipment_offset + 2));
                const int shared = std::clamp(int(energy_before[active_ref]) + total_delta,
                                              0, std::max(ref_cap, 0));
                for (unsigned seat = 0; seat < seats; ++seat) {
                    const bool syncable = (after[seat].mode == 1 && after[seat].phase != submode_dying) ||
                                          after[seat].mode == 3;
                    if (!syncable) continue;
                    auto* eq = bus(seat).iwram_ptr() + equipment_offset;
                    const int cap = int(read16(eq + 2));
                    write16(eq, Word(std::clamp(shared, 0, std::max(cap, 0))));
                }
            }
        }
    }

    // Deathlink: when any living player dies, every other player dies too
    // (off by default). Checking energy_before > 0 prevents bounce-back loops
    // when a paused teammate later unpauses with 0 energy.
    if (g_coop_options & MF_COOP_OPT_DEATHLINK) {
        unsigned dead_seat = seats;
        for (unsigned seat = 0; seat < seats; ++seat) {
            const bool was_alive = before[seat].mode == 1 &&
                                   before[seat].phase != submode_dying &&
                                   pose_before[seat] != pose_dying &&
                                   energy_before[seat] > 0;
            if (!was_alive) continue;
            const bool now_dead =
                (after[seat].mode == 1 &&
                 (after[seat].phase == submode_dying ||
                  pose_after[seat] == pose_dying ||
                  energy_post_run[seat] == 0)) ||
                after[seat].mode == mode_game_over ||
                after[seat].mode == mode_sr388_death;
            if (now_dead) {
                dead_seat = seat;
                break;
            }
        }
        if (dead_seat < seats) {
            for (unsigned seat = 0; seat < seats; ++seat) {
                if (seat == dead_seat) continue;
                const bool killable = (after[seat].mode == 1 && after[seat].phase != submode_dying) ||
                                      after[seat].mode == 3;
                if (!killable) continue;
                write16(bus(seat).iwram_ptr() + equipment_offset, 0);
            }
        }
    }

    if (saving && !native_save_in_progress(session)) {
        const unsigned source_seat=std::countr_zero(saving & 0xfu);
        if (source_seat<seats) {
            auto& source=bus(source_seat);
            for (unsigned seat=0; seat<seats; ++seat)
                if (seat!=source_seat) share_cartridge_save(source,bus(seat));
        }
    }
}

unsigned native_save_in_progress(GbaMultiplayerSession& session) {
    unsigned saving=0;
    for (unsigned seat=0; seat<session.input_count(); ++seat) {
        const auto& bus=session.input_machine(seat).bus;
        const auto* ram=bus.iwram_ptr();
        if (!Room(bus).playing() || !ram[disable_soft_reset_offset]) continue;
        // The save confirmation cursor stays alive for QuickSave stages
        // 0–3 and removes itself after the backup copy has finished.
        constexpr Byte save_cursor=38;
        for (unsigned i=0; i<sprite_count; ++i) {
            const auto* sprite=ram+sprites_offset+i*sprite_size;
            const Enemy cursor(sprite);
            if (cursor.active() && cursor.id==save_cursor &&
                (cursor.properties&Enemy::secondary) &&
                (sprite[0x24]==0x38 || sprite[0x24]==0x3a || sprite[0x24]==0x3c)) {
                saving|=1u<<seat;
                break;
            }
        }
    }
    return saving;
}

const Byte* rom_region(const GbaBus& bus, std::uint32_t address, std::size_t size) {
    if (address<0x08000000) return nullptr;
    const auto offset=address-0x08000000;
    if (offset>bus.rom_size() || size>bus.rom_size()-offset) return nullptr;
    return bus.rom_ptr()+offset;
}

constexpr unsigned screen_width=240, screen_height=160;
constexpr int object_width[3][4]={{8,16,32,64},{16,32,32,64},{8,8,16,32}};
constexpr int object_height[3][4]={{8,16,32,64},{8,8,16,32},{16,32,32,64}};
constexpr unsigned samus_palette_offset = 0x4d28;
constexpr unsigned samus_palette_length_offset = 0x4d88;
constexpr unsigned samus_vram_bytes = MfSamusTiles{}.size();

int signed_offset(unsigned encoded, unsigned range) {
    const int value=int(encoded&(range-1));
    return value<int(range/2) ? value : value-int(range);
}

// Match GbaPpu's 5 -> 8 bit expansion and apply a clean, luminance-preserving
// HSV hue rotation for remote players 2..4. Black outlines (low value) and
// neutral highlights (low saturation) stay untouched so sprites never get
// muddy halos or washed-out edges.
std::array<Byte, 3> decode_player_color(Word rgb, int hue_shift_deg) {
    const unsigned r5 = rgb & 31u;
    const unsigned g5 = (rgb >> 5) & 31u;
    const unsigned b5 = (rgb >> 10) & 31u;
    const Byte r = Byte((r5 << 3) | (r5 >> 2));
    const Byte g = Byte((g5 << 3) | (g5 >> 2));
    const Byte b = Byte((b5 << 3) | (b5 >> 2));
    if (hue_shift_deg == 0) return {r, g, b};
    const int max_c = std::max({int(r), int(g), int(b)});
    const int min_c = std::min({int(r), int(g), int(b)});
    const int delta = max_c - min_c;
    // Keep black outlines, deep shadows, and neutral whites/greys exact.
    if (max_c <= 24 || delta <= 16) return {r, g, b};
    float h = 0.0f;
    if (max_c == r)      h = 60.0f * float(int(g) - int(b)) / float(delta);
    else if (max_c == g) h = 60.0f * (2.0f + float(int(b) - int(r)) / float(delta));
    else                 h = 60.0f * (4.0f + float(int(r) - int(g)) / float(delta));
    h += float(hue_shift_deg);
    while (h < 0.0f) h += 360.0f;
    while (h >= 360.0f) h -= 360.0f;
    const float c = float(delta);
    const float sector = h / 60.0f;
    const float x = c * (1.0f - std::abs(std::fmod(sector, 2.0f) - 1.0f));
    const float m = float(min_c);
    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
    if (sector < 1.0f)      { rr = c; gg = x; bb = 0; }
    else if (sector < 2.0f) { rr = x; gg = c; bb = 0; }
    else if (sector < 3.0f) { rr = 0; gg = c; bb = x; }
    else if (sector < 4.0f) { rr = 0; gg = x; bb = c; }
    else if (sector < 5.0f) { rr = x; gg = 0; bb = c; }
    else                    { rr = c; gg = 0; bb = x; }
    return {
        Byte(std::clamp(int(rr + m + 0.5f), 0, 255)),
        Byte(std::clamp(int(gg + m + 0.5f), 0, 255)),
        Byte(std::clamp(int(bb + m + 0.5f), 0, 255)),
    };
}

// Hue rotation per player seat: P1 keeps authentic Samus colors; P2/P3/P4 get
// distinct, high-contrast suit palettes with black outlines preserved.
constexpr int player_hue_shifts[4] = {0, 140, 245, 65};

void draw_object(std::span<Byte> output, const GbaBus& remote, Word attr0, Word attr1, Word attr2,
                 int anchor_x, int anchor_y, bool flip_x, bool flip_y, unsigned palette,
                 int hue_shift_deg, const Byte* samus_sheet, const Byte* samus_pal,
                 unsigned samus_pal_colors, int clip_left, int clip_right) {
    if (output.size() % (screen_height * 3u) != 0) return;
    const int view_width = int(output.size() / (screen_height * 3u));
    if (view_width < int(screen_width) || view_width > 576) return;
    const int view_offset = (view_width - int(screen_width)) / 2;
    const unsigned shape=attr0>>14;
    if (shape==3 || (attr0&0x300)) return; // regular GBA OBJ graphics
    const int width=object_width[shape][attr1>>14];
    const int height=object_height[shape][attr1>>14];
    const int dx=signed_offset(attr1,512);
    const int dy=signed_offset(attr0,256);
    const int x=anchor_x+(flip_x ? -dx-width : dx);
    const int y=anchor_y+(flip_y ? -dy-height : dy);
    flip_x=flip_x!=bool(attr1&0x1000);
    flip_y=flip_y!=bool(attr1&0x2000);
    if (x>=clip_right || x+width<=clip_left || y>=int(screen_height) || y+height<=0) return;
    const bool depth8=attr0&0x2000;
    const unsigned tile_stride=(remote.io().raw()[0]&0x40) ? (width/8)*(depth8 ? 2 : 1) : 32;
    const unsigned first_tile=(attr2&0x3ff)&(depth8 ? ~1u : ~0u);
    const unsigned palette_start=depth8 ? 0 : (((attr2>>12)+palette)&15)*16;
    const auto* vram=remote.vram_ptr()+0x10000;
    const auto* colors=remote.pal_ptr()+0x200;
    std::array<std::array<Byte, 3>, 16> pal4{};
    if (!depth8) {
        for (unsigned c = 1; c < 16; ++c) {
            const unsigned idx = palette_start + c;
            const Word rgb = (samus_pal && idx < samus_pal_colors)
                ? read16(samus_pal + idx * 2)
                : read16(colors + idx * 2);
            pal4[c] = decode_player_color(rgb, hue_shift_deg);
        }
    }
    for (int out_y=std::max(0,y); out_y<std::min(int(screen_height),y+height); ++out_y) {
        const unsigned sy=flip_y ? height-1-(out_y-y) : out_y-y;
        for (int out_x=std::max(clip_left,x); out_x<std::min(clip_right,x+width); ++out_x) {
            const unsigned sx=flip_x ? width-1-(out_x-x) : out_x-x;
            const unsigned tile=first_tile+(sy/8)*tile_stride+(sx/8)*(depth8 ? 2 : 1);
            const unsigned row=(sy&7)*(depth8 ? 8 : 4);
            const unsigned offset=(tile*32+row+(depth8 ? sx&7 : (sx&7)/2))&0x7fff;
            unsigned color=(samus_sheet && offset<samus_vram_bytes) ? samus_sheet[offset] : vram[offset];
            if (!depth8) color=(color>>((sx&1)*4))&15;
            if (!color) continue;
            auto* dst=output.data()+(out_y*view_width+out_x+view_offset)*3;
            if (!depth8) {
                dst[0]=pal4[color][0];
                dst[1]=pal4[color][1];
                dst[2]=pal4[color][2];
            } else {
                const unsigned idx=palette_start+color;
                const Word rgb=(samus_pal && idx<samus_pal_colors)
                    ? read16(samus_pal+idx*2)
                    : read16(colors+idx*2);
                const auto c=decode_player_color(rgb,hue_shift_deg);
                dst[0]=c[0]; dst[1]=c[1]; dst[2]=c[2];
            }
        }
    }
}

void draw_oam(std::span<Byte> output, const GbaBus& remote, std::uint32_t address, int x, int y,
              bool flip_x=false, bool flip_y=false, unsigned palette=0, int hue_shift_deg=0,
              const Byte* samus_sheet=nullptr, const Byte* samus_pal=nullptr,
              unsigned samus_pal_colors=0, int clip_left=0, int clip_right=240) {
    const auto* header=rom_region(remote,address,2);
    if (!header || header[0]>32) return;
    const auto* data=rom_region(remote,address+2,header[0]*6);
    if (!data) return;
    // In GBA OAM, the lower index is in front when priorities coincide.
    for (unsigned i=header[0]; i>0; --i) {
        const auto* part=data+(i-1)*6;
        draw_object(output,remote,read16(part),read16(part+2),read16(part+4),x,y,
            flip_x,flip_y,palette,hue_shift_deg,samus_sheet,samus_pal,samus_pal_colors,
            clip_left,clip_right);
    }
}

using Color = std::array<Byte,3>;
constexpr Color map_label_background{12,19,38};
constexpr Color map_player_colors[]={{255,206,104},{118,234,255},
                                     {140,255,140},{255,140,255}};
constexpr std::string_view map_player_ids[]={"1","2","3","4"};
constexpr std::string_view map_area_names[]={"MAIN DECK", "SECTOR 1", "SECTOR 2", "SECTOR 3",
    "SECTOR 4", "SECTOR 5", "SECTOR 6"};

struct OutputView {
    int width = int(screen_width);
    int offset = 0;
};

OutputView output_view(std::span<Byte> output) {
    if (output.size() % (screen_height * 3u) != 0) return {0, 0};
    const int width = int(output.size() / (screen_height * 3u));
    if (width < int(screen_width) || width > 576) return {0, 0};
    return {width, (width - int(screen_width)) / 2};
}

void map_pixel(std::span<Byte> output, int x, int y, const Color& color,
               const OutputView& view) {
    if (x < -view.offset || y < 0 ||
        x >= view.width - view.offset || y >= int(screen_height)) return;
    std::copy(color.begin(),color.end(),
              output.data()+(y*view.width+x+view.offset)*3);
}

void map_pixel_blend(std::span<Byte> output, int x, int y, const Color& color,
                     unsigned alpha, const OutputView& view) {
    if (x < -view.offset || y < 0 ||
        x >= view.width - view.offset || y >= int(screen_height)) return;
    auto* dst = output.data() + (y * view.width + x + view.offset) * 3;
    const unsigned inv = 255u - alpha;
    dst[0] = Byte((unsigned(color[0]) * alpha + unsigned(dst[0]) * inv) / 255u);
    dst[1] = Byte((unsigned(color[1]) * alpha + unsigned(dst[1]) * inv) / 255u);
    dst[2] = Byte((unsigned(color[2]) * alpha + unsigned(dst[2]) * inv) / 255u);
}

const std::array<Byte, 5>* hud_glyph(char ch) {
    struct Glyph { char character; std::array<Byte, 5> rows; };
    static constexpr Glyph glyphs[] = {
        {'0', {7,5,5,5,7}}, {'1', {2,6,2,2,7}}, {'2', {7,1,7,4,7}}, {'3', {7,1,7,1,7}},
        {'4', {5,5,7,1,1}}, {'5', {7,4,7,1,7}}, {'6', {7,4,7,5,7}}, {'7', {7,1,2,2,2}},
        {'8', {7,5,7,5,7}}, {'9', {7,5,7,1,7}},
        {'A', {2,5,7,5,5}}, {'B', {6,5,6,5,6}}, {'C', {7,4,4,4,7}}, {'D', {6,5,5,5,6}},
        {'E', {7,4,6,4,7}}, {'F', {7,4,6,4,4}}, {'G', {7,4,5,5,7}}, {'H', {5,5,7,5,5}},
        {'I', {7,2,2,2,7}}, {'J', {1,1,1,5,7}}, {'K', {5,5,6,5,5}}, {'L', {4,4,4,4,7}},
        {'M', {5,7,7,5,5}}, {'N', {5,7,7,7,5}}, {'O', {7,5,5,5,7}}, {'P', {6,5,6,4,4}},
        {'Q', {7,5,5,7,3}}, {'R', {6,5,6,5,5}}, {'S', {7,4,7,1,7}}, {'T', {7,2,2,2,2}},
        {'U', {5,5,5,5,7}}, {'V', {5,5,5,5,2}}, {'W', {5,5,7,7,5}}, {'X', {5,5,2,5,5}},
        {'Y', {5,5,2,2,2}}, {'Z', {7,1,2,4,7}},
        {'-', {0,0,7,0,0}}, {':', {0,2,0,2,0}}, {'+', {0,2,7,2,0}}, {'/', {1,1,2,4,4}},
        {'!', {2,2,2,0,2}}, {'.', {0,0,0,0,2}}, {'_', {0,0,0,0,7}},
    };
    const auto* it = std::ranges::find(glyphs, ch, &Glyph::character);
    return it == std::end(glyphs) ? nullptr : &it->rows;
}

void draw_hud_text(std::span<Byte> output, int x, int y, const Color& color,
                   unsigned alpha, std::string_view text, const OutputView& view) {
    for (const char ch : text) {
        if (const auto* rows = hud_glyph(ch)) {
            for (unsigned r = 0; r < 5; ++r)
                for (unsigned c = 0; c < 3; ++c)
                    if ((*rows)[r] & (4u >> c))
                        map_pixel_blend(output, x + int(c), y + int(r), color, alpha, view);
        }
        x += 4;
    }
}

void draw_pickup_alerts(std::span<Byte> output, const OutputView& view) {
    if (!g_pickup_alerts_enabled || g_pickup_alerts.empty()) return;
    const std::size_t count = std::min(g_pickup_alerts.size(), kMaxVisibleAlerts);
    const std::size_t start = g_pickup_alerts.size() - count;
    int base_y = int(screen_height) - 12;
    for (std::size_t idx = g_pickup_alerts.size(); idx > start; --idx) {
        const auto& alert = g_pickup_alerts[idx - 1];
        const unsigned seat = std::min<unsigned>(alert.seat, std::size(map_player_colors) - 1);
        const Color& seat_col = map_player_colors[seat];
        const std::string tag = format_picker_tag(seat) + ": ";
        const int text_w = int(tag.size() + alert.label.size()) * 4 - 1;
        const int box_w = text_w + 8;
        const int box_h = 9;
        const int bx = (int(screen_width) - box_w) / 2;
        const int by = base_y;
        const unsigned alpha = alert.frames_left >= kPickupAlertFadeFrames
            ? 255u
            : static_cast<unsigned>((alert.frames_left * 255) / kPickupAlertFadeFrames);
        const unsigned bg_alpha = (alpha * 215u) / 255u;
        const unsigned border_alpha = (alpha * 235u) / 255u;
        for (int row = 0; row < box_h; ++row) {
            for (int col = 0; col < box_w; ++col) {
                const bool border = row == 0 || row == box_h - 1 || col == 0 || col == box_w - 1;
                map_pixel_blend(output, bx + col, by + row,
                                border ? seat_col : map_label_background,
                                border ? border_alpha : bg_alpha, view);
            }
        }
        draw_hud_text(output, bx + 4, by + 2, seat_col, alpha, tag, view);
        draw_hud_text(output, bx + 4 + int(tag.size()) * 4, by + 2,
                      Color{245, 252, 255}, alpha, alert.label, view);
        base_y -= box_h + 2;
    }
    for (auto it = g_pickup_alerts.begin(); it != g_pickup_alerts.end();) {
        if (--it->frames_left <= 0) it = g_pickup_alerts.erase(it);
        else ++it;
    }
}

void map_label(std::span<Byte> output, int x, int y, const Color& color,
               std::string_view text, const OutputView& view) {
    const int width = int(text.size()) * 4 + 1;
    for (int row = -1; row < 6; ++row)
        for (int col = -1; col < width - 1; ++col)
            map_pixel(output, x + col, y + row, map_label_background, view);
    draw_hud_text(output, x, y, color, 255u, text, view);
}

void draw_coop_map(std::span<Byte> output, const GbaBus& local, const GbaBus& remote,
                   const Room& local_room, const Room& remote_room, unsigned remote_seat,
                   const OutputView& view, const gbarecomp::GbaNetplayPresentationState& state) {
    const auto* l=local.iwram_ptr();
    const auto* r=remote.iwram_ptr();
    const int x=r[minimap_x_offset], y=r[minimap_y_offset];
    if ((!remote_room.playing() && remote_room.mode!=3) || remote_room.area>=area_count ||
        x>=32 || y>=32 || remote_seat>=std::size(map_player_colors)) return;
    const auto& color=map_player_colors[remote_seat];
    const std::string_view player_id=map_player_ids[remote_seat];
    if (local_room.playing() && local_room.area==remote_room.area) {
        const int dx=x-l[minimap_x_offset], dy=y-l[minimap_y_offset];
        // The three HUD map tiles start at native X=214. A completed wide
        // frame may have docked that group beside the right edge; restored or
        // incomplete mirrors retain the native label position.
        int map_x = 214;
        if (state.complete && state.width > int(screen_width) && !state.pillarbox)
            mf_widescreen_minimap_x(&local, &map_x);
        if (std::abs(dx)<=1 && std::abs(dy)<=1)
            map_label(output,map_x+11+dx*8,12+dy*8,color,player_id,view);
        return;
    }
    const auto* pause=l+pause_data_offset;
    if (local_room.mode!=3 || l[pause_phase_offset]!=2 || l[map_reason_offset]!=2 ||
        pause[0]!=0 || pause[0x28]!=0) return; // normal map tab, past its fade-in
    if (pause[0x212]!=remote_room.area) {
        // Each pause map shows a single area. Name the teammate's area while
        // they are on a different deck instead of pinning them to a wrong tile.
        std::array<char,12> label{'P',player_id[0],' '};
        const auto area=map_area_names[remote_room.area];
        std::copy(area.begin(),area.end(),label.begin()+3);
        map_label(output,8,16,color,{label.data(),3+area.size()},view);
        return;
    }
    const auto* io=local.io().raw();
    // Normalize the hardware scroll before subtracting it. Wrapping the
    // difference would put a tile just beyond the right edge on the left.
    const int map_x=x*8+4-signed_offset(read16(io+0x1c),512);
    const int map_y=y*8+4-signed_offset(read16(io+0x1e),512);
    const int clamped_x=std::clamp(map_x,7,232), clamped_y=std::clamp(map_y,18,139);
    map_label(output,clamped_x-1,clamped_y-2,color,player_id,view);
    const int dx=map_x<clamped_x ? -1 : map_x>clamped_x ? 1 : 0;
    const int dy=map_y<clamped_y ? -1 : map_y>clamped_y ? 1 : 0;
    if (dx || dy) {
        const int arrow_x=clamped_x+dx*5, arrow_y=clamped_y+dy*5;
        map_pixel(output,arrow_x,arrow_y,color,view);
        map_pixel(output,arrow_x-dx-dy,arrow_y-dy+dx,color,view);
        map_pixel(output,arrow_x-dx+dy,arrow_y-dy-dx,color,view);
    }
}

void enqueue_hires_oam(unsigned view_width, int view_offset, const GbaBus& remote,
                       std::uint32_t address, int anchor_x, int anchor_y,
                       std::uint32_t atlas_id, unsigned scale,
                       const Byte* samus_pal, unsigned samus_pal_colors,
                       int clip_left, int clip_right, unsigned default_prio = 2u) {
    const auto* header = rom_region(remote, address, 2);
    if (!header || header[0] > 32) return;
    const auto* data = rom_region(remote, address + 2, header[0] * 6);
    if (!data) return;
    const auto* colors = remote.pal_ptr() + 0x200;
    const bool obj_1d = (remote.io().raw()[0] & 0x40) != 0;
    for (unsigned i = header[0]; i > 0; --i) {
        const auto* part = data + (i - 1) * 6;
        const Word attr0 = read16(part);
        const Word attr1 = read16(part + 2);
        const Word attr2 = read16(part + 4);
        const unsigned shape = attr0 >> 14;
        if (shape == 3 || (attr0 & 0x300) || (attr0 & 0x2000)) continue;
        const int width = object_width[shape][attr1 >> 14];
        const int height = object_height[shape][attr1 >> 14];
        const int dx = signed_offset(attr1, 512);
        const int dy = signed_offset(attr0, 256);
        gba::HiresObjExternalDraw draw{};
        draw.sx = anchor_x + dx + view_offset;
        draw.sy = anchor_y + dy;
        draw.sw = width;
        draw.sh = height;
        draw.clip_left = clip_left + view_offset;
        draw.clip_right = clip_right + view_offset;
        draw.tile_num = attr2 & 0x3FFu;
        draw.vertical_stride = obj_1d ? static_cast<std::uint32_t>(width / 8) : 32u;
        draw.hflip = (attr1 & 0x1000) != 0;
        draw.vflip = (attr1 & 0x2000) != 0;
        draw.atlas_id = atlas_id;
        draw.tile_count = 128u;
        draw.scale = scale;
        // Match SamusDraw priority: 1 when gSamusOnTopOfBackgrounds is active
        // (such as the final hangar bay), otherwise 2.
        const unsigned prio = (attr2 >> 10) & 3u;
        draw.key = static_cast<std::uint16_t>((prio > 0 ? prio : default_prio) * 256u + 127u);
        draw.respect_occlusion = true;
        const unsigned palette_start = ((attr2 >> 12) & 15u) * 16u;
        for (unsigned c = 0; c < 16; ++c) {
            const unsigned idx = palette_start + c;
            const Word rgb = (samus_pal && idx < samus_pal_colors)
                ? read16(samus_pal + idx * 2)
                : read16(colors + idx * 2);
            draw.palette_rgb555[c * 2] = Byte(rgb & 0xff);
            draw.palette_rgb555[c * 2 + 1] = Byte((rgb >> 8) & 0xff);
        }
        gba::append_hires_obj_external(view_width, screen_height, draw);
    }
}

void compose_coop(GbaMultiplayerSession& session, unsigned seat, Byte* pixels, std::size_t size,
                  const gbarecomp::GbaNetplayPresentationState& state) {
    const std::span output(pixels,size);
    const OutputView view=output_view(output);
    if (view.width<int(screen_width) || seat>=session.input_count()) return;
    gba::clear_hires_obj_external(static_cast<unsigned>(view.width), screen_height);
    const bool margins_active = state.complete && !state.pillarbox;
    const int clip_left = margins_active && !state.pillarbox_left
                              ? -view.offset : 0;
    const int clip_right = margins_active && !state.pillarbox_right
                               ? view.width-view.offset : int(screen_width);
    const auto& local=session.input_machine(seat).bus;
    const Room local_room(local);
    for (unsigned remote_seat=0; remote_seat<session.input_count(); ++remote_seat) {
        if (remote_seat==seat) continue;
        const auto& remote=session.input_machine(remote_seat).bus;
        const Room remote_room(remote);
        draw_coop_map(output,local,remote,local_room,remote_room,remote_seat,view,state);
        if (!local_room.playing() || !remote_room.playing() ||
            !local_room.same_location(remote_room)) continue;
        const auto* r=remote.iwram_ptr();
        if (r[hide_samus_offset]) continue;
        const int camera_x=read16(local.iwram_ptr()+camera_offset)/4;
        const int camera_y=read16(local.iwram_ptr()+camera_offset+2)/4;
        for (unsigned i=0; i<projectile_count; ++i) {
            const auto* p=r+projectiles_offset+i*projectile_size;
            if (!(p[0]&1) || (p[0]&4)) continue;
            const int x=read16(p+10)/4-camera_x;
            const int y=read16(p+8)/4-camera_y;
            if (x < clip_left-64 || x >= clip_right+64 ||
                y < -64 || y >= int(screen_height)+64) continue;
            const auto frame=rom_region(remote,read32(p+4)+std::uint32_t(read16(p+12))*8,4);
            if (frame) draw_oam(output,remote,read32(frame),x,y,p[0]&0x40,p[0]&0x20,p[17],
                                0,nullptr,nullptr,0,clip_left,clip_right);
        }
        const auto* samus=r+samus_offset;
        const auto* graphics=r+mf_samus_graphics_offset;
        int x=read16(samus+22)/4-camera_x;
        int y=read16(samus+24)/4-camera_y+2;
        const Word slope=read16(samus+30);
        if (samus[1]>=12 && samus[1]<=15) {
            if (slope) y+=2;
        } else if (slope&0x30) {
            x+=(slope&0x10) ? 2 : -2;
            y+=1;
        }
        const auto arm=read32(graphics+0x28);
        const auto placement=read16(graphics+0x26);
        MfSamusTiles samus_sheet;
        const auto& peer_skin = mf_peer_skin(remote_seat);
        // Loopback two-window co-op has no lobby skin exchange, but both
        // windows share this machine's pack file: use it for the remote
        // (hue-shifted below so the two Samuses stay distinguishable).
        const bool fallback_pack = peer_skin.empty() && g_local_coop_active;
        const auto& skin = fallback_pack ? mf_local_skin() : peer_skin;
        mf_samus_tiles(remote, samus_sheet, skin);
        const unsigned pal_bytes = std::min<unsigned>(read16(r + samus_palette_length_offset), 96u);
        const unsigned pal_colors = pal_bytes / 2u;
        const Byte* samus_pal = pal_colors ? (r + samus_palette_offset) : nullptr;
        std::array<Byte,96> custom_palette{};
        if (samus_pal && !skin.empty()) {
            mf_samus_palettes(remote, skin, samus_pal, custom_palette.data(), pal_colors / 16u);
            samus_pal = custom_palette.data();
        }
        const int hue_shift = (skin.empty() || fallback_pack) ? player_hue_shifts[remote_seat] : 0;
        if (fallback_pack && skin.scale() > 1 && hue_shift &&
            samus_pal == custom_palette.data()) {
            // The hires path draws from the palette directly (no per-draw
            // hue parameter), so bake the shift in; the 1x path applies
            // hue_shift inside draw_oam instead.
            for (unsigned c = 1; c < pal_colors; ++c) {
                const Word rgb = read16(custom_palette.data() + c * 2u);
                const auto shifted = decode_player_color(rgb, hue_shift);
                const Word out = static_cast<Word>(
                    (shifted[0] * 31 / 255) | ((shifted[1] * 31 / 255) << 5) |
                    ((shifted[2] * 31 / 255) << 10));
                custom_palette[c * 2u] = Byte(out & 0xff);
                custom_palette[c * 2u + 1u] = Byte(out >> 8);
            }
        }
        const unsigned default_prio = local.iwram_ptr()[samus_on_top_offset] ? 1u : 2u;
        if (skin.scale() > 1) {
            thread_local std::vector<Byte> peer_hires;
            mf_samus_hires_tiles(remote, peer_hires, skin);
            const std::uint32_t atlas_id = gba::add_hires_obj_external_atlas(
                static_cast<unsigned>(view.width), screen_height,
                peer_hires.data(), 128u, skin.scale());
            const std::uint32_t body_oam_addr = read32(graphics);
            MfSkinPack::ResolvedFrame rf{};
            const std::uint32_t body_gfx_addr = read32(graphics + 0x04);
            const std::uint32_t legs_gfx_addr = read32(graphics + 0x14);
            auto rom_off = [](std::uint32_t a) { return a >= 0x08000000u ? a - 0x08000000u : 0u; };
            const bool has_full = body_oam_addr >= 0x08000000u &&
                skin.find_frame(body_oam_addr - 0x08000000u, rf,
                                rom_off(body_gfx_addr), rom_off(legs_gfx_addr),
                                (r[mf_samus_weapon_highlight_offset] & 1u) != 0);
            // Frame art that draws its own cannon hides the game's arm layer.
            const bool draw_arm = !(has_full &&
                mf_skin_hides_cannon(rf.hide_arm_cannon, rf.armed_cannon, r));
            if ((placement & 0x1000) && draw_arm)
                enqueue_hires_oam(static_cast<unsigned>(view.width), view.offset, remote, arm, x, y,
                                  atlas_id, skin.scale(), samus_pal, pal_colors,
                                  clip_left, clip_right, default_prio);
            if (has_full) {
                const std::uint32_t fs_atlas = gba::add_hires_obj_external_sprite(
                    static_cast<unsigned>(view.width), screen_height,
                    rf.pixels_4bpp, rf.width, rf.height, skin.scale());
                gba::HiresObjExternalDraw draw{};
                draw.sx = x + view.offset;
                draw.sy = y;
                draw.clip_left = clip_left + view.offset;
                draw.clip_right = clip_right + view.offset;
                draw.hflip = rf.hflip;
                draw.vflip = rf.vflip;
                draw.atlas_id = fs_atlas;
                draw.scale = skin.scale();
                draw.key = static_cast<std::uint16_t>(default_prio * 256u + 127u);
                draw.respect_occlusion = true;
                draw.is_full_sprite = true;
                draw.fs_offset_x = rf.offset_x;
                draw.fs_offset_y = rf.offset_y;
                draw.fs_width = rf.width;
                draw.fs_height = rf.height;
                const auto* colors = remote.pal_ptr() + 0x200;
                for (unsigned c = 0; c < 16u; ++c) {
                    const Word rgb = (samus_pal && c < pal_colors)
                        ? read16(samus_pal + c * 2u)
                        : read16(colors + c * 2u);
                    draw.palette_rgb555[c * 2u] = Byte(rgb & 0xff);
                    draw.palette_rgb555[c * 2u + 1u] = Byte((rgb >> 8) & 0xff);
                }
                gba::append_hires_obj_external(static_cast<unsigned>(view.width), screen_height, draw);
            } else {
                enqueue_hires_oam(static_cast<unsigned>(view.width), view.offset, remote, body_oam_addr, x, y,
                                  atlas_id, skin.scale(), samus_pal, pal_colors,
                                  clip_left, clip_right, default_prio);
            }
            if ((placement & 0x2000) && draw_arm)
                enqueue_hires_oam(static_cast<unsigned>(view.width), view.offset, remote, arm, x, y,
                                  atlas_id, skin.scale(), samus_pal, pal_colors,
                                  clip_left, clip_right, default_prio);
        } else {
            if (placement&0x1000)
                draw_oam(output,remote,arm,x,y,false,false,0,hue_shift,samus_sheet.data(),samus_pal,pal_colors,
                         clip_left,clip_right);
            draw_oam(output,remote,read32(graphics),x,y,false,false,0,hue_shift,samus_sheet.data(),samus_pal,pal_colors,
                     clip_left,clip_right);
            if (placement&0x2000)
                draw_oam(output,remote,arm,x,y,false,false,0,hue_shift,samus_sheet.data(),samus_pal,pal_colors,
                         clip_left,clip_right);
        }
    }
    draw_pickup_alerts(output, view);
}

int coop_music_playback_active() {
    auto* bus = gbarecomp::active_bus();
    return (bus && bus->audio().playback_active()) ? 1 : 0;
}

void coop_session_init(std::uint32_t game_options, unsigned local_seat) {
    g_coop_options = game_options;
    g_coop_local_seat = local_seat;
    g_local_coop_active = gbarecomp_seam::mf_local_coop_active();
    g_pickup_alerts_enabled = mf_coop_pickup_alerts_enabled();
    reset_pickup_alerts();
    mf_music_reload();
    mf_music_netplay_begin(&coop_music_playback_active);
    gba::GbaAudio::HostOverlayFilter filter{};
    filter.active = &mf_music_netplay_filter_active;
    filter.read_fifo_word = &mf_music_netplay_read_fifo_word;
    filter.psg_mute_mask = &mf_music_netplay_psg_mute_mask;
    gba::GbaAudio::set_host_overlay_filter(filter);
}

void coop_session_shutdown() {
    gba::GbaAudio::set_host_overlay_filter({});
    mf_music_netplay_end();
    reset_pickup_alerts();
    g_coop_options = 0;
}

void coop_audio_overlay_mix(GbaMultiplayerSession& session, unsigned seat,
                            std::int16_t* samples, std::size_t frames) {
    if (!samples || frames == 0 || seat >= session.input_count()) return;
    auto* prev = gbarecomp::active_bus();
    gbarecomp::set_active_bus(&session.input_machine(seat).bus);
    mf_music_netplay_mix(samples, frames);
    gbarecomp::set_active_bus(prev);
}
} // namespace

bool mf_is_mars_rom(const std::uint8_t* rom, std::size_t size) {
    return verify_mars_rom(rom, size);
}

void mf_configure_coop(gbarecomp::GbaNetplayLaunch& launch) {
    launch.setup_instance=[](gbarecomp::GbaInstance& instance) {
        mf_widescreen_register_bus(&instance.bus);
        instance.execution.interpret_missing_rom=true;
        instance.execution.force_interp=[](std::uint32_t, int) { return 1; };
        instance.execution.interpret_all=true;
    };
    launch.view_policy.supported=true;
    launch.view_policy.max_view_width=284;
    launch.view_policy.max_adaptive_view_width=304;
    launch.view_policy.adaptive_supported=true;
    launch.view_policy.share_native_text_background=true;
    launch.view_policy.init=mf_widescreen_init;
    launch.view_policy.frame=mf_widescreen_frame;
    launch.view_policy.reset=[] { mf_widescreen_init(0,0); };
    launch.game_rules.rom_init=[](const std::uint8_t* rom, std::size_t size) {
        mf_widescreen_set_rom(rom, size);
        mf_skin_begin_rom(rom, size);
    };
    launch.game_rules.session_init=coop_session_init;
    launch.game_rules.session_shutdown=coop_session_shutdown;
    launch.game_rules.shared_cartridge=true;
    launch.game_rules.immediate_rollback=true;
    launch.game_rules.independent_machines=true;
    launch.game_rules.run_frame=coop_frame<false>;
    launch.game_rules.game_input_mask=coop_game_input_mask;
    launch.game_rules.compose=compose_coop;
    launch.game_rules.audio_overlay_mix=coop_audio_overlay_mix;
    launch.game_rules.save_in_progress=native_save_in_progress;
    launch.game_rules.patch_rom=[](std::uint8_t* rom, std::size_t size) {
        mf_apply_quit_patch(rom,size,true);
        if (g_coop_options & MF_COOP_OPT_INSTANT_PICKUPS) {
            std::string error;
            if (mf_apply_text_no_freeze(rom, size, &error))
                std::fprintf(stderr, "coop: instant pickups applied in memory\n");
            else if (!error.empty())
                std::fprintf(stderr, "coop: instant pickups skipped: %s\n", error.c_str());
        }
    };
    launch.game_rules.quit_stage=[](GbaMultiplayerSession& session, unsigned seat) {
        return mf_quit_prompt_stage(session.input_machine(seat).bus.iwram_ptr());
    };
    launch.game_rules.host_overlay = mf_lighting_overlay;
    launch.verify_alternate_rom=verify_alternate_rom;
    launch.configure_alternate_rom=[](gbarecomp::GbaNetplayLaunch& alternate,
                                       const gbarecomp::GbaNetplayBoot& boot) {
        const auto& rom=*boot.rom;
        if (verify_mars_rom(rom.data(),rom.size()))
            alternate.game_rules.run_frame=coop_frame<true>;
    };
}
