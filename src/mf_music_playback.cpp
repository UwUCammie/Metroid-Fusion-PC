// mf_music_playback.cpp - custom music / sound effect replacement overlay.
//
// Every song and sound effect in Metroid Fusion is started with InitTrack()
// on one of eight music players (track groups): songs on players 0/1, sound
// effects on 2-7 (some interrupting sounds also use 0/1). For each player the
// overlay looks at the sound header it is really playing and maps it back to
// a sound id through sSoundDataEntries, so detection works for every code
// path (PlayMusic, jingles, SoundPlay, SoundPlay_3b1c, fades, ...).
//
// A replaced sound's player is held silent (TrackVariables volume scale 0)
// and the replacement OGG/MP3 is mixed into the 65536 Hz output instead.
//
// Timing: two observational function-entry hooks (they never skip the guest
// body) make this frame-exact in solo play:
//   * InitTrack   - records that a player (re)started a sound, so a sound
//                   effect fired again while still playing restarts its
//                   replacement (rapid beam shots, footsteps, ...).
//   * UpdateAudio - the game's per-frame sequencer. Detection and muting run
//                   at its entry, before the first notes of a new sound are
//                   keyed, so the original never leaks for a frame.
// Music / sound effect levels: a third observational hook, on the routine
// that turns a track's VOL and volume scale into channel volumes (unk_491c),
// scales the volume scale by the Music or Sound effects level just before the
// game reads it. The game's own value is remembered, so its fades, the lowered
// music during navigation dialogue and the overlay's muting keep working; a
// level of 100 writes the game's value back and stops touching the track.
//
// The hooks are enabled from the solo audio mix callback, which netplay never
// calls, so rollback sessions keep untouched guest audio state. Without the
// hooks (or if UpdateAudio did not run) the mix callback does the same pass.
//
// Loop vs. one-shot comes from the sound's own script: if any of its tracks
// ends with GOTO the original loops and so does the replacement, for as long
// as the game plays it. Otherwise the replacement plays once, to its end, even
// after the cartridge sound has finished. Decoding runs on a worker thread and
// all configured files are pre-decoded on the first mix call.
//
// A track the cartridge suspends (TrackState bit 0: the pause menu lowers and
// suspends the music players, jingles suspend what they interrupt) keeps its
// header and resumes mid-song with no new InitTrack, so its replacement voice
// is parked while suspended - silent, cursor frozen - and carries on where it
// left off afterwards instead of restarting over its own tail.
//
// Jingles that hand back to the room music (item pickup, objective complete)
// are queued so the game restores the music when the cartridge jingle reaches
// its end command (0xB6). A shorter replacement would otherwise leave silence
// until the original's length had passed, so when it finishes the muted
// cartridge jingle is sent to that end command and the game restores the
// music on its next tick, through its own code.

#include "mf_music.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mod_function_hooks.h"
#include "runtime_arm.h"

#include "mf_audio_decode.h"

namespace {

// --- Guest layout (Metroid Fusion US, decomp 419e87c) -----------------------
constexpr uint32_t kMusicInfo = 0x030019D0;         // gMusicInfo
constexpr uint32_t kMusicInfoTrack = 0x1C;          // .musicTrack (player 0)
constexpr uint32_t kMusicInfoTrackAlt = 0x1E;       // .unk_1E     (player 1)
constexpr uint32_t kMusicInfoVolumeDown = 0x0B;     // .volumeDownFlag
constexpr uint32_t kMusicRawData = 0x030019F4;      // gMusicInfo.musicRawData[768]
constexpr uint32_t kSoundRawData = 0x030025F4;      // gMusicInfo.soundRawData[0xC00]
constexpr uint32_t kSoundRawDataSize = 0x0C00;
constexpr uint32_t kSoundRawHalf = 0x0600;
constexpr uint32_t kPsgSounds = 0x03003464;         // gPsgSounds[4], stride 0x28
constexpr uint32_t kPsgSoundStride = 0x28;
constexpr uint32_t kPsgSoundVarsOffset = 0x24;
constexpr uint32_t kSoundChannelVarsOffset = 0x28;
constexpr uint32_t kSoundCodeAVeneer = 0x03003658;  // gSoundCodeA (CallSoundCodeA)
constexpr uint32_t kSoundCodeBVeneer = 0x03003CB4;  // gSoundCodeB (CallSoundCodeB)
constexpr uint32_t kSoundCodeCVeneer = 0x03003D5C;  // gSoundCodeC (CallSoundCodeC)
constexpr uint32_t kSoundClampTable = 0x080A548A;   // 512-byte clamp table for SoundCodeC
constexpr uint32_t kMusicTrackDataRom = 0x080A8CDC; // sMusicTrackDataRom[8]
constexpr uint32_t kTrackGroupStride = 12;
constexpr uint32_t kSoundDataEntriesDefault = 0x080A8D3C;  // sSoundDataEntries[745]
constexpr uint32_t kSoundPlayEntriesPool = 0x08002734;     // SoundPlay() literal pool ptr
constexpr uint32_t kSoundEntryStride = 8;
constexpr uint32_t kInitTrack = 0x080045A8;         // InitTrack(pTrack, pHeader)
constexpr uint32_t kUpdateAudio = 0x080047A8;       // per-frame sequencer
constexpr uint32_t kTrackVolumePan = 0x0800491C;    // unk_491c(pVariables)

// struct TrackData
constexpr uint32_t kTrackFlags = 0x00;
constexpr uint32_t kTrackAmount = 0x01;
constexpr uint32_t kTrackVolume = 0x06;  // maybe_volume, counts down while fading
constexpr uint32_t kTrackHeader = 0x10;
constexpr uint32_t kTrackVariables = 0x18;
constexpr uint32_t kTrackState = 0x1E;   // bit0 = suspended by an interruption
constexpr uint32_t kTrackQueueFlags = 0x28;
constexpr uint8_t kQueueReturnToMusic = 0x80;  // set by unk_38a8 (jingles)
constexpr uint8_t kFlagPlaying = 0x02;
constexpr uint8_t kFlagFadingOut = 0x08;
constexpr uint8_t kFlagFadingIn = 0x20;

// struct TrackVariables
constexpr uint32_t kTrackVariablesStride = 0x50;
constexpr uint32_t kVarFlags = 0x00;  // bit2 = recompute volume
constexpr uint32_t kVarActive = 0x00;    // unk_0: 0 once the track ended
constexpr uint32_t kVarDelay = 0x02;     // ticks until the next command
constexpr uint32_t kVarScale = 0x05;
constexpr uint32_t kVarScript = 0x24;    // pRawData
constexpr uint8_t kScaleNormal = 0x40;    // unk_2d90(..., 0x100)
constexpr uint8_t kScaleLowered = 0x14;   // unk_2d90(..., 0x50), nav dialogue

constexpr int kPlayers = 8;
constexpr int kOutputRate = 65536;
constexpr std::size_t kMaxTails = 16;

bool in_iwram(uint32_t address) {
    return address >= 0x03000000u && address < 0x03008000u;
}

bool in_rom(uint32_t address) {
    return address >= 0x08000000u && address < 0x0A000000u;
}

// Players whose volume the game lowers during navigation dialogue.
bool is_music_player(int player) { return player == 0 || player == 1 || player == 7; }

// --- Decoded song cache (worker thread) -------------------------------------

struct Song {
    std::vector<int16_t> pcm;  // mono, source rate
    int rate = 0;
};
using SongPtr = std::shared_ptr<const Song>;

struct Decoder {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::string> queue;
    std::unordered_set<std::string> pending;
    std::unordered_set<std::string> failed;
    std::list<std::pair<std::string, SongPtr>> cache;  // front = most recent
    std::size_t cache_bytes = 0;
    bool started = false;
};

constexpr std::size_t kCacheBudget = 384u * 1024u * 1024u;

// Intentionally leaked: the detached worker may still run during static
// destruction at exit.
Decoder& decoder() {
    static Decoder* d = new Decoder();
    return *d;
}

SongPtr decode_file(const std::string& path) {
    auto song = std::make_shared<Song>();
    if (!mf_decode_audio_file(path, song->pcm, song->rate)) return nullptr;
    return song;
}

void evict_locked(Decoder& d) {
    auto it = d.cache.end();
    while (d.cache_bytes > kCacheBudget && it != d.cache.begin()) {
        --it;
        if (it->second.use_count() > 1) continue;  // still playing
        d.cache_bytes -= it->second->pcm.size() * sizeof(int16_t);
        it = d.cache.erase(it);
    }
}

void worker_main() {
    Decoder& d = decoder();
    for (;;) {
        std::string path;
        {
            std::unique_lock<std::mutex> lock(d.mutex);
            d.wake.wait(lock, [&] { return !d.queue.empty(); });
            path = std::move(d.queue.front());
            d.queue.pop_front();
        }
        SongPtr song = decode_file(path);
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            d.pending.erase(path);
            if (!song) {
                d.failed.insert(path);
                std::fprintf(stderr, "[mf_music] could not decode %s\n",
                             path.c_str());
            } else {
                d.cache.emplace_front(path, song);
                d.cache_bytes += song->pcm.size() * sizeof(int16_t);
                evict_locked(d);
                std::fprintf(stderr, "[mf_music] decoded %s (%zu frames @ %d Hz)\n",
                             path.c_str(), song->pcm.size(), song->rate);
            }
            std::fflush(stderr);
        }
    }
}

enum class Fetch { Ready, Pending, Failed };

// Returns the decoded song for `path`, queueing a decode if needed.
Fetch fetch_song(const std::string& path, SongPtr& out) {
    Decoder& d = decoder();
    std::lock_guard<std::mutex> lock(d.mutex);
    if (!d.started) {
        d.started = true;
        std::thread(worker_main).detach();
    }
    for (auto it = d.cache.begin(); it != d.cache.end(); ++it) {
        if (it->first == path) {
            out = it->second;
            d.cache.splice(d.cache.begin(), d.cache, it);
            return Fetch::Ready;
        }
    }
    if (d.failed.count(path)) return Fetch::Failed;
    if (d.pending.insert(path).second) {
        d.queue.push_back(path);
        d.wake.notify_one();
    }
    return Fetch::Pending;
}

void prefetch_configured() {
    std::unordered_set<std::string> seen;
    for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i) {
        const char* p = mf_music_track_path(i);
        if (!p || !p[0] || !seen.insert(p).second) continue;
        SongPtr ignored;
        fetch_song(p, ignored);
    }
}

// --- Guest sound data -------------------------------------------------------

uint32_t track_data(int player) {
    return bus_read_u32(kMusicTrackDataRom +
                        static_cast<uint32_t>(player) * kTrackGroupStride);
}

uint32_t track_vars_base(int player) {
    return bus_read_u32(kMusicTrackDataRom +
                        static_cast<uint32_t>(player) * kTrackGroupStride + 4);
}

uint16_t track_vars_max(int player) {
    return bus_read_u16(kMusicTrackDataRom +
                        static_cast<uint32_t>(player) * kTrackGroupStride + 8);
}

// Discover sSoundDataEntries from SoundPlay's literal pool when valid (handles
// randomizers/ROM hacks that relocate the sound table into expanded ROM).
uint32_t g_sound_data_entries_addr = 0;

uint32_t sound_data_entries_addr() {
    if (g_sound_data_entries_addr == 0) {
        const uint32_t pool = bus_read_u32(kSoundPlayEntriesPool);
        if (in_rom(pool) && in_rom(bus_read_u32(pool)))
            g_sound_data_entries_addr = pool;
        else
            g_sound_data_entries_addr = kSoundDataEntriesDefault;
    }
    return g_sound_data_entries_addr;
}

uint32_t sound_header(int id) {
    return bus_read_u32(sound_data_entries_addr() +
                        static_cast<uint32_t>(id) * kSoundEntryStride);
}

int sound_group(int id) {
    return bus_read_u16(sound_data_entries_addr() +
                        static_cast<uint32_t>(id) * kSoundEntryStride + 4);
}

struct HeaderIndex {
    std::unordered_map<uint32_t, std::vector<int>> ids;
    bool built = false;
};
HeaderIndex g_header_index;

const std::vector<int>* ids_for_header(uint32_t header) {
    if (!g_header_index.built) {
        g_header_index.built = true;
        for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i)
            g_header_index.ids[sound_header(i)].push_back(i);
    }
    const auto it = g_header_index.ids.find(header);
    return it == g_header_index.ids.end() ? nullptr : &it->second;
}

bool has_replacement(int id) {
    const char* p = mf_music_track_path(id);
    return p && p[0];
}

// Sound id playing on `player`, or -1. Ids sharing one header resolve to, in
// order: gMusicInfo's song id (players 0/1), a replaced id meant for this
// player, any replaced id, the first id meant for this player, the first id.
int resolve_sound(int player, uint32_t header) {
    int hinted = -1;
    if (player < 2) {
        hinted = bus_read_u16(
            kMusicInfo + (player == 0 ? kMusicInfoTrack : kMusicInfoTrackAlt));
        if (hinted >= 0 && hinted < 100 && sound_header(hinted) == header)
            return hinted;
    }
    const std::vector<int>* ids = ids_for_header(header);
    if (!ids || ids->empty()) {
        // Randomizer / ROM hack fallback: if PlayMusic set a custom header for
        // a known song slot without updating the stock table, trust gMusicInfo.
        if (player < 2 && hinted >= 0 && hinted < 100) return hinted;
        return -1;
    }
    auto meant_for = [&](int id) {
        return player < 2 ? id < 100 : sound_group(id) == player;
    };
    int fallback = -1;
    for (int id : *ids)
        if (has_replacement(id) && meant_for(id)) return id;
    for (int id : *ids)
        if (has_replacement(id)) return id;
    for (int id : *ids)
        if (meant_for(id)) { fallback = id; break; }
    return fallback >= 0 ? fallback : ids->front();
}

// True when any track of the sound ends in GOTO (the cartridge loops it).
// Fusion ends one-shot tracks with FINE (0xB1) or 0xB6.
std::unordered_map<uint32_t, bool> g_loop_cache;

bool header_loops(uint32_t header) {
    const auto it = g_loop_cache.find(header);
    if (it != g_loop_cache.end()) return it->second;
    bool loops = false;
    const int tracks = std::min<int>(bus_read_u8(header), 16);
    for (int t = 0; t < tracks && !loops; ++t) {
        uint32_t a = bus_read_u32(header + 8 + static_cast<uint32_t>(t) * 4);
        if (!in_rom(a)) continue;
        uint32_t ret = 0;
        for (int steps = 0; steps < 65536; ++steps) {
            const uint8_t b = bus_read_u8(a);
            if (b == 0xB1 || b == 0xB6) break;
            if (b == 0xB2) { loops = true; break; }
            if (b == 0xB3) {  // PATT: call a pattern, one level deep
                ret = a + 5;
                a = bus_read_u32(a + 1);
                if (!in_rom(a)) break;
                continue;
            }
            if (b == 0xB4 && ret) { a = ret; ret = 0; continue; }  // PEND
            a += (b == 0xB5) ? 6 : 1;  // REPT carries count + pointer
        }
    }
    g_loop_cache.emplace(header, loops);
    return loops;
}

// Address of an end-and-return command (0xB6) in the sound's scripts, or 0.
std::unordered_map<uint32_t, uint32_t> g_return_end_cache;

uint32_t header_return_end(uint32_t header) {
    const auto it = g_return_end_cache.find(header);
    if (it != g_return_end_cache.end()) return it->second;
    uint32_t found = 0;
    const int tracks = std::min<int>(bus_read_u8(header), 16);
    for (int t = 0; t < tracks && !found; ++t) {
        uint32_t a = bus_read_u32(header + 8 + static_cast<uint32_t>(t) * 4);
        if (!in_rom(a)) continue;
        uint32_t ret = 0;
        for (int steps = 0; steps < 65536; ++steps) {
            const uint8_t b = bus_read_u8(a);
            if (b == 0xB6) { found = a; break; }
            if (b == 0xB1 || b == 0xB2) break;
            if (b == 0xB3) {
                ret = a + 5;
                a = bus_read_u32(a + 1);
                if (!in_rom(a)) break;
                continue;
            }
            if (b == 0xB4 && ret) { a = ret; ret = 0; continue; }
            a += (b == 0xB5) ? 6 : 1;
        }
    }
    g_return_end_cache.emplace(header, found);
    return found;
}

// Makes every still-running track of a player execute its end command on the
// next sequencer tick. The last one sets queueFlags bit 1, and UpdateTrack
// then restores the music (unk_39cc) exactly as if the jingle had played out.
void end_jingle_now(uint32_t track, uint32_t header) {
    const uint32_t end = header_return_end(header);
    const uint32_t variables = bus_read_u32(track + kTrackVariables);
    if (!end || !in_iwram(variables)) return;
    const int n = std::min<int>(bus_read_u8(track + kTrackAmount), 16);
    for (int i = 0; i < n; ++i) {
        const uint32_t v =
            variables + static_cast<uint32_t>(i) * kTrackVariablesStride;
        if (bus_read_u8(v + kVarActive) == 0) continue;
        bus_write_u32(v + kVarScript, end);
        bus_write_u8(v + kVarDelay, 0);
    }
}

// Sets every channel's volume scale on a player. Only writes when needed.
void set_player_scale(uint32_t track, uint8_t scale) {
    const uint32_t variables = bus_read_u32(track + kTrackVariables);
    if (!in_iwram(variables)) return;
    const int n = std::min<int>(bus_read_u8(track + kTrackAmount), 16);
    for (int i = 0; i < n; ++i) {
        const uint32_t v =
            variables + static_cast<uint32_t>(i) * kTrackVariablesStride;
        if (bus_read_u8(v + kVarScale) == scale) continue;
        bus_write_u8(v + kVarScale, scale);
        bus_write_u8(v + kVarFlags,
                     static_cast<uint8_t>(bus_read_u8(v + kVarFlags) | 4u));
    }
}

// --- Voices -------------------------------------------------------------------

// Replacement music is mastered for full scale but sits under the game's own
// mix, which leaves it sounding quiet next to the cartridge's sound effects;
// it gets this much extra gain (about +3.5 dB). Peaks past kSoftKnee are
// rounded off instead of clipping hard.
constexpr float kReplacementMusicGain = 1.5f;
constexpr float kSoftKnee = 24576.0f;

struct Voice {
    int id = -1;
    std::string path;
    SongPtr song;
    double cursor = 0.0;
    double step = 1.0;
    float gain = 0.0f;
    float level = 1.0f;     // cartridge fade / lowered volume
    float trim_gain = 1.0f; // per-track trim volume (music.ini [MusicTrim])
    int loop_start_ms = 0, loop_end_ms = 0;
    double loop_begin = 0.0;  // loop range in source frames (0/length = whole file)
    double loop_end = 0.0;
    bool loop = false;
    bool waiting = false;   // decode still pending
    bool suspended = false; // guest track suspended (pause): parked, resumes mid-song
    bool finished = false;  // one-shot reached its end
    bool releasing = false; // fading out after the cartridge stopped a loop

    bool active() const { return id >= 0; }
    void stop() { *this = Voice(); }
};

struct Player {
    Voice voice;
    bool muted = false;
};

struct StartEvent {
    uint32_t track;
    uint32_t header;
    int age;
};

Player g_players[kPlayers];

// Sound id last detected on each player (-1 = silent), for the in-game
// Audio menu's "Now playing" readout. Written by update_from_guest (guest
// thread hooks / mix fallback), read by the menu, hence atomic.
std::atomic<int> g_now_playing[kPlayers];

// --- Music / sound effect levels ---------------------------------------------
std::atomic<int> g_level_music{100};
std::atomic<int> g_level_sfx{100};
std::atomic<int> g_level_generation{0};
int g_level_applied = 0;
// Whether each player is playing a song (else a sound effect).
bool g_player_is_music[kPlayers] = {true, true, false, false, false, false, false, true};

struct ScaleRecord {
    uint8_t game;     // the value the game set
    uint8_t written;  // what we replaced it with
};
std::unordered_map<uint32_t, ScaleRecord> g_scale_records;

int level_for_player(int p) {
    return g_player_is_music[p] ? g_level_music.load() : g_level_sfx.load();
}

uint8_t scaled(int value, int level) {
    return static_cast<uint8_t>((value * level + 50) / 100);
}

// Player whose TrackVariables array holds `variables`, or -1.
int player_of_variables(uint32_t variables) {
    for (int p = 0; p < kPlayers; ++p) {
        const uint32_t track = track_data(p);
        if (!in_iwram(track)) continue;
        const uint32_t base = bus_read_u32(track + kTrackVariables);
        const uint32_t n = std::min<uint32_t>(bus_read_u8(track + kTrackAmount), 16);
        if (variables >= base && variables < base + n * kTrackVariablesStride &&
            (variables - base) % kTrackVariablesStride == 0)
            return p;
    }
    return -1;
}

// Asks the game to recompute every track's channel volumes (after a level
// change), which runs the volume hook below.
void request_volume_recompute() {
    for (int p = 0; p < kPlayers; ++p) {
        const uint32_t track = track_data(p);
        if (!in_iwram(track)) continue;
        const uint32_t variables = bus_read_u32(track + kTrackVariables);
        if (!in_iwram(variables)) continue;
        const int n = std::min<int>(bus_read_u8(track + kTrackAmount), 16);
        for (int i = 0; i < n; ++i) {
            const uint32_t v = variables + static_cast<uint32_t>(i) * kTrackVariablesStride;
            bus_write_u8(v + kVarFlags, static_cast<uint8_t>(bus_read_u8(v + kVarFlags) | 4u));
        }
    }
}
std::vector<Voice> g_tails;          // one-shots finishing / loops releasing
std::vector<StartEvent> g_starts;    // InitTrack calls since the last pass
bool g_update_since_mix = false;
bool g_hooks_enabled = false;

// --- Netplay host-only shadow mixer state (never touches guest RAM) ---------
bool g_netplay_mode = false;
bool g_netplay_hooks_enabled = false;
bool g_netplay_any_configured = false;
bool g_netplay_any_muted = false;
uint8_t g_netplay_psg_mute = 0;
int (*g_netplay_playback_active)(void) = nullptr;

int32_t g_shadow_mix[768] = {};
int32_t g_prev_mix[768] = {};
uint8_t g_shadow_sound_raw[kSoundRawDataSize] = {};
bool g_shadow_sound_ready = false;
bool g_frame_mix_started = false;
bool g_pending_ch = false;
bool g_pending_muted = false;
uint32_t g_pending_words = 0;

struct PlayerVarRange {
    uint32_t begin = 0;
    uint32_t end = 0;
};
PlayerVarRange g_player_var_ranges[kPlayers];
bool g_player_var_ranges_built = false;

int player_for_vars(uint32_t pvars) {
    if (!in_iwram(pvars)) return -1;
    if (!g_player_var_ranges_built) {
        g_player_var_ranges_built = true;
        for (int p = 0; p < kPlayers; ++p) {
            const uint32_t base = track_vars_base(p);
            const uint32_t count = std::min<uint32_t>(track_vars_max(p), 16u);
            g_player_var_ranges[p] = {base, base + count * kTrackVariablesStride};
        }
    }
    for (int p = 0; p < kPlayers; ++p) {
        if (pvars >= g_player_var_ranges[p].begin &&
            pvars < g_player_var_ranges[p].end)
            return p;
    }
    return -1;
}

bool any_replacement_configured() {
    for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i)
        if (has_replacement(i)) return true;
    return false;
}

bool netplay_local_active() {
    return g_netplay_mode && g_netplay_playback_active &&
           g_netplay_playback_active() != 0;
}

void update_netplay_psg_mute() {
    uint8_t mask = 0;
    for (int c = 0; c < 4; ++c) {
        const uint32_t base = kPsgSounds + static_cast<uint32_t>(c) * kPsgSoundStride;
        if (bus_read_u8(base) == 0) continue;
        const int p = player_for_vars(bus_read_u32(base + kPsgSoundVarsOffset));
        if (p >= 0 && g_players[p].muted) mask |= static_cast<uint8_t>(1u << c);
    }
    g_netplay_psg_mute = mask;
}

void flush_pending_channel() {
    if (!g_pending_ch) return;
    const uint32_t words = std::min<uint32_t>(g_pending_words, 768u);
    for (uint32_t k = 0; k < words; ++k) {
        const int32_t curr =
            static_cast<int32_t>(bus_read_u32(kMusicRawData + k * 4u));
        if (!g_pending_muted) g_shadow_mix[k] += (curr - g_prev_mix[k]);
        g_prev_mix[k] = curr;
    }
    g_pending_ch = false;
}

void start_voice(Voice& v, int id, const char* path, uint32_t header) {
    v.stop();
    v.id = id;
    v.path = path;
    v.loop = header_loops(header);
    v.waiting = true;
    int trim_volume = 100, loop_start_ms = 0, loop_end_ms = 0;
    mf_music_track_trim(id, &trim_volume, &loop_start_ms, &loop_end_ms);
    v.trim_gain = static_cast<float>(trim_volume) / 100.0f;
    v.loop_start_ms = loop_start_ms;
    v.loop_end_ms = loop_end_ms;
    // Rapid-fire sounds retrigger their replacement many times a second;
    // logging (and flushing) each restart would spam stderr and hitch the
    // audio thread for no benefit. Log each sound/file pair once.
    static int last_logged_id = -1;
    static std::string last_logged_path;
    if (id != last_logged_id || path != last_logged_path) {
        last_logged_id = id;
        last_logged_path = path;
        std::fprintf(stderr, "[mf_music] sound %d -> %s (%s)\n", id, path,
                     v.loop ? "loop" : "once");
        std::fflush(stderr);
    }
}

// Returns false when the voice should be dropped (decode failed).
bool resolve_voice(Voice& v) {
    if (!v.waiting) return true;
    SongPtr song;
    switch (fetch_song(v.path, song)) {
        case Fetch::Ready:
            v.song = std::move(song);
            v.step = static_cast<double>(v.song->rate) / kOutputRate;
            v.loop_begin = v.loop_start_ms * static_cast<double>(v.song->rate) / 1000.0;
            v.loop_end = v.loop_end_ms > 0
                             ? v.loop_end_ms * static_cast<double>(v.song->rate) / 1000.0
                             : 0.0;
            v.cursor = 0.0;
            v.gain = 0.0f;
            v.waiting = false;
            return true;
        case Fetch::Pending:
            return true;
        case Fetch::Failed:
            return false;
    }
    return false;
}

// Hands a voice over to the tail list: one-shots finish, loops fade out.
void release_voice(Voice& v) {
    v.suspended = false;  // a released voice plays out, suspended or not
    if (v.active() && !v.waiting && v.song && !v.finished) {
        if (v.loop) v.releasing = true;
        if (g_tails.size() >= kMaxTails) g_tails.erase(g_tails.begin());
        g_tails.push_back(std::move(v));
    }
    v.stop();
}

// Mixes a voice; returns false once it has nothing more to play.
bool mix_voice(Voice& v, int16_t* samples, std::size_t frames) {
    if (v.suspended) return true;  // parked while the guest track is suspended
    if (v.waiting) return true;
    if (v.finished || !v.song || v.song->pcm.empty()) return false;
    const std::vector<int16_t>& pcm = v.song->pcm;
    const double length = static_cast<double>(pcm.size());
    const double end = (v.loop && v.loop_end > v.loop_begin && v.loop_end < length)
                           ? v.loop_end
                           : length;
    const double begin = (v.loop && v.loop_begin > 0.0 && v.loop_begin < end)
                             ? v.loop_begin
                             : 0.0;
    for (std::size_t n = 0; n < frames; ++n) {
        if (v.cursor >= end) {
            if (!v.loop) { v.finished = true; return false; }
            v.cursor = begin + std::fmod(v.cursor - begin, end - begin);
        }
        if (v.releasing) {
            v.gain -= 1.0f / 1280.0f;  // ~20 ms fade-out
            if (v.gain <= 0.0f) { v.finished = true; return false; }
        } else {
            v.gain = std::min(1.0f, v.gain + 1.0f / 320.0f);  // ~5 ms fade-in
        }
        const std::size_t i = static_cast<std::size_t>(v.cursor);
        const std::size_t j = (i + 1 < pcm.size()) ? i + 1 : (v.loop ? 0 : i);
        const double frac = v.cursor - static_cast<double>(i);
        const double s = pcm[i] + (pcm[j] - pcm[i]) * frac;
        float mixed = static_cast<float>(samples[n]) +
                      static_cast<float>(s) * v.gain * v.level * v.trim_gain;
        const float over = std::fabs(mixed) - kSoftKnee;
        if (over > 0.0f) {
            const float room = 32767.0f - kSoftKnee;
            mixed = std::copysign(kSoftKnee + over / (1.0f + over / room), mixed);
        }
        samples[n] = static_cast<int16_t>(std::clamp(mixed, -32768.0f, 32767.0f));
        v.cursor += v.step;
    }
    return true;
}

bool consume_start(uint32_t track, uint32_t header) {
    bool found = false;
    for (auto it = g_starts.begin(); it != g_starts.end();) {
        if (it->track == track && it->header == header) {
            found = true;
            it = g_starts.erase(it);
        } else {
            ++it;
        }
    }
    return found;
}

// One detection + mute pass over every music player.
// When `mutate_guest` is false (netplay), no guest memory is ever written;
// replaced tracks are muted strictly on the host shadow audio path.
void update_from_guest(bool mutate_guest) {
    const int generation = g_level_generation.load();
    if (generation != g_level_applied) {
        g_level_applied = generation;
        if (mutate_guest) request_volume_recompute();
    }
    const bool lowered =
        (bus_read_u8(kMusicInfo + kMusicInfoVolumeDown) & 0x80) != 0;
    bool any_muted = false;

    for (int p = 0; p < kPlayers; ++p) {
        Player& player = g_players[p];
        const uint32_t track = track_data(p);
        if (!in_iwram(track)) {
            g_now_playing[p].store(-1);
            continue;
        }

        const uint8_t flags = bus_read_u8(track + kTrackFlags);
        const uint8_t state = bus_read_u8(track + kTrackState);
        const uint32_t header = bus_read_u32(track + kTrackHeader);
        const bool suspended = (flags & kFlagPlaying) && (state & 1) && in_rom(header);
        const bool playing = (flags & kFlagPlaying) && !(state & 1) && in_rom(header);
        const bool restarted = playing && consume_start(track, header);
        const uint8_t restore =
            (lowered && is_music_player(p)) ? kScaleLowered : kScaleNormal;

        const int id = playing ? resolve_sound(p, header) : -1;
        g_now_playing[p].store(id);
        if (playing) g_player_is_music[p] = id >= 0 ? id < 100 : p < 2;
        const char* path = id >= 0 ? mf_music_track_path(id) : nullptr;
        const bool replaced = path && path[0];
        Voice& v = player.voice;

        if (suspended) {
            // The cartridge suspended this track (the pause menu via
            // DecreaseMusicVolume, or a jingle interruption): it keeps
            // its header and script cursor and resumes mid-song with no
            // new InitTrack. Park our voice for the duration instead of
            // releasing it to the tails (where it would keep playing
            // under the pause screen) and restarting it from the top on
            // resume.
            const int sid = resolve_sound(p, header);
            const char* spath = sid >= 0 ? mf_music_track_path(sid) : nullptr;
            if (spath && spath[0] && v.id == sid && v.path == spath) {
                v.suspended = true;
                continue;
            }
            // A different (or unreplaced) sound is suspended: drop any
            // voice we were playing for this player, as for a stop.
            if (v.active()) release_voice(v);
            if (player.muted) {
                if (mutate_guest) set_player_scale(track, restore);
                player.muted = false;
            }
            continue;
        }
        if (v.suspended) v.suspended = false;  // resumed: carry on the same voice

        if (!replaced) {
            if (v.active()) release_voice(v);
            if (player.muted) {
                if (mutate_guest && playing) set_player_scale(track, restore);
                player.muted = false;
            }
            continue;
        }

        if (v.id != id || v.path != path || restarted) {
            release_voice(v);
            start_voice(v, id, path, header);
        }
        if (!resolve_voice(v)) {
            // Unreadable file: fall back to the cartridge sound.
            v.stop();
            if (mutate_guest && player.muted) set_player_scale(track, restore);
            player.muted = false;
            continue;
        }

        if (mutate_guest) set_player_scale(track, 0);
        player.muted = true;
        any_muted = true;

        // Follow the cartridge's fades (room transitions, events) and the
        // lowered music volume during navigation dialogue.
        float level = 1.0f;
        if (flags & (kFlagFadingOut | kFlagFadingIn))
            level = static_cast<float>(bus_read_u16(track + kTrackVolume)) / 65535.0f;
        if (lowered && is_music_player(p))
            level *= static_cast<float>(kScaleLowered) / kScaleNormal;
        v.level = level * static_cast<float>(level_for_player(p)) / 100.0f;
        if (g_player_is_music[p]) v.level *= kReplacementMusicGain;

        // A replacement jingle that already finished: bring the room music
        // back now instead of after the original jingle's length (solo only;
        // netplay never mutates guest script cursors).
        if (mutate_guest && !v.loop && v.finished &&
            (bus_read_u8(track + kTrackQueueFlags) & kQueueReturnToMusic))
            end_jingle_now(track, header);
    }

    if (!mutate_guest) {
        g_netplay_any_muted = any_muted;
        update_netplay_psg_mute();
    }

    // Starts whose InitTrack has not taken effect yet get one more pass.
    for (auto it = g_starts.begin(); it != g_starts.end();) {
        if (++it->age > 2) it = g_starts.erase(it);
        else ++it;
    }
}

// unk_491c entry: scale the track's volume scale by the player's level.
int track_volume_hook(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    if (g_netplay_mode) return 0;  // levels are solo-only; netplay never writes guest RAM
    const uint32_t v = cpu->R[0];
    if (!in_iwram(v)) return 0;
    const int p = player_of_variables(v);
    if (p < 0) return 0;
    const int level = level_for_player(p);
    const uint8_t now = bus_read_u8(v + kVarScale);
    auto it = g_scale_records.find(v);
    uint8_t game = now;
    if (it != g_scale_records.end() && it->second.written == now) {
        game = it->second.game;
    } else if (it == g_scale_records.end() && level < 100) {
        // No record (a state was just loaded): a value that is exactly a
        // scaled normal or lowered scale is taken to be one.
        if (now != kScaleNormal && now == scaled(kScaleNormal, level)) game = kScaleNormal;
        else if (now != kScaleLowered && now == scaled(kScaleLowered, level)) game = kScaleLowered;
    }
    if (level >= 100) {
        if (game != now) bus_write_u8(v + kVarScale, game);
        if (it != g_scale_records.end()) g_scale_records.erase(it);
        return 0;
    }
    const uint8_t target = scaled(game, level);
    if (target != now) bus_write_u8(v + kVarScale, target);
    g_scale_records[v] = {game, target};
    return 0;  // the guest computes the channel volumes from the scaled value
}

int init_track_hook(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    if (g_netplay_mode && !netplay_local_active()) return 0;
    if (g_starts.size() < 64)
        g_starts.push_back({cpu->R[0], cpu->R[1], 0});
    return 0;  // observe only; the guest InitTrack runs unchanged
}

int update_audio_hook(uint32_t, int, ArmCpuState*) {
    if (g_netplay_mode && !netplay_local_active()) return 0;
    static bool announced = false;
    if (!announced) {
        announced = true;
        std::fprintf(stderr, "[mf_music] UpdateAudio hook active%s\n",
                     g_netplay_mode ? " (netplay shadow)" : "");
        std::fflush(stderr);
    }
    update_from_guest(!g_netplay_mode);
    g_update_since_mix = true;
    return 0;
}

int sound_b_hook(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !netplay_local_active()) return 0;
    if (cpu->R[2] == kMusicRawData) {
        g_frame_mix_started = false;
        g_pending_ch = false;
        g_pending_words = 0;
        std::memset(g_shadow_mix, 0, sizeof(g_shadow_mix));
    }
    return 0;
}

int sound_a_hook(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !netplay_local_active()) return 0;
    const uint32_t channel = cpu->R[0];
    const uint32_t words = std::min<uint32_t>(cpu->R[2] * 8u, 768u);
    if (!g_frame_mix_started) {
        for (uint32_t k = 0; k < words; ++k)
            g_prev_mix[k] = static_cast<int32_t>(bus_read_u32(kMusicRawData + k * 4u));
        g_frame_mix_started = true;
    } else {
        flush_pending_channel();
    }
    const uint32_t pvars = in_iwram(channel)
        ? bus_read_u32(channel + kSoundChannelVarsOffset) : 0;
    const int p = player_for_vars(pvars);
    g_pending_ch = true;
    g_pending_muted = (p >= 0 && g_players[p].muted);
    g_pending_words = words;
    return 0;
}

int sound_c_hook(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !netplay_local_active()) return 0;
    flush_pending_channel();
    const uint32_t dst = cpu->R[0];
    const uint32_t src = cpu->R[1];
    const uint32_t count = cpu->R[2];
    if (dst < kSoundRawData || src < kMusicRawData ||
        src >= kMusicRawData + 768u * 4u)
        return 0;
    const uint32_t dst_off = dst - kSoundRawData;
    const uint32_t src_word = (src - kMusicRawData) / 4u;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t wbase = src_word + i * 8u;
        const uint32_t bbase = dst_off + i * 4u;
        if (wbase + 8u > 768u || bbase + 4u > kSoundRawHalf) break;
        for (uint32_t j = 0; j < 4u; ++j) {
            const uint32_t l_idx =
                (static_cast<uint32_t>(g_shadow_mix[wbase + j * 2u]) >> 7) & 0x1FFu;
            const uint32_t r_idx =
                (static_cast<uint32_t>(g_shadow_mix[wbase + j * 2u + 1u]) >> 7) & 0x1FFu;
            g_shadow_sound_raw[bbase + j] = bus_read_u8(kSoundClampTable + l_idx);
            g_shadow_sound_raw[bbase + kSoundRawHalf + j] =
                bus_read_u8(kSoundClampTable + r_idx);
        }
    }
    g_shadow_sound_ready = true;
    return 0;
}

void enable_hooks() {
    if (g_hooks_enabled) return;
    g_hooks_enabled = true;
    gba_mod_register_function_entry_plugin("mf-music-init-track", kInitTrack, 1,
                                           &init_track_hook);
    gba_mod_register_function_entry_plugin("mf-music-update-audio", kUpdateAudio,
                                           1, &update_audio_hook);
    gba_mod_register_function_entry_plugin("mf-music-track-volume", kTrackVolumePan,
                                           1, &track_volume_hook);
    gba_mod_set_function_hook_enabled("mf-music-init-track", 1);
    gba_mod_set_function_hook_enabled("mf-music-update-audio", 1);
    gba_mod_set_function_hook_enabled("mf-music-track-volume", 1);
}

void enable_netplay_hooks() {
    enable_hooks();
    if (g_netplay_hooks_enabled) return;
    g_netplay_hooks_enabled = true;
    gba_mod_register_function_entry_plugin("mf-music-sound-b", kSoundCodeBVeneer, 1,
                                           &sound_b_hook);
    gba_mod_register_function_entry_plugin("mf-music-sound-a", kSoundCodeAVeneer, 1,
                                           &sound_a_hook);
    gba_mod_register_function_entry_plugin("mf-music-sound-c", kSoundCodeCVeneer, 1,
                                           &sound_c_hook);
    gba_mod_set_function_hook_enabled("mf-music-sound-b", 1);
    gba_mod_set_function_hook_enabled("mf-music-sound-a", 1);
    gba_mod_set_function_hook_enabled("mf-music-sound-c", 1);
}

void disable_netplay_hooks() {
    if (g_netplay_hooks_enabled) {
        gba_mod_set_function_hook_enabled("mf-music-sound-b", 0);
        gba_mod_set_function_hook_enabled("mf-music-sound-a", 0);
        gba_mod_set_function_hook_enabled("mf-music-sound-c", 0);
        g_netplay_hooks_enabled = false;
    }
    if (g_hooks_enabled) {
        gba_mod_set_function_hook_enabled("mf-music-init-track", 0);
        gba_mod_set_function_hook_enabled("mf-music-update-audio", 0);
        g_hooks_enabled = false;
    }
}

void mix_active_voices(int16_t* samples, std::size_t frames) {
    for (Player& player : g_players) {
        Voice& v = player.voice;
        if (!v.active()) continue;
        mix_voice(v, samples, frames);  // a finished one-shot stays silent
    }
    for (auto it = g_tails.begin(); it != g_tails.end();) {
        if (mix_voice(*it, samples, frames))
            ++it;
        else
            it = g_tails.erase(it);
    }

    // Test hook: MF_AUDIO_CAPTURE=<file> appends the mixed output (mono S16,
    // 65536 Hz) so level changes can be measured.
    static std::FILE* capture = [] {
        const char* path = std::getenv("MF_AUDIO_CAPTURE");
        if (!path || !path[0]) return static_cast<std::FILE*>(nullptr);
        std::FILE* f = std::fopen(path, "wb");
        if (f) std::setvbuf(f, nullptr, _IOFBF, 1 << 16);
        return f;
    }();
    if (capture) {
        std::fwrite(samples, sizeof(int16_t), frames, capture);
        // Flush in chunks so a killed test keeps most of its capture
        // instead of losing the stdio buffer.
        static std::size_t captured = 0;
        captured += frames;
        if (captured >= 65536) {
            std::fflush(capture);
            captured = 0;
        }
    }
}

}  // namespace

extern "C" void mf_music_audio_mix(int16_t* samples, std::size_t frames) {
    if (!samples || frames == 0) return;

    static bool prefetched = false;
    if (!prefetched) {
        prefetched = true;
        prefetch_configured();
    }
    enable_hooks();

    if (!g_update_since_mix) update_from_guest(true);
    g_update_since_mix = false;

    mix_active_voices(samples, frames);
}

extern "C" void mf_music_netplay_begin(int (*playback_active)(void)) {
    mf_music_reset_overlay();
    g_netplay_mode = true;
    g_netplay_playback_active = playback_active;
    g_netplay_any_configured = any_replacement_configured();
    g_netplay_any_muted = false;
    g_netplay_psg_mute = 0;
    g_shadow_sound_ready = false;
    g_frame_mix_started = false;
    g_pending_ch = false;
    g_pending_words = 0;
    std::memset(g_shadow_mix, 0, sizeof(g_shadow_mix));
    std::memset(g_prev_mix, 0, sizeof(g_prev_mix));
    std::memset(g_shadow_sound_raw, 0, sizeof(g_shadow_sound_raw));
    if (g_netplay_any_configured) {
        prefetch_configured();
        enable_netplay_hooks();
    }
}

extern "C" void mf_music_netplay_end(void) {
    disable_netplay_hooks();
    g_netplay_mode = false;
    g_netplay_playback_active = nullptr;
    g_netplay_any_configured = false;
    g_netplay_any_muted = false;
    g_netplay_psg_mute = 0;
    g_shadow_sound_ready = false;
    mf_music_reset_overlay();
}

extern "C" void mf_music_netplay_mix(int16_t* samples, std::size_t frames) {
    if (!samples || frames == 0 || !g_netplay_mode || !g_netplay_any_configured) return;
    if (!g_update_since_mix) update_from_guest(false);
    g_update_since_mix = false;
    mix_active_voices(samples, frames);
}

extern "C" bool mf_music_netplay_filter_active(void) {
    return g_netplay_mode && g_netplay_any_configured &&
           (g_netplay_any_muted || g_netplay_psg_mute != 0);
}

extern "C" bool mf_music_netplay_read_fifo_word(uint32_t src_addr, uint32_t* out_word) {
    if (!out_word || !g_shadow_sound_ready ||
        src_addr < kSoundRawData || src_addr + 4u > kSoundRawData + kSoundRawDataSize)
        return false;
    const uint32_t off = src_addr - kSoundRawData;
    *out_word = static_cast<uint32_t>(g_shadow_sound_raw[off]) |
                (static_cast<uint32_t>(g_shadow_sound_raw[off + 1u]) << 8) |
                (static_cast<uint32_t>(g_shadow_sound_raw[off + 2u]) << 16) |
                (static_cast<uint32_t>(g_shadow_sound_raw[off + 3u]) << 24);
    return true;
}

extern "C" uint8_t mf_music_netplay_psg_mute_mask(void) {
    return g_netplay_psg_mute;
}

extern "C" void mf_music_reset_overlay(void) {
    for (Player& player : g_players) player = Player();
    for (auto& now : g_now_playing) now.store(-1);
    g_tails.clear();
    g_starts.clear();
    g_update_since_mix = false;
    g_sound_data_entries_addr = 0;
    g_header_index = HeaderIndex();
    g_player_var_ranges_built = false;
    g_loop_cache.clear();
    g_return_end_cache.clear();
    g_scale_records.clear();
    g_level_applied = g_level_generation.load() - 1;  // recompute on the next pass
}

extern "C" void mf_music_set_mix_volumes(int music, int sfx) {
    g_level_music = std::clamp(music, 0, 100);
    g_level_sfx = std::clamp(sfx, 0, 100);
    ++g_level_generation;
}

// Copies the sound id detected on each player (-1 = silent) into out_ids
// (at most max_players entries) and returns how many were written.
extern "C" int mf_music_now_playing(int* out_ids, int max_players) {
    if (!out_ids || max_players <= 0) return 0;
    const int n = std::min(max_players, kPlayers);
    for (int i = 0; i < n; ++i) out_ids[i] = g_now_playing[i].load();
    return n;
}
