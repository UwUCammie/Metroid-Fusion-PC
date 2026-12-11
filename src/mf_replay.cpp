// mf_replay.cpp - run replay recording (see mf_replay.h).
//
// Read-only sampling from guest RAM mirrors mf_sax.cpp's layout constants
// (USA/compatible ROMs): game mode, current area/room, Samus position in
// sub-pixels, the room entry's minimap origin and clip size, and the
// sector minimap tilemap in EWRAM. Nothing here writes guest memory.

#include "mf_replay.h"

#include "launcher_ini.h"
#include "recomp_runtime_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

extern "C" uint8_t bus_read_u8(uint32_t addr);
extern "C" uint16_t bus_read_u16(uint32_t addr);

namespace {

constexpr std::uint32_t kGameMode = 0x03000BDE;  // gMainGameMode (s16)
constexpr std::int16_t kModeInGame = 1;
constexpr std::int16_t kModeEnding = 9;
constexpr std::uint32_t kCurrentArea = 0x0300002C;
constexpr std::uint32_t kCurrentRoom = 0x0300002D;
constexpr std::uint32_t kCurrentRoomEntry = 0x030000A4;
constexpr std::uint32_t kRoomMapX = kCurrentRoomEntry + 0x0E;
constexpr std::uint32_t kRoomMapY = kCurrentRoomEntry + 0x0F;
constexpr std::uint32_t kClipWidth = 0x030000A0;
constexpr std::uint32_t kClipHeight = 0x030000A2;
constexpr std::uint32_t kSamusData = 0x03001244;
constexpr std::uint32_t kSamusX = kSamusData + 0x16;
constexpr std::uint32_t kSamusY = kSamusData + 0x18;
// The visited minimap (fills in as the player explores), not the static
// layout copy at 0x02034800: EWRAM 0x34000 in the decomp layout.
constexpr std::uint32_t kMinimapData = 0x02034000;
constexpr std::uint32_t kMinimapLayout = 0x02034800;  // full sector layout copy
// 0 until the first room since entering gameplay (file load, new game,
// game over) has loaded: its rising edge marks a (re)spawn into a file.
constexpr std::uint32_t kFirstRoomLoaded = 0x03000BE3;
constexpr std::uint32_t kMostRecentSaveFile = 0x03000B8D;  // save slot in use (0-5)
constexpr std::uint32_t kEquipment = 0x03001310;       // gEquipment
constexpr std::uint32_t kMarsPermanent = 0x0300003B;   // MARS permanent upgrades
constexpr int kMapDim = 32;
constexpr std::uint16_t kMapEmpty = 0xA0;
constexpr std::uint64_t kTicksPerSample = 15;  // host ticks (~60 Hz)
constexpr std::size_t kMaxSamples = 2000000;

constexpr const char* kRecordItem = "fusion.record_replay";
constexpr const char* kExportItem = "fusion.export_replay";
constexpr const char* kResetItem = "fusion.replay_reset";
constexpr const char* kAreas[7] = {"Main Deck",   "Sector 1 (SRX)", "Sector 2 (TRO)",
                                   "Sector 3 (PYR)", "Sector 4 (AQA)", "Sector 5 (ARC)",
                                   "Sector 6 (NOC)"};

std::string g_config_path;
bool g_enabled = true;
MfReplayData g_data;
std::uint64_t g_ticks = 0;
std::uint64_t g_last_sample_tick = 0;
float g_elapsed = 0.0f;  // in-game seconds sampled so far
bool g_exported_ending = false;
std::size_t g_checkpointed_samples = 0;
std::size_t g_checkpointed_map_events = 0;
std::size_t g_checkpointed_item_events = 0;
bool g_checkpointed_beaten = false;
std::size_t g_last_exported_samples = 0;
bool g_last_exported_beaten = false;
bool g_seen_in_game = false;
std::uint64_t g_out_ticks = 0;
bool g_mars = false;
std::array<std::vector<std::uint16_t>, 7> g_last_map;
std::array<bool, 7> g_map_seen{};

struct ProgressSnap {
    std::uint8_t beams = 0, weapons = 0, suit = 0, security = 0;
    int max_energy = 0, max_missiles = 0, max_pbs = 0, metroids = 0;
    bool operator==(const ProgressSnap&) const = default;
};
ProgressSnap g_prev_progress;
bool g_prev_progress_valid = false;
bool g_prev_first_room = false;
// Run stamp (replays/current.stamp): ROM fingerprint + save slot the
// checkpoint belongs to, so another ROM's or file's recording is never
// resumed into this run.
std::uint64_t g_rom_fp = 0;
int g_stamp_slot = -1;

// The file-select Samus helmet (16x16), extracted from the ROM at init so
// the exported viewer can mark Samus with it instead of a drawn head.
bool g_helmet_ok = false;
std::uint8_t g_helmet_px[256] = {};
std::uint16_t g_helmet_pal[16] = {};

bool lz77_decompress_replay(const std::uint8_t* src, std::size_t avail,
                            std::vector<std::uint8_t>& out) {
    if (!src || avail < 4 || src[0] != 0x10) return false;
    const std::size_t size = src[1] | (src[2] << 8) | (src[3] << 16);
    if (!size || size > 0x10000) return false;
    out.clear();
    std::size_t i = 4;
    while (out.size() < size) {
        if (i >= avail) return false;
        const std::uint8_t flags = src[i++];
        for (int bit = 0; bit < 8 && out.size() < size; ++bit) {
            if (flags & (0x80u >> bit)) {
                if (i + 2 > avail) return false;
                const unsigned len = (src[i] >> 4) + 3;
                const unsigned disp = (((src[i] & 0xF) << 8) | src[i + 1]) + 1;
                i += 2;
                if (disp > out.size()) return false;
                for (unsigned n = 0; n < len; ++n) out.push_back(out[out.size() - disp]);
            } else {
                if (i >= avail) return false;
                out.push_back(src[i++]);
            }
        }
    }
    return out.size() == size;
}

void load_helmet(const std::uint8_t* rom, std::size_t size) {
    // File-select OBJ graphics/palette in the USA layout (mirrors mf_sax's
    // map icon): LZ77 tile data, helmet at tile 0xDE in 2D mapping.
    constexpr std::size_t kGfx = 0x73DC20, kPal = 0x73C544;
    if (!rom || kGfx >= size || kPal + 32 > size) return;
    std::vector<std::uint8_t> tiles;
    if (!lz77_decompress_replay(rom + kGfx, size - kGfx, tiles) ||
        tiles.size() != 0x4000)
        return;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const std::uint32_t tile = 0xDE + (y / 8) * 32 + x / 8;
            const std::uint8_t b = tiles[tile * 32 + (y % 8) * 4 + (x % 8) / 2];
            g_helmet_px[y * 16 + x] = (x & 1) ? b >> 4 : b & 0xF;
        }
    std::memcpy(g_helmet_pal, rom + kPal, sizeof(g_helmet_pal));
    // Proper red (not orange): the file-select row's dome shading is
    // blue. Shift blue-dominant entries to saturated red at the same
    // value (brightness), so the shading survives in red; the visor
    // greens and highlights stay as they were.
    for (int i = 1; i < 16; ++i) {
        const std::uint16_t c = g_helmet_pal[i];
        const int r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;  // BGR555
        if (!(b > r && b > g)) continue;
        const int v = b;
        const int nr = v, ng = (v * 3 + 8) / 16, nb = (v + 15) / 16;
        g_helmet_pal[i] = static_cast<std::uint16_t>((nr << 10) | (ng << 5) | nb);
    }
    g_helmet_ok = true;
}

// Detailed sector maps (stitched room art) the viewer draws its route
// over: the source WebPs at native size in assets/maps, with the
// minimap tile (one screen = 240x160 native px) origin in the image,
// calibrated per sector against the ROM's minimap layout blobs.
// Native resolution keeps zoomed views crisp.
struct MapBaseDef {
    const char* file;
    float ox, oy, tw, th;
    int iw, ih;
};
constexpr MapBaseDef kMapBases[7] = {
    {"main_deck.webp", -480.0f, 0.0f, 240.0f, 160.0f, 5760, 3520},
    {"sector1.webp", -240.0f, 0.0f, 240.0f, 160.0f, 4080, 2080},
    {"sector2.webp", 0.0f, 0.0f, 240.0f, 160.0f, 4560, 2400},
    {"sector3.webp", 0.0f, 0.0f, 240.0f, 160.0f, 5040, 2080},
    {"sector4.webp", 0.0f, 0.0f, 240.0f, 160.0f, 5520, 2400},
    {"sector5.webp", 0.0f, -160.0f, 240.0f, 160.0f, 5536, 1760},
    {"sector6.webp", 0.0f, -160.0f, 240.0f, 160.0f, 3600, 1920},
};

std::string base64_encode(const std::uint8_t* data, std::size_t len) {
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const unsigned n = std::min<std::size_t>(3, len - i);
        unsigned v = data[i] << 16;
        if (n > 1) v |= data[i + 1] << 8;
        if (n > 2) v |= data[i + 2];
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += n > 1 ? kAlphabet[(v >> 6) & 63] : '=';
        out += n > 2 ? kAlphabet[v & 63] : '=';
    }
    return out;
}

std::filesystem::path find_map_file(const MapBaseDef& def) {
    std::vector<std::filesystem::path> dirs;
    if (!g_config_path.empty())
        dirs.push_back(std::filesystem::path(g_config_path).parent_path());
    std::error_code ec;
    dirs.push_back(std::filesystem::current_path(ec));
    for (const auto& dir : dirs) {
        if (dir.empty()) continue;
        for (const char* sub : {"assets/maps", "maps"}) {
            const auto p = dir / sub / def.file;
            if (std::filesystem::exists(p, ec)) return p;
        }
    }
    return {};
}

std::uint8_t r8(std::uint32_t addr) { return bus_read_u8(addr); }
std::uint16_t r16(std::uint32_t addr) { return bus_read_u16(addr); }

std::string trim_text(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

bool read_record_enabled() {
    std::ifstream f(g_config_path);
    std::string line;
    bool in_section = false;
    while (std::getline(f, line)) {
        line = trim_text(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            in_section = line == "[MetroidFusion]";
            continue;
        }
        if (!in_section) continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos || trim_text(line.substr(0, eq)) != "record_replay")
            continue;
        return trim_text(line.substr(eq + 1)) != "0";
    }
    return true;  // recording is on unless turned off
}

// MARS randomizer detection, mirroring mf_tracker.cpp: valid patcher
// pointers in the 0x7FF000 table (0xFF padding in the retail ROM).
bool detect_mars(const std::uint8_t* rom, std::size_t size) {
    if (!rom || size < 0x800000 || std::memcmp(rom + 0xAC, "AMTE", 4) != 0)
        return false;
    auto rom_ptr = [&](std::uint32_t at) -> std::size_t {
        if (at + 4 > size) return 0;
        std::uint32_t p = 0;
        std::memcpy(&p, rom + at, 4);
        if (p < 0x08000000u || p >= 0x08000000u + size) return 0;
        return p - 0x08000000u;
    };
    const std::size_t tank_inc = rom_ptr(0x7FF00C);
    const std::size_t metroids = rom_ptr(0x7FF010);
    return rom_ptr(0x7FF000) && rom_ptr(0x7FF008) && tank_inc && metroids &&
           tank_inc + 10 <= size && metroids + 2 <= size;
}

ProgressSnap read_progress() {
    ProgressSnap p;
    p.max_energy = r16(kEquipment + 2);
    p.max_missiles = r16(kEquipment + 6);
    p.max_pbs = r8(kEquipment + 9);
    p.beams = r8(kEquipment + 0xA);
    p.weapons = r8(kEquipment + 0xB);
    p.suit = r8(kEquipment + 0xC) & 0x7F;  // not the SA-X suit bit
    const std::uint8_t level = r8(kEquipment + 0xD);
    if (g_mars) {
        p.security = level;  // MARS: one bit per level
        p.beams = static_cast<std::uint8_t>(p.beams | r8(kMarsPermanent));
        p.weapons = static_cast<std::uint8_t>(p.weapons | r8(kMarsPermanent + 1));
        p.suit = static_cast<std::uint8_t>(p.suit | (r8(kMarsPermanent + 2) & 0x7F));
        p.metroids = r8(kMarsPermanent + 3);
    } else if (level <= 4) {
        p.security = static_cast<std::uint8_t>((2u << level) - 1u);
    }
    return p;
}

// Equipment bit names in decomp order (include/constants/samus.h).
constexpr const char* kBeamNames[5] = {"Charge Beam", "Wide Beam", "Plasma Beam",
                                       "Wave Beam", "Ice Beam"};
constexpr const char* kWeaponNames[6] = {"Missiles", "Super Missiles", "Ice Missiles",
                                         "Diffusion Missiles", "Bombs", "Power Bombs"};
constexpr const char* kSuitNames[7] = {"Hi-Jump Boots", "Speed Booster", "Space Jump",
                                       "Screw Attack", "Varia Suit", "Gravity Suit",
                                       "Morph Ball"};

void emit_item_event(const MfReplaySample& sample, const std::string& name) {
    if (g_data.item_events.size() >= 200000) return;
    g_data.item_events.push_back({sample.t, sample.area, sample.mx, sample.my, name});
}

void diff_progress(const ProgressSnap& prev, const ProgressSnap& cur,
                   const MfReplaySample& sample) {
    auto bits = [&](std::uint8_t was, std::uint8_t now, const char* const* names,
                    int count) {
        for (int i = 0; i < count && i < 8; ++i)
            if ((now & (1u << i)) && !(was & (1u << i))) emit_item_event(sample, names[i]);
    };
    bits(prev.beams, cur.beams, kBeamNames, 5);
    bits(prev.weapons, cur.weapons, kWeaponNames, 6);
    bits(prev.suit, cur.suit, kSuitNames, 7);
    for (int i = 0; i < 8; ++i)
        if ((cur.security & (1u << i)) && !(prev.security & (1u << i)))
            emit_item_event(sample, "Security Level " + std::to_string(i));
    auto tanks = [&](int delta, int per, const char* name) {
        if (delta <= 0 || per <= 0) return;
        const int count = std::min(delta / per, 20);
        for (int i = 0; i < count; ++i) emit_item_event(sample, name);
    };
    tanks(cur.max_energy - prev.max_energy, 100, "Energy Tank");
    tanks(cur.max_missiles - prev.max_missiles, 5, "Missile Tank");
    tanks(cur.max_pbs - prev.max_pbs, 1, "Power Bomb Tank");
    tanks(cur.metroids - prev.metroids, 1, "Infant Metroid");
}

std::filesystem::path replay_export_path() {
    std::error_code ec;
    std::filesystem::path dir = g_config_path.empty()
                                    ? std::filesystem::current_path(ec)
                                    : std::filesystem::path(g_config_path).parent_path();
    if (dir.empty()) dir = std::filesystem::current_path(ec);
    dir /= "replays";
    std::filesystem::create_directories(dir, ec);
    // One latest export, overwritten each time, instead of a pile of
    // timestamped snapshots (mf_replay_write_html removes any older
    // replay_*.html files beside it).
    return dir / "replay.html";
}

std::filesystem::path checkpoint_path() {
    std::error_code ec;
    std::filesystem::path dir = g_config_path.empty()
                                    ? std::filesystem::current_path(ec)
                                    : std::filesystem::path(g_config_path).parent_path();
    if (dir.empty()) dir = std::filesystem::current_path(ec);
    return dir / "replays" / "current.mfrec";
}

std::filesystem::path stamp_path() {
    return checkpoint_path().parent_path() / "current.stamp";
}

std::uint64_t rom_fingerprint(const std::uint8_t* rom, std::size_t size) {
    if (!rom || !size) return 0;
    std::uint64_t h = 1469598103934665603ULL;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= rom[i];
        h *= 1099511628211ULL;
    }
    return h ^ size;
}

bool read_stamp(std::uint64_t& rom_fp, int& slot) {
    std::ifstream f(stamp_path());
    std::string line;
    if (!std::getline(f, line)) return false;
    unsigned long long v = 0;
    char extra = 0;
    if (std::sscanf(line.c_str(), "%llx %d %c", &v, &slot, &extra) != 2) return false;
    rom_fp = v;
    return true;
}

bool write_stamp() {
    if (!g_rom_fp) return false;
    std::error_code ec;
    std::filesystem::create_directories(stamp_path().parent_path(), ec);
    std::ofstream f(stamp_path(), std::ios::trunc);
    if (!f) return false;
    f << std::hex << g_rom_fp << std::dec << ' ' << g_stamp_slot << "\n";
    return static_cast<bool>(f);
}

bool write_sample_record(std::ofstream& f, const MfReplaySample& s) {
    char rec[17];
    rec[0] = 'S';
    std::memcpy(rec + 1, &s.t, 4);
    rec[5] = static_cast<char>(s.area);
    rec[6] = static_cast<char>(s.room);
    rec[7] = s.brk ? 1 : 0;
    rec[8] = 0;
    std::memcpy(rec + 9, &s.mx, 4);
    std::memcpy(rec + 13, &s.my, 4);
    f.write(rec, sizeof(rec));
    return static_cast<bool>(f);
}

bool write_map_event_record(std::ofstream& f, const MfReplayMapEvent& e) {
    char rec[10];
    rec[0] = 'D';
    std::memcpy(rec + 1, &e.t, 4);
    rec[5] = static_cast<char>(e.area);
    std::memcpy(rec + 6, &e.index, 2);
    std::memcpy(rec + 8, &e.value, 2);
    f.write(rec, sizeof(rec));
    return static_cast<bool>(f);
}

bool write_item_event_record(std::ofstream& f, const MfReplayItemEvent& e) {
    char rec[15];
    rec[0] = 'I';
    std::memcpy(rec + 1, &e.t, 4);
    rec[5] = static_cast<char>(e.area);
    std::memcpy(rec + 6, &e.mx, 4);
    std::memcpy(rec + 10, &e.my, 4);
    const std::size_t len = std::min<std::size_t>(e.name.size(), 255);
    rec[14] = static_cast<char>(len);
    f.write(rec, sizeof(rec));
    f.write(e.name.data(), static_cast<std::streamsize>(len));
    return static_cast<bool>(f);
}

// Appends any not-yet-checkpointed samples (and the latest minimaps) to
// replays/current.mfrec, so quitting mid-run loses at most the tail.
void checkpoint_append() {
    if (g_config_path.empty()) return;
    const auto path = checkpoint_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const bool exists = std::filesystem::exists(path, ec);
    std::ofstream f(path, std::ios::binary | std::ios::app);
    if (!f) return;
    if (!exists) {
        char header[8] = {'M', 'F', 'R', '1', 2, 0, 0, 0};
        f.write(header, sizeof(header));
    }
    for (std::size_t i = g_checkpointed_samples; i < g_data.samples.size(); ++i)
        if (!write_sample_record(f, g_data.samples[i])) return;
    for (std::size_t i = g_checkpointed_map_events; i < g_data.map_events.size(); ++i)
        if (!write_map_event_record(f, g_data.map_events[i])) return;
    for (std::size_t i = g_checkpointed_item_events; i < g_data.item_events.size(); ++i)
        if (!write_item_event_record(f, g_data.item_events[i])) return;
    if (g_data.beaten && !g_checkpointed_beaten) {
        f.put('B');
        g_checkpointed_beaten = true;
    }
    f.close();
    if (f) {
        g_checkpointed_samples = g_data.samples.size();
        g_checkpointed_map_events = g_data.map_events.size();
        g_checkpointed_item_events = g_data.item_events.size();
    }
}

bool export_now() {
    if (g_data.samples.empty()) return false;
    if (g_data.samples.size() == g_last_exported_samples &&
        g_data.beaten == g_last_exported_beaten)
        return true;  // already exported up to this exact point
    checkpoint_append();
    const auto path = replay_export_path();
    if (!mf_replay_write_html(path.string().c_str(), g_data)) return false;
    g_last_exported_samples = g_data.samples.size();
    g_last_exported_beaten = g_data.beaten;
    std::fprintf(stderr, "[mf_replay] exported %s (%zu samples)\n",
                 path.string().c_str(), g_data.samples.size());
    std::fflush(stderr);
    return true;
}

std::string fmt_time(float seconds) {
    const int total = static_cast<int>(seconds);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", total / 3600,
                  (total / 60) % 60, total % 60);
    return buf;
}

const RecompRuntimeUiItem kMenuItems[] = {
    {kRecordItem, "Audio", "Record replay",
     "Record Samus's route through the map while playing. The replay can "
     "be exported below as an animated HTML page (also automatic when the "
     "ending starts).",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kExportItem, "Audio", "Export replay (.html)",
     "Write the recorded route so far to replays\\replay.html next to "
     "the EXE and open it in a browser.",
     RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, nullptr, 0, nullptr},
    {kResetItem, "Audio", "Start new replay",
     "Clear the recorded route and start again (e.g. for a new run).",
     RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, nullptr, 0, nullptr},
};

}  // namespace

void mf_replay_init(const char* config_path, const std::uint8_t* rom,
                    std::size_t rom_size) {
    g_config_path = config_path ? config_path : "";
    g_enabled = read_record_enabled();
    // Clean exits (window close, TCP quit, normal return) also leave a
    // replay up to that point behind, like the Quit option does.
    static bool exit_hook_registered = false;
    if (!exit_hook_registered) {
        exit_hook_registered = true;
        std::atexit([] { export_now(); });
    }
    g_mars = detect_mars(rom, rom_size);
    load_helmet(rom, rom_size);
    // Only resume a checkpoint stamped for this ROM (and, once known, this
    // save slot): anything else is another run's recording and is dropped
    // instead of being prepended to this run's footage.
    g_rom_fp = rom_fingerprint(rom, rom_size);
    bool resume_ok = false;
    {
        std::uint64_t stamp_rom = 0;
        int stamp_slot = -1;
        if (g_rom_fp && read_stamp(stamp_rom, stamp_slot) && stamp_rom == g_rom_fp) {
            resume_ok = true;
            g_stamp_slot = stamp_slot;
        } else {
            std::error_code ec;
            std::filesystem::remove(checkpoint_path(), ec);
            std::filesystem::remove(stamp_path(), ec);
            g_stamp_slot = -1;
        }
    }
    MfReplayData loaded;
    if (resume_ok && g_data.samples.empty() &&
        mf_replay_read_checkpoint(checkpoint_path().string().c_str(), loaded)) {
        g_data = std::move(loaded);
        g_elapsed = g_data.samples.empty() ? 0.0f : g_data.samples.back().t;
        g_exported_ending = g_data.beaten;
        g_checkpointed_samples = g_data.samples.size();
        g_checkpointed_map_events = g_data.map_events.size();
        g_checkpointed_item_events = g_data.item_events.size();
        g_checkpointed_beaten = g_data.beaten;
        // Prime the delta baselines from the loaded events so resumed
        // recording continues the map deltas instead of re-emitting them.
        for (const auto& ev : g_data.map_events) {
            if (ev.area >= 7) continue;
            if (!g_map_seen[ev.area]) {
                g_last_map[ev.area].assign(1024, kMapEmpty);
                g_map_seen[ev.area] = true;
            }
            if (ev.index < 1024) g_last_map[ev.area][ev.index] = ev.value;
        }
        std::fprintf(stderr, "[mf_replay] resumed replay (%zu samples)\n",
                     g_data.samples.size());
        std::fflush(stderr);
    }
}

void mf_replay_reset() {
    g_data = MfReplayData{};
    g_elapsed = 0.0f;
    g_last_sample_tick = 0;
    g_exported_ending = false;
    g_checkpointed_samples = 0;
    g_checkpointed_map_events = 0;
    g_checkpointed_item_events = 0;
    g_checkpointed_beaten = false;
    g_last_exported_samples = 0;
    g_last_exported_beaten = false;
    g_seen_in_game = false;
    g_out_ticks = 0;
    g_prev_progress_valid = false;
    g_prev_first_room = false;
    for (auto& map : g_last_map) map.clear();
    g_map_seen = {};
    std::error_code ec;
    std::filesystem::remove(checkpoint_path(), ec);
    std::filesystem::remove(stamp_path(), ec);
    g_stamp_slot = -1;
}

const MfReplayData& mf_replay_data() { return g_data; }

bool mf_replay_enabled() { return g_enabled; }

void mf_replay_tick() {
    ++g_ticks;
    const auto mode = static_cast<std::int16_t>(r16(kGameMode));
    if (mode == kModeEnding && !g_exported_ending && !g_data.samples.empty()) {
        g_data.beaten = true;
        g_exported_ending = true;
        export_now();
    }
    if (mode != kModeInGame) {
        // Leaving gameplay for good (save & quit to title, game over
        // screen, ...) leaves a replay up to this point behind. Death
        // respawns return to in-game within a couple of seconds, well
        // under this threshold, so they don't trigger it.
        if (g_seen_in_game && ++g_out_ticks >= 300) export_now();
        g_prev_first_room = r8(kFirstRoomLoaded) != 0;
        return;
    }
    g_out_ticks = 0;
    // A rising first-room edge means a (re)spawn into a file. Drop the
    // previous run's recording when this is a new game (just-started
    // equipment signature) or a different save slot than the checkpoint
    // was stamped for, so another session's footage cannot leak in.
    // Loading the same slot's progressed save resumes the recording.
    {
        const bool first_room = r8(kFirstRoomLoaded) != 0;
        if (first_room && !g_prev_first_room) {
            const ProgressSnap now = read_progress();
            const bool fresh = now.max_energy == 99 && now.max_missiles == 0 &&
                               now.max_pbs == 0 && now.beams == 0 &&
                               now.weapons == 0 && now.suit == 0 &&
                               now.security == 0 && now.metroids == 0;
            const int slot = r8(kMostRecentSaveFile);
            std::error_code ec;
            const bool have_data = !g_data.samples.empty() ||
                                   std::filesystem::exists(checkpoint_path(), ec);
            if (have_data && (fresh || (slot <= 5 && g_stamp_slot >= 0 &&
                                         g_stamp_slot != slot))) {
                mf_replay_reset();
                std::fprintf(stderr, "[mf_replay] new run detected, previous replay cleared\n");
                std::fflush(stderr);
            }
            if (slot <= 5 && g_stamp_slot != slot) {
                g_stamp_slot = slot;
                write_stamp();
            }
        }
        g_prev_first_room = first_room;
    }
    g_seen_in_game = true;
    if (!g_enabled) return;
    g_elapsed += 1.0f / 60.0f;
    if (g_ticks - g_last_sample_tick < kTicksPerSample) return;
    g_last_sample_tick = g_ticks;
    if (g_data.samples.size() >= kMaxSamples) return;

    const std::uint8_t area = r8(kCurrentArea);
    if (area >= 7) return;
    const std::uint16_t x = r16(kSamusX);
    const std::uint16_t y = r16(kSamusY);
    float bx = static_cast<float>(x) / 64.0f - 2.0f;
    float by = static_cast<float>(y) / 64.0f - 2.0f;
    if (bx < 0.0f) bx = 0.0f;
    if (by < 0.0f) by = 0.0f;
    MfReplaySample sample;
    sample.t = g_elapsed;
    sample.area = area;
    sample.room = r8(kCurrentRoom);
    sample.mx = std::clamp(static_cast<float>(r8(kRoomMapX)) + bx / 15.0f, 0.0f, 31.99f);
    sample.my = std::clamp(static_cast<float>(r8(kRoomMapY)) + by / 10.0f, 0.0f, 31.99f);
    if (!g_data.samples.empty()) {
        // Death respawns, savestate/file loads, elevators and resumed
        // sessions all teleport Samus: break the trail segment there
        // instead of drawing a line across the map.
        const auto& last = g_data.samples.back();
        const float dx = sample.mx - last.mx;
        const float dy = sample.my - last.my;
        sample.brk = sample.area != last.area || (dx * dx + dy * dy) > 9.0f;
    }
    g_data.samples.push_back(sample);
    if (g_data.samples.size() - g_checkpointed_samples >= 1800)
        checkpoint_append();

    // Minimap deltas: record only the tiles that changed since the last
    // capture of this sector, so the viewer can rebuild the map exactly
    // as the player saw it at any point in the run.
    if (!g_map_seen[area]) {
        g_last_map[area].assign(static_cast<std::size_t>(kMapDim * kMapDim),
                                kMapEmpty);
        g_map_seen[area] = true;
        // Seed the full sector layout (every room tile incl. undiscovered
        // hidden rooms) so the viewer can show the whole map with no fog
        // of war. The visited deltas below overwrite per tile as
        // exploration happens; the baseline stays EMPTY so they still emit.
        for (int i = 0; i < kMapDim * kMapDim; ++i) {
            const std::uint16_t v =
                r16(kMinimapLayout + 2u * static_cast<std::uint32_t>(i));
            if (v != kMapEmpty)
                g_data.map_events.push_back(
                    {g_elapsed, area, static_cast<std::uint16_t>(i), v});
        }
    }
    auto& last_map = g_last_map[area];
    for (int i = 0; i < kMapDim * kMapDim; ++i) {
        const std::uint16_t v =
            r16(kMinimapData + 2u * static_cast<std::uint32_t>(i));
        if (v != last_map[static_cast<std::size_t>(i)]) {
            g_data.map_events.push_back(
                {g_elapsed, area, static_cast<std::uint16_t>(i), v});
            last_map[static_cast<std::size_t>(i)] = v;
        }
    }

    // Item pickups since the last sample, from the equipment state.
    // Break samples (loads/teleports) re-baseline silently instead of
    // emitting the loaded state's whole inventory as pickups.
    const ProgressSnap snap = read_progress();
    if (!sample.brk && g_prev_progress_valid && !(snap == g_prev_progress))
        diff_progress(g_prev_progress, snap, sample);
    g_prev_progress = snap;
    g_prev_progress_valid = true;
}

const void* mf_replay_menu_items(std::size_t* count) {
    if (count) *count = sizeof(kMenuItems) / sizeof(kMenuItems[0]);
    return kMenuItems;
}

int mf_replay_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kRecordItem)) return 0;
    if (value_out) *value_out = g_enabled ? 1 : 0;
    return 1;
}

int mf_replay_ui_set(const char* key, int value) {
    if (!key || std::strcmp(key, kRecordItem)) return 0;
    g_enabled = value != 0;
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion",
                              "record_replay", g_enabled ? "1" : "0");
    return 1;
}

int mf_replay_ui_enabled(const char*) { return 1; }

int mf_replay_ui_action(const char* key) {
    if (!key) return 0;
    if (!std::strcmp(key, kExportItem)) return export_now() ? 1 : 0;
    if (!std::strcmp(key, kResetItem)) {
        mf_replay_reset();
        return 1;
    }
    return 0;
}

bool mf_replay_export_now() { return export_now(); }

bool mf_replay_write_html(const char* path, const MfReplayData& data) {
    if (!path || !path[0] || data.samples.empty()) return false;
    std::unordered_set<int> rooms;
    bool visited[7] = {};
    for (const auto& s : data.samples) {
        if (s.area < 7) visited[s.area] = true;
        rooms.insert((static_cast<int>(s.area) << 8) | s.room);
    }
    const float duration = data.samples.back().t;

    // Per-area minimap change events, so the viewer can rebuild each
    // sector's explored map exactly as it was at any replay time.
    std::ostringstream sectors;
    sectors << "{";
    std::vector<int> included_areas;
    bool first_sector = true;
    for (int area = 0; area < 7; ++area) {
        std::ostringstream events;
        events << "[";
        bool first_event = true;
        for (const auto& e : data.map_events) {
            if (e.area != area) continue;
            if (!first_event) events << ",";
            first_event = false;
            events << "[" << static_cast<int>(e.t * 10.0f + 0.5f) << ","
                   << e.index << "," << e.value << "]";
        }
        events << "]";
        if (first_event) continue;  // no map changes captured for this area
        if (!first_sector) sectors << ",";
        first_sector = false;
        included_areas.push_back(area);
        sectors << "\"" << area << "\":{\"name\":\"" << kAreas[area]
                << "\",\"events\":" << events.str() << "}";
    }
    sectors << "}";

    // Detailed sector map art for the sectors in this replay, embedded
    // as data URIs so the export stays a single self-contained file.
    // Sectors whose file is missing fall back to the drawn tiles.
    std::ostringstream mapbase;
    mapbase << "{";
    bool first_mb = true;
    for (int area : included_areas) {
        const MapBaseDef& def = kMapBases[area];
        const auto p = find_map_file(def);
        if (p.empty()) continue;
        std::ifstream mf(p, std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(mf)),
                                        std::istreambuf_iterator<char>());
        if (bytes.empty()) continue;
        if (!first_mb) mapbase << ",";
        first_mb = false;
        const std::string fname = def.file;
        const bool webp = fname.size() >= 5 &&
                          fname.compare(fname.size() - 5, 5, ".webp") == 0;
        mapbase << "\"" << area << "\":{img:\"data:image/"
                << (webp ? "webp" : "jpeg") << ";base64,"
                << base64_encode(bytes.data(), bytes.size())
                << "\",ox:" << def.ox << ",oy:" << def.oy << ",tw:" << def.tw
                << ",th:" << def.th << ",iw:" << def.iw << ",ih:" << def.ih
                << "}";
    }
    mapbase << "}";

    std::ostringstream helmet;
    if (g_helmet_ok) {
        helmet << "{px:[";
        for (int i = 0; i < 256; ++i) {
            if (i) helmet << ",";
            helmet << static_cast<int>(g_helmet_px[i]);
        }
        helmet << "],pal:[";
        for (int i = 0; i < 16; ++i) {
            if (i) helmet << ",";
            const unsigned c = g_helmet_pal[i];
            char css[8];
            std::snprintf(css, sizeof(css), "#%02x%02x%02x",
                          ((c >> 10) & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                          (c & 31) * 255 / 31);
            helmet << "\"" << css << "\"";
        }
        helmet << "]}";
    } else {
        helmet << "null";
    }

    std::ostringstream items;
    items << "[";
    for (std::size_t i = 0; i < data.item_events.size(); ++i) {
        const auto& e = data.item_events[i];
        if (i) items << ",";
        std::string name = e.name;
        for (char& ch : name)
            if (ch == '"' || ch == '\\') ch = ' ';
        items << "[" << static_cast<int>(e.t * 10.0f + 0.5f) << ","
              << static_cast<int>(e.area) << ","
              << static_cast<int>(e.mx * 10.0f + 0.5f) << ","
              << static_cast<int>(e.my * 10.0f + 0.5f) << ",\"" << name << "\"]";
    }
    items << "]";

    std::ostringstream trace;
    trace << "[";
    for (std::size_t i = 0; i < data.samples.size(); ++i) {
        const auto& s = data.samples[i];
        if (i) trace << ",";
        trace << "[" << static_cast<int>(s.t * 10.0f + 0.5f) << ","
              << static_cast<int>(s.area) << ","
              << static_cast<int>(s.mx * 10.0f + 0.5f) << ","
              << static_cast<int>(s.my * 10.0f + 0.5f);
        if (s.brk) trace << ",1";
        trace << "]";
    }
    trace << "]";

    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
      << "<title>Metroid Fusion - run replay</title>\n<style>\n"
      << "body{background:#04061a radial-gradient(1200px 700px at 50% 25%,#0d1838 0%,#04061a 62%) fixed;"
         "color:#cfe3ff;font-family:'Courier New',monospace;margin:0;padding:0;max-width:none;"
         "display:flex;flex-direction:column;height:100vh;overflow:hidden}"
         "h1{font-size:15px;letter-spacing:3px;text-transform:uppercase;color:#12224d;text-align:center;margin:8px 12px;"
         "border:1px solid #5a76b8;background:linear-gradient(#e8eef8,#9db1d4 55%,#7d92bd);"
         "padding:8px 14px;border-radius:3px;box-shadow:inset 0 1px 0 #ffffff,0 2px 8px rgba(0,0,0,.6)}"
         ".frame{position:relative;border:2px solid #21c6c6;border-radius:4px;flex:1;min-height:0;margin:0 8px;"
         "box-shadow:0 0 0 2px #0a0f24,0 0 24px rgba(33,198,198,.25);background:#04061a}"
         ".frame::after{content:\"\";position:absolute;inset:0;pointer-events:none;"
         "background:repeating-linear-gradient(0deg,transparent 0 2px,rgba(0,0,0,.16) 2px 3px)}"
         "canvas{display:block;position:absolute;inset:0;width:100%;height:100%;touch-action:none}"
         ".row{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:6px 12px}"
         "button{background:linear-gradient(#e8eef8,#9db1d4);color:#0a5a34;border:1px solid #5a76b8;"
         "border-radius:10px;padding:6px 14px;cursor:pointer;font-family:inherit;font-weight:bold;letter-spacing:1px;"
         "box-shadow:inset 0 1px 0 #ffffff,0 2px 4px rgba(0,0,0,.5)}button.on{background:linear-gradient(#ffd24a,#e0a81e);color:#231a02}"
         ".legend{position:absolute;top:8px;right:8px;background:rgba(2,6,28,.82);border:1px solid #21c6c6;"
         "border-radius:3px;padding:6px 10px;font-size:11px;line-height:1.7;pointer-events:none;color:#bfe0ff}"
         ".sw{display:inline-block;width:10px;height:10px;margin-right:6px;border:1px solid #dfe9ff;vertical-align:-1px}"
         ".dot{display:inline-block;width:9px;height:9px;margin-right:6px;border-radius:50%;border:2px solid #eaf6ff;vertical-align:-1px}"
         "input[type=range]{flex:1;min-width:200px;accent-color:#3cd6ff}"
         "select{background:#0d1838;color:#bfe0ff;border:1px solid #21c6c6;font-family:inherit}"
         "#stats{color:#7fe8e0;letter-spacing:1px;border:1px solid #21c6c6;background:linear-gradient(#0d1838,#070d24);"
         "padding:6px 10px;border-radius:3px}"
         ".itemrow{padding:1px 8px;border-left:4px solid #666}\n"
      << "</style></head><body>\n<h1>Metroid Fusion - run replay"
      << (data.beaten ? " (completed)" : " (in progress)") << "</h1>\n"
      << "<div class=\"row\" id=\"tabs\"></div>\n"
      << "<div class=\"frame\"><canvas id=\"cv\" width=\"1920\" height=\"1280\"></canvas>"
         "<div class=\"legend\"><span class=\"dot\" style=\"background:#e82800\"></span>SAMUS<br>"
         "<span class=\"dot\" style=\"background:#ff4040\"></span>ITEM</div></div>\n"
      << "<div class=\"row\"><button id=\"play\">Play</button>"
         "<button id=\"zoomin\">Zoom +</button><button id=\"zoomout\">Zoom -</button>"
         "<button id=\"zoomreset\">Reset view</button>"
         "<input id=\"scrub\" type=\"range\" min=\"0\" max=\""
      << static_cast<int>(duration * 10.0f + 0.5f)
      << "\" value=\"0\"><span id=\"clock\">0:00:00</span><label>speed "
         "<select id=\"speed\"><option value=\"1\">1x</option><option value=\"10\">10x</option>"
         "<option value=\"60\" selected>60x</option><option value=\"300\">300x</option>"
         "<option value=\"1800\">1800x</option></select></label>"
         "<label><input id=\"follow\" type=\"checkbox\" checked> follow</label></div>\n"
      << "<div id=\"stats\">Duration " << fmt_time(duration) << " - "
      << data.samples.size() << " samples - " << rooms.size()
      << " rooms visited - " << data.item_events.size()
      << " items collected</div>\n"
      << "<div id=\"items\" style=\"font-size:13px;line-height:1.5;max-height:16vh;margin:0 12px 8px;"
         "overflow:auto;border:1px solid #21c6c6;background:#070d24;padding:8px;border-radius:3px\"></div>\n"
      << "<script>\nconst SECTORS=" << sectors.str() << ";\n"
      << "const TRACE=" << trace.str() << ";\n"
      << "const ITEMS=" << items.str() << ";\n"
      << "const MAPBASE=" << mapbase.str() << ";\n"
      << "const HELMET=" << helmet.str() << ";\n"
      << "const EMPTY=0xA0, cv=document.getElementById('cv'), ctx=cv.getContext('2d');\n"
      << "let area=0, curT=0, playing=false, lastTs=0, idx=0;\n"
      << "function fmt(t){t=Math.floor(t/10);return Math.floor(t/3600)+':'+String(Math.floor(t/60)%60).padStart(2,'0')+':'+String(t%60).padStart(2,'0');}\n"
      << "function secAt(t){let a=TRACE[0]?TRACE[0][1]:0;for(const s of TRACE){if(s[0]<=t)a=s[1];else break;}return a;}\n"
      << "const TILES={},AID={};let ATIME={};\n"
         "const FULL={};for(const a in SECTORS){const arr=new Array(1024).fill(EMPTY);for(const e of SECTORS[a].events)arr[e[1]]=e[2];FULL[a]=arr;}\n"
      << "function tilesAt(a,t){const sec=SECTORS[a];if(!sec)return null;"
         "if(!(a in TILES)||t<ATIME[a]){TILES[a]=new Array(1024).fill(EMPTY);AID[a]=0;ATIME[a]=-1;}"
         "const evs=sec.events;while(AID[a]<evs.length&&evs[AID[a]][0]<=t+0.5){const e=evs[AID[a]++];TILES[a][e[1]]=e[2];}"
         "ATIME[a]=t;return TILES[a];}\n"
      << "function itemColor(n){if(n.indexOf('Energy')>=0)return '#ff5fa2';if(n.indexOf('Power Bomb')>=0)return '#ff9a3c';"
         "if(n.indexOf('Missile')>=0)return '#ff4040';if(n.indexOf('Metroid')>=0)return '#3ce05a';"
         "if(n.indexOf('Security')>=0)return '#39d353';return '#3cd6ff';}\n"
      << "const MAPIMGS={};\n"
         "function mapImage(a){let im=MAPIMGS[a];if(im)return im;im=new Image();im.onload=()=>draw();im.src=MAPBASE[a].img;MAPIMGS[a]=im;return im;}\n"
         "let zoom=1,panX=0,panY=0,layerKey='';\n"
         "const layer=document.createElement('canvas');layer.width=960;layer.height=640;const lctx=layer.getContext('2d');\n"
         "function fitCanvas(){const r=cv.getBoundingClientRect();const dpr=Math.min(2,window.devicePixelRatio||1);\n"
         "const w=Math.max(320,Math.round(r.width*dpr)),hh=Math.max(240,Math.round(r.height*dpr));\n"
         "if(cv.width!==w||cv.height!==hh){cv.width=w;cv.height=hh;layerKey='';}}\n"
         "window.addEventListener('resize',()=>{fitCanvas();draw();});\n"
      << "function draw(){\n"
      << " fitCanvas();const W=cv.width,H=cv.height;ctx.fillStyle='#000070';ctx.fillRect(0,0,W,H);\n"
      << " ctx.strokeStyle='rgba(70,110,230,.20)';ctx.lineWidth=1;ctx.beginPath();"
         "for(let gx=0;gx<=W;gx+=8){ctx.moveTo(gx+.5,0);ctx.lineTo(gx+.5,H);}"
         "for(let gy=0;gy<=H;gy+=8){ctx.moveTo(0,gy+.5);ctx.lineTo(W,gy+.5);}ctx.stroke();\n"
      << " const sec=SECTORS[area];if(!sec){ctx.fillStyle='#8fb0e8';ctx.font='20px sans-serif';ctx.fillText('No map captured for this sector',24,40);return;}\n"
      << " const tiles=FULL[area];\n"
      << " const mb=MAPBASE[area], img=mb?mapImage(area):null;\n"
         " const useImg=!!(mb&&img&&img.complete&&img.naturalWidth>0);\n"
         " let X,Y,cell;\n"
         " let sx=0,sy=0,sx1=0,sy1=0,k=1,ox0=0,oy0=0,dx0=0,dy0=0;\n"
         " if(useImg){\n"
         "  sx=Math.max(0,mb.ox);sy=Math.max(0,mb.oy);\n"
         "  sx1=Math.min(mb.iw,mb.ox+32*mb.tw);sy1=Math.min(mb.ih,mb.oy+32*mb.th);\n"
         "  const sw=sx1-sx,sh=sy1-sy;k=Math.max(W/sw,H/sh);dx0=(W-sw*k)/2;dy0=(H-sh*k)/2;\n"
         "  X=mx=>dx0+(mb.ox+mx*mb.tw-sx)*k;Y=my=>dy0+(mb.oy+my*mb.th-sy)*k;cell=mb.tw*k;\n"
         " }else{\n"
         "  const c0=Math.min(W,H)/32;ox0=(W-c0*32)/2;oy0=(H-c0*32)/2;\n"
         "  X=mx=>ox0+mx*c0;Y=my=>oy0+my*c0;cell=c0;\n"
         " }\n"
      << " const lkey=area+'|'+(useImg?1:0);\n"
         " if(lkey!==layerKey){layerKey=lkey;const lw=useImg?sx1-sx:W,lh=useImg?sy1-sy:H;\n"
         "  if(layer.width!==lw||layer.height!==lh){layer.width=lw;layer.height=lh;}\n"
         "  lctx.setTransform(1,0,0,1,0,0);lctx.clearRect(0,0,lw,lh);\n"
         "  if(useImg){\n"
         "   for(let y=0;y<32;y++)for(let x=0;x<32;x++){const v=tiles[y*32+x];if((v&0x3FF)===EMPTY)continue;\n"
         "    const ty=(v>>12)&3,tx0=mb.ox+x*mb.tw,ty0=mb.oy+y*mb.th;\n"
         "    const cx0=Math.max(tx0,sx),cy0=Math.max(ty0,sy),cx1=Math.min(tx0+mb.tw,sx1),cy1=Math.min(ty0+mb.th,sy1);\n"
         "    const dx=cx0-sx,dy=cy0-sy,dw=cx1-cx0,dh=cy1-cy0;\n"
         "    if(cx1>cx0&&cy1>cy0){\n"
         "     lctx.drawImage(img,cx0,cy0,cx1-cx0,cy1-cy0,dx,dy,dw,dh);\n"
         "     if(ty>=2){lctx.fillStyle='rgba(0,190,90,.18)';lctx.fillRect(dx,dy,dw,dh);}\n"
         "     if(ty>=1){lctx.strokeStyle='rgba(205,238,255,.5)';lctx.lineWidth=Math.max(1,Math.round(1/k));lctx.strokeRect(dx+.5,dy+.5,dw-1,dh-1);}\n"
         "    }else{lctx.fillStyle=ty===0?'#3d4258':(ty===2?'#00a050':'#e000c8');lctx.fillRect(mb.ox+x*mb.tw-sx,mb.oy+y*mb.th-sy,mb.tw,mb.th);}}\n"
         "  }else{\n"
         "   const c0=cell;\n"
         "   for(let y=0;y<32;y++)for(let x=0;x<32;x++){const v=tiles[y*32+x];if((v&0x3FF)===EMPTY)continue;"
         "const ty=(v>>12)&3;let tg,bg,eg;"
         "if(ty===1||ty===3){tg='#e000c8';bg='#a80090';eg='#bfe8ff';}"
         "else if(ty===2){tg='#00a050';bg='#006838';eg='#bfe8ff';}"
         "else{tg='#3d4258';bg='#22242f';eg='#4a90e2';}"
         "const gx=ox0+x*c0,gy=oy0+y*c0,g=lctx.createLinearGradient(0,gy,0,gy+c0);"
         "g.addColorStop(0,tg);g.addColorStop(1,bg);lctx.fillStyle=g;lctx.fillRect(gx,gy,c0,c0);"
         "const edge=(nx,ny)=>{if(nx<0||ny<0||nx>31||ny>31)return true;const nv=tiles[ny*32+nx];"
         "return ((nv&0x3FF)===EMPTY)||(((nv>>12)&3)!==ty);};"
         "lctx.fillStyle=eg;"
         "if(edge(x-1,y))lctx.fillRect(gx,gy,Math.max(1.5,c0*0.07),c0);"
         "if(edge(x,y-1))lctx.fillRect(gx,gy,c0,Math.max(1.5,c0*0.07));"
         "lctx.fillStyle='rgba(0,0,0,.35)';lctx.fillRect(gx,gy+c0-1,c0,1);lctx.fillRect(gx+c0-1,gy,1,c0);}}\n"
         " }\n"
      << " ctx.setTransform(zoom,0,0,zoom,W/2*(1-zoom)+panX,H/2*(1-zoom)+panY);\n"
         " if(useImg)ctx.drawImage(layer,0,0,layer.width,layer.height,dx0,dy0,(sx1-sx)*k,(sy1-sy)*k);\n"
         " else ctx.drawImage(layer,0,0,W,H);\n"
      << " const maxT=Math.max(1,TRACE.length?TRACE[TRACE.length-1][0]:1);\n"
         " const buckets={};\n"
         " for(let i=1;i<=idx&&i<TRACE.length;i++){const a=TRACE[i-1],b=TRACE[i];if(a[1]!==area||b[1]!==area||b[4])continue;\n"
         "  const bk=Math.min(23,Math.floor(24*a[0]/maxT));(buckets[bk]=buckets[bk]||[]).push(i);}\n"
         " ctx.lineCap='round';ctx.lineJoin='round';\n"
         " for(const bk in buckets){const fr=(parseInt(bk)+0.5)/24,col='hsl('+Math.round(300*fr)+',85%,70%)';\n"
         "  for(let pass=0;pass<2;pass++){ctx.strokeStyle=col;ctx.globalAlpha=pass?0.4+0.55*fr:0.06+0.22*fr;ctx.lineWidth=Math.max(1.5,cell*0.09)*(pass?1:2.6);\n"
         "   ctx.beginPath();for(const i of buckets[bk]){const a=TRACE[i-1],b=TRACE[i];ctx.moveTo(X(a[2]/10),Y(a[3]/10));ctx.lineTo(X(b[2]/10),Y(b[3]/10));}ctx.stroke();}}\n"
      << " ctx.globalAlpha=1;\n"
      << " for(const it of ITEMS){if(it[0]>curT||it[1]!==area)continue;const px=X(it[2]/10),py=Y(it[3]/10),r=Math.max(2,cell*0.18);"
         "ctx.fillStyle=itemColor(it[4]);ctx.beginPath();ctx.arc(px,py,r,0,7);ctx.fill();"
         "ctx.strokeStyle='#eaf6ff';ctx.lineWidth=Math.max(1.5,cell*0.09);ctx.stroke();"
         "ctx.fillStyle='#fff';ctx.beginPath();ctx.arc(px,py,Math.max(1,r*0.32),0,7);ctx.fill();}\n"
      << " updateItems();\n"
      << " if(idx<TRACE.length){const s=TRACE[idx];if(s[1]===area){const px=X(s[2]/10),py=Y(s[3]/10),r=Math.max(3,cell*0.24);"
         "if(HELMET){const hs=Math.max(10,cell*0.55);for(let hy=0;hy<16;hy++)for(let hx=0;hx<16;hx++){const ci=HELMET.px[hy*16+hx];if(!ci)continue;ctx.fillStyle=HELMET.pal[ci];ctx.fillRect(px-hs/2+hx*hs/16,py-hs/2+hy*hs/16,hs/16+0.7,hs/16+0.7);}}else{"
         "const hg=ctx.createLinearGradient(px,py-r,px,py+r);hg.addColorStop(0,'#dfe9ff');hg.addColorStop(0.55,'#7f9ccf');hg.addColorStop(1,'#3d5a8f');"
         "ctx.fillStyle=hg;ctx.strokeStyle='#10182e';ctx.lineWidth=Math.max(1,r*0.14);"
         "ctx.beginPath();ctx.arc(px,py,r,Math.PI,0);ctx.lineTo(px+r*0.8,py+r*0.66);ctx.lineTo(px+r*0.44,py+r*0.66);"
         "ctx.lineTo(px+r*0.44,py+r*0.94);ctx.lineTo(px-r*0.44,py+r*0.94);ctx.lineTo(px-r*0.44,py+r*0.66);ctx.lineTo(px-r*0.8,py+r*0.66);"
         "ctx.closePath();ctx.fill();ctx.stroke();"
         "ctx.fillStyle='#e82800';ctx.fillRect(px-r*0.6,py-r*0.14,r*1.2,r*0.3);"
         "ctx.fillStyle='rgba(255,255,255,.8)';ctx.fillRect(px-r*0.4,py-r*0.1,r*0.35,r*0.1);}"
         " }}\n"
      << "ctx.setTransform(1,0,0,1,0,0);}\n"
      << "let shownItems=-1;\n"
      << "function updateItems(){let n=0;for(const it of ITEMS)if(it[0]<=curT)n++;if(n===shownItems)return;shownItems=n;"
         "const el=document.getElementById('items');let h='';ITEMS.forEach((it,i)=>{h+='<div class=\"itemrow\" style=\"opacity:'+(i<n?'1':'0.4')+';border-color:'+itemColor(it[4])+'\">'+fmt(it[0])+' - '+it[4]+'</div>';});el.innerHTML=h;}\n"
      << "function advance(){while(idx<TRACE.length&&TRACE[idx][0]<=curT)idx++;}\n"
      << "function frame(ts){if(!playing)return;const dt=lastTs?(ts-lastTs)/1000:0;lastTs=ts;"
         "curT+=dt*10*parseFloat(document.getElementById('speed').value);advance();"
         "if(document.getElementById('follow').checked&&idx<TRACE.length)area=TRACE[Math.min(idx,TRACE.length-1)][1];"
         "document.getElementById('scrub').value=Math.floor(curT);"
         "document.getElementById('clock').textContent=fmt(curT);markTabs();draw();"
         "if(idx<TRACE.length)requestAnimationFrame(frame);else{playing=false;document.getElementById('play').textContent='Play';}}\n"
      << "const tabs=document.getElementById('tabs');\n"
      << "Object.keys(SECTORS).sort((a,b)=>a-b).forEach(k=>{const b=document.createElement('button');b.textContent=SECTORS[k].name;b.dataset.area=k;b.onclick=()=>{area=parseInt(k);markTabs();draw();};b.id='tab'+k;tabs.appendChild(b);});\n"
      << "function markTabs(){Object.keys(SECTORS).forEach(k=>{const b=document.getElementById('tab'+k);if(b)b.className=(parseInt(k)===area?'on':'');});}\n"
      << "document.getElementById('play').onclick=e=>{if(playing){playing=false;e.target.textContent='Play';}"
         "else{if(idx>=TRACE.length){curT=0;idx=0;}playing=true;lastTs=0;e.target.textContent='Pause';requestAnimationFrame(frame);}};\n"
      << "document.getElementById('scrub').oninput=e=>{curT=parseFloat(e.target.value);idx=0;advance();"
         "if(document.getElementById('follow').checked&&idx<TRACE.length)area=TRACE[Math.min(idx,TRACE.length-1)][1];"
         "document.getElementById('clock').textContent=fmt(curT);markTabs();draw();};\n"
      << "function clampZoom(){zoom=Math.max(0.25,Math.min(8,zoom));const mx=cv.width*zoom,my=cv.height*zoom;panX=Math.max(-mx,Math.min(mx,panX));panY=Math.max(-my,Math.min(my,panY));}\n"
         "function zoomBy(f,cxp,cyp){const oz=zoom;zoom=Math.max(0.25,Math.min(8,zoom*f));if(zoom===oz)return;\n"
         "if(cxp===undefined){panX*=zoom/oz;panY*=zoom/oz;}\n"
         "else{panX=cxp-cv.width/2-(cxp-cv.width/2-panX)*(zoom/oz);panY=cyp-cv.height/2-(cyp-cv.height/2-panY)*(zoom/oz);}\n"
         "clampZoom();draw();}\n"
         "document.getElementById('zoomin').onclick=()=>zoomBy(1.4);\n"
         "document.getElementById('zoomout').onclick=()=>zoomBy(1/1.4);\n"
         "document.getElementById('zoomreset').onclick=()=>{zoom=1;panX=0;panY=0;draw();};\n"
         "cv.addEventListener('wheel',e=>{e.preventDefault();const r=cv.getBoundingClientRect();zoomBy(e.deltaY<0?1.15:1/1.15,(e.clientX-r.left)*cv.width/r.width,(e.clientY-r.top)*cv.height/r.height);},{passive:false});\n"
         "let drag=null;\n"
         "cv.addEventListener('pointerdown',e=>{drag={x:e.clientX,y:e.clientY,px:panX,py:panY};cv.setPointerCapture(e.pointerId);cv.style.cursor='grabbing';});\n"
         "cv.addEventListener('pointermove',e=>{if(!drag)return;const r=cv.getBoundingClientRect();panX=drag.px+(e.clientX-drag.x)*cv.width/r.width;panY=drag.py+(e.clientY-drag.y)*cv.height/r.height;clampZoom();draw();});\n"
         "cv.addEventListener('pointerup',()=>{drag=null;cv.style.cursor='grab';});\n"
         "cv.addEventListener('pointercancel',()=>{drag=null;cv.style.cursor='grab';});\n"
         "cv.style.cursor='grab';\n"
      << "if(TRACE.length){area=TRACE[0][1];advance();}markTabs();draw();\n"
      << "</script></body></html>\n";
    f.close();
    if (!f) return false;
    // Keep just the latest export: remove older timestamped snapshots
    // beside this file so replays/ does not fill with near-duplicates.
    {
        std::error_code ec;
        const auto dir = std::filesystem::path(path).parent_path();
        if (!dir.empty()) {
            for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                const std::string name = e.path().filename().string();
                const bool old_export =
                    name.rfind("replay_", 0) == 0 && name.size() > 5 &&
                    name.compare(name.size() - 5, 5, ".html") == 0;
                if (old_export && e.path() != std::filesystem::path(path))
                    std::filesystem::remove(e.path(), ec);
            }
        }
    }
    return true;
}

bool mf_replay_write_checkpoint(const char* path, const MfReplayData& data) {
    if (!path || !path[0]) return false;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const char header[8] = {'M', 'F', 'R', '1', 2, 0, 0, 0};
    f.write(header, sizeof(header));
    if (data.beaten) f.put('B');
    for (const auto& s : data.samples)
        if (!write_sample_record(f, s)) return false;
    for (const auto& e : data.map_events)
        if (!write_map_event_record(f, e)) return false;
    for (const auto& e : data.item_events)
        if (!write_item_event_record(f, e)) return false;
    f.close();
    return static_cast<bool>(f);
}

bool mf_replay_read_checkpoint(const char* path, MfReplayData& out) {
    if (!path || !path[0]) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char header[8] = {};
    f.read(header, sizeof(header));
    if (!f || header[0] != 'M' || header[1] != 'F' || header[2] != 'R' ||
        header[3] != '1' || (header[4] != 1 && header[4] != 2))
        return false;
    MfReplayData data;
    char tag = 0;
    while (f.get(tag)) {
        if (tag == 'B') {
            data.beaten = true;
        } else if (tag == 'S') {
            char rec[16] = {};
            f.read(rec, sizeof(rec));
            if (!f) return false;
            MfReplaySample s;
            std::memcpy(&s.t, rec, 4);
            s.area = static_cast<std::uint8_t>(rec[4]);
            s.room = static_cast<std::uint8_t>(rec[5]);
            s.brk = rec[6] != 0;
            std::memcpy(&s.mx, rec + 8, 4);
            std::memcpy(&s.my, rec + 12, 4);
            if (s.area >= 7) return false;
            data.samples.push_back(s);
            if (data.samples.size() > 4000000) return false;
        } else if (tag == 'D') {
            char rec[9] = {};
            f.read(rec, sizeof(rec));
            if (!f) return false;
            MfReplayMapEvent e;
            std::memcpy(&e.t, rec, 4);
            e.area = static_cast<std::uint8_t>(rec[4]);
            std::memcpy(&e.index, rec + 5, 2);
            std::memcpy(&e.value, rec + 7, 2);
            if (e.area >= 7 || e.index >= 1024) return false;
            data.map_events.push_back(e);
            if (data.map_events.size() > 4000000) return false;
        } else if (tag == 'I') {
            char rec[14] = {};
            f.read(rec, sizeof(rec));
            if (!f) return false;
            MfReplayItemEvent e;
            std::memcpy(&e.t, rec, 4);
            e.area = static_cast<std::uint8_t>(rec[4]);
            std::memcpy(&e.mx, rec + 5, 4);
            std::memcpy(&e.my, rec + 9, 4);
            const auto len = static_cast<unsigned char>(rec[13]);
            e.name.resize(len);
            if (len) f.read(e.name.data(), len);
            if (!f || e.area >= 7) return false;
            data.item_events.push_back(std::move(e));
            if (data.item_events.size() > 1000000) return false;
        } else if (tag == 'M') {
            // v1 snapshot: convert to initial map events at t=0.
            char area_byte = 0;
            f.get(area_byte);
            const auto area = static_cast<unsigned char>(area_byte);
            if (!f || area >= 7) return false;
            std::vector<std::uint16_t> tiles(1024);
            f.read(reinterpret_cast<char*>(tiles.data()), 2048);
            if (!f) return false;
            for (int i = 0; i < 1024; ++i)
                if (tiles[static_cast<std::size_t>(i)] != kMapEmpty)
                    data.map_events.push_back(
                        {0.0f, area, static_cast<std::uint16_t>(i),
                         tiles[static_cast<std::size_t>(i)]});
        } else {
            return false;
        }
    }
    if (!f.eof()) return false;
    out = std::move(data);
    return true;
}
