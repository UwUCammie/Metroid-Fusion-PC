// mf_music_playback_test.cpp - custom music/SFX overlay against a simulated guest.
//
// Models Metroid Fusion's eight music players, sSoundDataEntries and sound
// headers (with looping and one-shot track scripts) in fake guest memory, and
// drives the overlay through the same InitTrack / UpdateAudio hooks the game
// would hit. Covers: songs via PlayMusic, jingles that leave gMusicInfo stale,
// popups on the second player, sound effects on players 2-7, retriggering,
// loop-vs-once taken from the sound script, fades, and unreplaced sounds.
//
// Usage: mf_music_playback_test <long.ogg> <short-clip.ogg>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "mf_music.h"
#include "mod_function_hooks.h"
#include "runtime_arm.h"

namespace {

std::unordered_map<uint32_t, uint8_t> g_mem;
std::string g_paths[MF_MUSIC_TRACK_COUNT];
std::unordered_map<uint32_t, GBAModFunctionEntryCallback> g_hooks;
std::unordered_map<std::string, bool> g_hook_enabled;

constexpr uint32_t kMusicInfo = 0x030019D0;
constexpr uint32_t kTrackRom = 0x080A8CDC;
constexpr uint32_t kEntries = 0x080A8D3C;
constexpr uint32_t kHeaders = 0x08300000;
constexpr uint32_t kInitTrack = 0x080045A8;
constexpr uint32_t kUpdateAudio = 0x080047A8;
constexpr uint32_t kTrackVolumePan = 0x0800491C;

int always_active() { return 1; }
constexpr uint32_t kPlayerTrack[8] = {0x03005530, 0x03005470, 0x030055B0, 0x03005430,
                                      0x030054F0, 0x030055F0, 0x030054B0, 0x03005570};
constexpr uint32_t kPlayerVars[8] = {0x03003E10, 0x03004130, 0x03004450, 0x030044F0,
                                     0x03004590, 0x03004630, 0x030046D0, 0x030047C0};
constexpr int kChannels = 2;

// Sound ids used by the test and how their scripts end (even ids: 0xB6).
constexpr int kTitle = 74, kSector1 = 4, kItemJingle = 16, kPopup = 20;
constexpr int kBeamFire = 200, kCharging = 225, kBombSet = 221;

void w8(uint32_t a, uint8_t v) { g_mem[a] = v; }
void w16(uint32_t a, uint16_t v) { w8(a, v & 0xFF); w8(a + 1, v >> 8); }
void w32(uint32_t a, uint32_t v) { w16(a, v & 0xFFFF); w16(a + 2, v >> 16); }
uint8_t r8(uint32_t a) {
    const auto it = g_mem.find(a);
    return it == g_mem.end() ? 0 : it->second;
}

uint32_t header_of(int id) { return kHeaders + static_cast<uint32_t>(id) * 0x40u; }

bool loops(int id) {
    return id == kTitle || id == kSector1 || id == kCharging;
}

int group_of(int id) {
    if (id < 100) return 0;
    return 2 + id % 6;
}

void reset_guest() {
    g_mem.clear();
    for (int p = 0; p < 8; ++p) {
        w32(kTrackRom + p * 12, kPlayerTrack[p]);
        w32(kTrackRom + p * 12 + 4, kPlayerVars[p]);
    }
    for (int i = 0; i < 745; ++i) {
        const uint32_t h = header_of(i);
        w32(kEntries + i * 8, h);
        w16(kEntries + i * 8 + 4, static_cast<uint16_t>(group_of(i)));
        // Header: 1 track, voicegroup, track pointer.
        w8(h, 1);
        w32(h + 8, h + 0x20);
        // Track: KEYSH 0, W01, then GOTO start (loop) or FINE.
        const uint32_t t = h + 0x20;
        w8(t, 0xBC); w8(t + 1, 0); w8(t + 2, 0x81);
        if (loops(i)) { w8(t + 3, 0xB2); w32(t + 4, t); }
        else { w8(t + 3, (i % 2) ? 0xB1 : 0xB6); }
    }
}

// InitTrack(): through the hook first (as the interpreter does), then the
// player starts `id` with its volume scale back to normal.
void play(int player, int id) {
    const uint32_t t = kPlayerTrack[player];
    const auto hook = g_hooks.find(kInitTrack);
    if (hook != g_hooks.end() && g_hook_enabled["mf-music-init-track"]) {
        ArmCpuState cpu{};
        cpu.R[0] = t;
        cpu.R[1] = header_of(id);
        hook->second(kInitTrack, 1, &cpu);
    }
    w8(t + 0x00, 0x02);
    w8(t + 0x01, kChannels);
    w32(t + 0x10, header_of(id));
    w32(t + 0x18, kPlayerVars[player]);
    w8(t + 0x1E, 0);
    w8(t + 0x28, 0);  // queueFlags
    for (int i = 0; i < kChannels; ++i) {
        const uint32_t v = kPlayerVars[player] + i * 0x50;
        w8(v + 0x00, 0x80);  // channel running
        w8(v + 0x02, 5);     // delay
        w32(v + 0x24, header_of(id) + 0x20);  // script position
        w8(v + 5, 0x40);
    }
}

uint32_t r32(uint32_t a) {
    return static_cast<uint32_t>(r8(a)) | (static_cast<uint32_t>(r8(a + 1)) << 8) |
           (static_cast<uint32_t>(r8(a + 2)) << 16) | (static_cast<uint32_t>(r8(a + 3)) << 24);
}
// True when every channel of the player was sent to its 0xB6 end command.
bool sent_to_end(int player, int id) {
    for (int i = 0; i < kChannels; ++i) {
        const uint32_t v = kPlayerVars[player] + i * 0x50;
        if (r32(v + 0x24) != header_of(id) + 0x20 + 3 || r8(v + 0x02) != 0) return false;
    }
    return true;
}

void stop(int player) { w8(kPlayerTrack[player] + 0x00, 0); }
uint8_t scale(int player) { return r8(kPlayerVars[player] + 5); }

// One game frame: UpdateAudio (hook) then the host audio mix. Returns the
// overlay's peak level for that frame.
int frame() {
    const auto hook = g_hooks.find(kUpdateAudio);
    if (hook != g_hooks.end() && g_hook_enabled["mf-music-update-audio"])
        hook->second(kUpdateAudio, 1, nullptr);
    std::vector<int16_t> buf(1092, 0);
    mf_music_audio_mix(buf.data(), buf.size());
    int peak = 0;
    for (int16_t s : buf) peak = std::max(peak, std::abs(static_cast<int>(s)));
    return peak;
}

bool wait_for_audio(int max_ms = 8000) {
    for (int ms = 0; ms < max_ms; ms += 5) {
        if (frame() > 0) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// Frames until the overlay is audible (no sleeping: decode must be cached).
int frames_until_audio(int limit) {
    for (int i = 0; i < limit; ++i)
        if (frame() > 0) return i;
    return limit;
}

// Frames of audio until silence (max `limit`).
int audible_frames(int limit) {
    int n = 0;
    int quiet = 0;
    for (int i = 0; i < limit; ++i) {
        if (frame() > 0) { n = i + 1; quiet = 0; }
        else if (++quiet > 30) break;
    }
    return n;
}

int g_failures = 0;
#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                  \
        }                                                                  \
    } while (0)

}  // namespace

extern "C" {
uint8_t bus_read_u8(uint32_t a) { return r8(a); }
uint16_t bus_read_u16(uint32_t a) { return static_cast<uint16_t>(r8(a) | (r8(a + 1) << 8)); }
uint32_t bus_read_u32(uint32_t a) {
    return static_cast<uint32_t>(bus_read_u16(a)) |
           (static_cast<uint32_t>(bus_read_u16(a + 2)) << 16);
}
void bus_write_u8(uint32_t a, uint8_t v) { w8(a, v); }
void bus_write_u32(uint32_t a, uint32_t v) { w32(a, v); }

const char* mf_music_track_path(int index) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return nullptr;
    return g_paths[index].c_str();
}

int g_trim_volume[MF_MUSIC_TRACK_COUNT];
int g_trim_loop_start_ms[MF_MUSIC_TRACK_COUNT];
int g_trim_loop_end_ms[MF_MUSIC_TRACK_COUNT];
void mf_music_track_trim(int index, int* volume, int* loop_start_ms,
                         int* loop_end_ms) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return;
    if (volume) *volume = g_trim_volume[index];
    if (loop_start_ms) *loop_start_ms = g_trim_loop_start_ms[index];
    if (loop_end_ms) *loop_end_ms = g_trim_loop_end_ms[index];
}

int gba_mod_register_function_entry_plugin(const char*, uint32_t addr, int,
                                           GBAModFunctionEntryCallback cb) {
    g_hooks[addr] = cb;
    return 1;
}
int gba_mod_set_function_hook_enabled(const char* id, int enabled) {
    g_hook_enabled[id] = enabled != 0;
    return 1;
}
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <long.ogg> <short-clip.ogg>\n", argv[0]);
        return 2;
    }
    const std::string song = argv[1];
    const std::string clip = argv[2];
    for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i) g_trim_volume[i] = 100;
    g_paths[kTitle] = song;
    g_paths[kItemJingle] = clip;
    g_paths[kPopup] = clip;
    g_paths[kBeamFire] = clip;
    g_paths[kCharging] = clip;
    reset_guest();
    mf_music_reset_overlay();

    // 1. Title via PlayMusic on player 0 (gMusicInfo.musicTrack = 74). The
    //    first mix call enables the hooks.
    w16(kMusicInfo + 0x1C, kTitle);
    play(0, kTitle);
    CHECK(wait_for_audio());
    CHECK(scale(0) == 0);
    {
        int ids[8] = {};
        CHECK(mf_music_now_playing(ids, 8) == 8);
        CHECK(ids[0] == kTitle);
        CHECK(ids[1] == -1);
    }
    CHECK(g_hook_enabled["mf-music-init-track"]);
    CHECK(g_hook_enabled["mf-music-update-audio"]);

    // 2. InitTrack re-runs: UpdateAudio re-applies the mute before the mix.
    play(0, kTitle);
    frame();
    CHECK(scale(0) == 0);

    // 3. Unreplaced area music: overlay releases and unmutes.
    w16(kMusicInfo + 0x1C, kSector1);
    play(0, kSector1);
    for (int i = 0; i < 3; ++i) frame();
    CHECK(frame() == 0);
    CHECK(scale(0) == 0x40);
    {
        int ids[8] = {};
        CHECK(mf_music_now_playing(ids, 8) == 8);
        CHECK(ids[0] == kSector1);  // detected even without a replacement
    }

    // 4. Item jingle via unk_38a8: player 0 stopped, player 1 plays 16 with
    //    queueFlags 0x80 (return to the room music), gMusicInfo still says
    //    Sector 1. The jingle is a one-shot, so the replacement plays once.
    stop(0);
    w8(kMusicInfo + 0x20, 1);
    play(1, kItemJingle);
    w8(kPlayerTrack[1] + 0x28, 0x80);
    CHECK(wait_for_audio());
    CHECK(scale(1) == 0);
    {
        int ids[8] = {};
        CHECK(mf_music_now_playing(ids, 8) == 8);
        CHECK(ids[1] == kItemJingle);
    }
    CHECK(!sent_to_end(1, kItemJingle));  // still playing: left alone
    const int jingle = audible_frames(60 * 20);
    std::printf("item jingle (once): %d frames\n", jingle);
    CHECK(jingle > 0 && jingle < 60 * 10);
    // The replacement is over while the cartridge jingle would still run:
    // its channels are sent to their end command so the game brings the
    // room music back now.
    frame();
    CHECK(sent_to_end(1, kItemJingle));

    // 5. Message popup via SoundPlay_3b1c on player 1 while area music plays
    //    unreplaced on player 0.
    stop(1);
    frame();
    w8(kMusicInfo + 0x20, 0);
    play(0, kSector1);
    play(1, kPopup);
    CHECK(wait_for_audio());
    CHECK(scale(1) == 0);
    CHECK(scale(0) == 0x40);
    audible_frames(600);
    frame();
    CHECK(!sent_to_end(1, kPopup));  // no queued return: never cut short
    stop(1);

    // 6. One-shot sound effect on its own player (SoundPlay -> group 2+).
    const int beam_player = group_of(kBeamFire);
    play(beam_player, kBeamFire);
    const int latency = frames_until_audio(60);
    std::printf("beam: audible after %d frame(s)\n", latency);
    CHECK(latency < 12);  // cached: only the clip's own lead-in silence
    CHECK(scale(beam_player) == 0);
    const int single = latency + audible_frames(60 * 10);

    // 7. Retrigger while still playing (rapid fire): each InitTrack restarts
    //    the replacement, earlier shots keep ringing as tails.
    play(beam_player, kBeamFire);
    for (int i = 0; i < single / 2; ++i) frame();
    play(beam_player, kBeamFire);
    const int after_retrigger = audible_frames(60 * 10);
    std::printf("beam: single %d frames, after retrigger %d frames\n", single,
                after_retrigger);
    CHECK(after_retrigger >= single - 2);

    // 8. Looping sound effect (script ends with GOTO): loops for as long as
    //    the game plays it, then fades out quickly when it stops.
    const int charge_player = group_of(kCharging);
    play(charge_player, kCharging);
    for (int i = 0; i < single * 2; ++i) frame();
    int loud = 0;
    for (int i = 0; i < single; ++i) loud += frame() > 0 ? 1 : 0;
    std::printf("charge loop: %d audible frames in its third pass\n", loud);
    CHECK(loud > single / 2);  // still playing well past the clip's length
    CHECK(scale(charge_player) == 0);
    stop(charge_player);
    frame();
    frame();
    CHECK(frame() == 0);

    // 9. Unreplaced sound effect: untouched.
    const int bomb_player = group_of(kBombSet);
    play(bomb_player, kBombSet);
    frame();
    CHECK(scale(bomb_player) == 0x40);

    // 10. Cartridge fade-out: replacement follows the player's volume.
    w16(kMusicInfo + 0x1C, kTitle);
    play(0, kTitle);
    CHECK(wait_for_audio());
    w8(kPlayerTrack[0], 0x02 | 0x08);
    w16(kPlayerTrack[0] + 0x06, 0);
    CHECK(frame() == 0);

    // 11. Per-track trim volume 0: the replacement is still detected and
    // the cartridge muted, but nothing is audible. Restoring it plays again.
    g_trim_volume[kTitle] = 0;
    play(0, kTitle);
    for (int i = 0; i < 30; ++i) CHECK(frame() == 0);
    CHECK(scale(0) == 0);
    g_trim_volume[kTitle] = 100;
    play(0, kTitle);
    CHECK(wait_for_audio());

    // 12. Netplay guard: the volume hook (solo-only levels) must not write
    // guest RAM while a rollback session is active, and must scale again
    // once solo play resumes.
    mf_music_set_mix_volumes(50, 50);
    const int bomb_player2 = group_of(kBombSet);
    play(bomb_player2, kBombSet);
    mf_music_netplay_begin(always_active);
    {
        const auto vhook = g_hooks.find(kTrackVolumePan);
        CHECK(vhook != g_hooks.end());
        if (vhook != g_hooks.end()) {
            ArmCpuState cpu{};
            cpu.R[0] = kPlayerVars[bomb_player2];
            vhook->second(kTrackVolumePan, 1, &cpu);
            CHECK(scale(bomb_player2) == 0x40);  // untouched in netplay
        }
    }
    mf_music_netplay_end();
    {
        const auto vhook = g_hooks.find(kTrackVolumePan);
        CHECK(vhook != g_hooks.end());
        if (vhook != g_hooks.end()) {
            ArmCpuState cpu{};
            cpu.R[0] = kPlayerVars[bomb_player2];
            vhook->second(kTrackVolumePan, 1, &cpu);
            CHECK(scale(bomb_player2) == 0x20);  // solo: scaled by 50%
            mf_music_set_mix_volumes(100, 100);
            vhook->second(kTrackVolumePan, 1, &cpu);
            CHECK(scale(bomb_player2) == 0x40);  // restored at 100
        }
    }

    // 13. Pause suspension: opening the pause menu suspends the playing
    //     track (TrackState bit 0, DecreaseMusicVolume) and closing it
    //     resumes the same track mid-song with no new InitTrack. The
    //     replacement must go silent while suspended and continue where
    //     it left off afterwards - not release to a tail that keeps
    //     playing under the pause screen and restart from the top on
    //     resume (the minor-item jingle repeating when pausing before
    //     it finishes).
    {
        stop(0);  // title loop from segment 11: silence everything first
        for (int i = 0; i < 40; ++i) frame();
        play(1, kPopup);
        const int total = audible_frames(60 * 10);
        CHECK(total > 10);
        stop(1);
        for (int i = 0; i < 40; ++i) frame();  // let the tail finish

        play(1, kPopup);
        const int played = frames_until_audio(60) + total / 3;
        for (int i = 0; i < played; ++i) frame();
        w8(kPlayerTrack[1] + 0x1E, 1);  // suspended, as on pause
        for (int i = 0; i < 20; ++i) CHECK(frame() == 0);
        w8(kPlayerTrack[1] + 0x1E, 0);  // resumed mid-song
        const int rest = audible_frames(60 * 10);
        std::printf("popup suspend: total=%d played=%d rest=%d\n", total, played, rest);
        CHECK(rest > 0 && rest <= total - played + 3);
        stop(1);
    }

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("mf_music_playback_test: all checks passed\n");
    return 0;
}
