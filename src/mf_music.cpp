// mf_music.cpp - launcher-facing custom music/SFX list and music.ini persistence.
//
// Playback lives in mf_music_playback.cpp so the launcher-only test targets do
// not need the OGG/MP3 decoders or guest-bus symbols.

#include "mf_music.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <SDL.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__)
#include <limits.h>
#include <unistd.h>
#endif

#include "recomp_launcher.h"

#include "mf_audio_decode.h"

namespace {


std::array<std::string, MF_MUSIC_TRACK_COUNT> g_paths;
std::array<int, MF_MUSIC_TRACK_COUNT> g_trim_volume{};
std::array<int, MF_MUSIC_TRACK_COUNT> g_loop_start_ms{};
std::array<int, MF_MUSIC_TRACK_COUNT> g_loop_end_ms{};
// Master switch (music.ini [Options] enabled). The list itself is never
// cleared by it: off only stops the overlay from using the replacements.
bool g_enabled = true;
bool g_loaded = false;

std::string exe_dir();

std::string ini_path() {
    std::error_code ec;
    const std::filesystem::path next_to_exe =
        std::filesystem::path(exe_dir()) / "music.ini";
    if (std::filesystem::exists(next_to_exe, ec))
        return next_to_exe.string();
    if (std::filesystem::exists("music.ini", ec))
        return "music.ini";
    return next_to_exe.string();
}

std::string trim(std::string s) {
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF)
        s.erase(0, 3);
    std::size_t begin = 0;
    while (begin < s.size() &&
           std::isspace(static_cast<unsigned char>(s[begin])))
        ++begin;
    std::size_t end = s.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(s[end - 1])))
        --end;
    s = s.substr(begin, end - begin);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                          (s.front() == '\'' && s.back() == '\''))) {
        s = s.substr(1, s.size() - 2);
    }
    return s;
}

void load_locked() {
    if (g_loaded) return;
    g_loaded = true;
    g_enabled = true;
    for (auto& path : g_paths) path.clear();
    g_trim_volume.fill(100);
    g_loop_start_ms.fill(0);
    g_loop_end_ms.fill(0);

    const std::string path = ini_path();
    std::FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return;
    char line[2048];
    bool in_music = false;
    bool in_trim = false;
    bool in_options = false;
    while (std::fgets(line, sizeof(line), f)) {
        std::string text = trim(line);
        if (text.empty() || text[0] == ';' || text[0] == '#') continue;
        if (text.front() == '[' && text.back() == ']') {
            in_music = text == "[Music]";
            in_trim = text == "[MusicTrim]";
            in_options = text == "[Options]";
            continue;
        }
        const std::size_t eq = text.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(text.substr(0, eq));
        const std::string value = trim(text.substr(eq + 1));
        if (in_options) {
            // enabled = 0 (or off/false/no) plays the cartridge's own audio
            // while keeping every replacement below.
            if (key == "enabled") {
                std::string v;
                for (char c : value)
                    v.push_back(static_cast<char>(
                        std::tolower(static_cast<unsigned char>(c))));
                g_enabled = !(v == "0" || v == "off" || v == "false" ||
                              v == "no" || v == "disabled");
            }
        } else if (in_music) {
            if (key.empty() ||
                !std::all_of(key.begin(), key.end(),
                             [](unsigned char c) { return std::isdigit(c) != 0; }))
                continue;
            const long index = std::strtol(key.c_str(), nullptr, 10);
            if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) continue;
            if (!value.empty()) g_paths[static_cast<std::size_t>(index)] = value;
        } else if (in_trim) {
            const std::size_t dot = key.find('.');
            if (dot == std::string::npos) continue;
            const std::string id_text = key.substr(0, dot);
            const std::string field = key.substr(dot + 1);
            if (id_text.empty() ||
                !std::all_of(id_text.begin(), id_text.end(),
                             [](unsigned char c) { return std::isdigit(c) != 0; }))
                continue;
            const long index = std::strtol(id_text.c_str(), nullptr, 10);
            if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) continue;
            const long number = std::strtol(value.c_str(), nullptr, 10);
            const auto slot = static_cast<std::size_t>(index);
            if (field == "volume")
                g_trim_volume[slot] = static_cast<int>(std::clamp(number, 0L, 200L));
            else if (field == "loop_start")
                g_loop_start_ms[slot] = static_cast<int>(std::max(number, 0L));
            else if (field == "loop_end")
                g_loop_end_ms[slot] = static_cast<int>(std::max(number, 0L));
        }
    }
    std::fclose(f);
}

void save_locked() {
    const std::string path = ini_path();
    // Write to a sibling temp file and rename over the target, so a crash
    // mid-save cannot leave a truncated music.ini behind.
    const std::string temp = path + ".tmp";
    std::FILE* f = std::fopen(temp.c_str(), "w");
    if (!f) return;
    std::fputs("; Metroid Fusion custom music and sound effect replacements.\n", f);
    std::fputs("; Keys are sound ids: 0-99 songs, 100-744 sound effects.\n", f);
    std::fputs("; OGG Vorbis (.ogg) is the recommended format.\n", f);
    std::fputs("[Options]\n", f);
    std::fputs("; enabled = 0 plays the cartridge's own audio and keeps the list.\n", f);
    std::fprintf(f, "enabled = %d\n", g_enabled ? 1 : 0);
    std::fputs("[Music]\n", f);
    for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i) {
        const std::string& path = g_paths[static_cast<std::size_t>(i)];
        if (path.empty()) continue;
        std::fprintf(f, "%d = %s\n", i, path.c_str());
    }
    bool any_trim = false;
    for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i) {
        const auto slot = static_cast<std::size_t>(i);
        if (g_trim_volume[slot] != 100 || g_loop_start_ms[slot] != 0 ||
            g_loop_end_ms[slot] != 0)
            any_trim = true;
    }
    if (any_trim) {
        std::fputs("[MusicTrim]\n", f);
        std::fputs("; Per-sound volume percent and loop range in milliseconds\n"
                   "; (loop_start/loop_end of 0 = whole file).\n", f);
        for (int i = 0; i < MF_MUSIC_TRACK_COUNT; ++i) {
            const auto slot = static_cast<std::size_t>(i);
            if (g_trim_volume[slot] != 100)
                std::fprintf(f, "%d.volume = %d\n", i, g_trim_volume[slot]);
            if (g_loop_start_ms[slot] != 0)
                std::fprintf(f, "%d.loop_start = %d\n", i, g_loop_start_ms[slot]);
            if (g_loop_end_ms[slot] != 0)
                std::fprintf(f, "%d.loop_end = %d\n", i, g_loop_end_ms[slot]);
        }
    }
    std::fclose(f);
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        // Some platforms refuse to rename over an existing file; fall back
        // to remove + rename, and finally to a direct write is unnecessary
        // because the temp copy still holds the only sane contents.
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(temp, path, ec);
        if (ec) std::filesystem::remove(temp, ec);
    }
}

SDL_AudioDeviceID g_preview_device = 0;
// Launcher effect sounds play on their own device, so the Music/SFX popup's
// "stop any preview" (which runs every frame while it is closed) leaves
// them alone.
SDL_AudioDeviceID g_effect_device = 0;
void close_effect_device() {
    if (g_effect_device && SDL_WasInit(SDL_INIT_AUDIO))
        SDL_CloseAudioDevice(g_effect_device);
    g_effect_device = 0;
}
int g_preview_track = -1;
// What the preview device is playing (the visualizer reads the playhead).
struct PreviewPcm {
    std::vector<int16_t> pcm;  // mono, at the device's rate
    int rate = 0;
    int latency = 0;           // frames in the device buffer, still to be heard
};
PreviewPcm g_preview_pcm;
std::string g_rom_hint;
std::atomic<int> g_preview_pending{-1};
std::atomic<int> g_preview_ready{-1};
std::atomic<bool> g_preview_cancel{false};
std::atomic<std::uintptr_t> g_preview_process{0};
std::thread g_preview_thread;

std::string read_first_line(const char* path) {
    std::FILE* f = std::fopen(path, "r");
    if (!f) return {};
    char line[1024] = {};
    if (!std::fgets(line, sizeof(line), f)) {
        std::fclose(f);
        return {};
    }
    std::fclose(f);
    std::string text = trim(line);
    return text;
}

std::string exe_dir() {
#if defined(_WIN32)
    char path[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameA(nullptr, path, sizeof(path));
    if (n > 0 && n < sizeof(path)) {
        std::error_code ec;
        const std::filesystem::path p(path);
        return p.has_parent_path() ? p.parent_path().string()
                                   : std::filesystem::current_path(ec).string();
    }
#elif defined(__linux__)
    char path[PATH_MAX] = {};
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n > 0) {
        path[n] = '\0';
        const std::filesystem::path p(path);
        if (p.has_parent_path()) return p.parent_path().string();
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec).string();
}

std::string preview_cache_path(int index) {
    char name[64];
    std::snprintf(name, sizeof(name), "track_%03d.wav", index);
    return (std::filesystem::path(exe_dir()) / "music_preview_cache" / name)
        .string();
}

bool load_audio_mono(const std::string& path, std::vector<int16_t>& mono,
                     int& rate) {
    std::string ext;
    const std::size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) ext = path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });

    if (ext == ".wav") {
        SDL_AudioSpec spec{};
        Uint8* data = nullptr;
        Uint32 bytes = 0;
        if (!SDL_LoadWAV(path.c_str(), &spec, &data, &bytes) || !data)
            return false;
        if (spec.format != AUDIO_S16SYS || spec.channels != 1) {
            SDL_FreeWAV(data);
            return false;
        }
        const std::size_t frames = bytes / sizeof(int16_t);
        mono.assign(reinterpret_cast<const int16_t*>(data),
                    reinterpret_cast<const int16_t*>(data) + frames);
        rate = spec.freq;
        SDL_FreeWAV(data);
        return !mono.empty() && rate > 0;
    }

    return mf_decode_audio_file(path, mono, rate);
}

std::vector<int16_t> resample_linear(const std::vector<int16_t>& input,
                                     int source_rate, int target_rate) {
    if (source_rate == target_rate || input.empty()) return input;
    const std::size_t frames = input.size();
    const std::size_t out_frames = static_cast<std::size_t>(
        std::llround(static_cast<double>(frames) * target_rate / source_rate));
    std::vector<int16_t> output(out_frames);
    const double step = static_cast<double>(source_rate) / target_rate;
    for (std::size_t i = 0; i < out_frames; ++i) {
        const double pos = static_cast<double>(i) * step;
        const std::size_t a = std::min<std::size_t>(
            static_cast<std::size_t>(pos), frames - 1);
        const std::size_t b = std::min<std::size_t>(a + 1, frames - 1);
        const double frac = pos - static_cast<double>(a);
        const double mixed = input[a] + (input[b] - input[a]) * frac;
        output[i] = static_cast<int16_t>(std::clamp(
            static_cast<int>(std::llround(mixed)), -32768, 32767));
    }
    return output;
}

bool play_audio_mono(const std::vector<int16_t>& mono, int rate, int index) {
    if (mono.empty() || rate <= 0) return false;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        std::fprintf(stderr, "[mf_music] SDL audio unavailable: %s\n",
                     SDL_GetError());
        std::fflush(stderr);
        return false;
    }

    SDL_AudioSpec want{};
    SDL_AudioSpec got{};
    want.freq = rate;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = nullptr;
    want.userdata = nullptr;
    SDL_AudioDeviceID device =
        SDL_OpenAudioDevice(nullptr, 0, &want, &got,
                            SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!device) {
        std::fprintf(stderr, "[mf_music] preview device open failed: %s\n",
                     SDL_GetError());
        std::fflush(stderr);
        return false;
    }
    if (got.format != AUDIO_S16SYS || got.channels != 1) {
        SDL_CloseAudioDevice(device);
        return false;
    }

    std::vector<int16_t> pcm =
        resample_linear(mono, rate, static_cast<int>(got.freq));
    if (pcm.empty()) {
        SDL_CloseAudioDevice(device);
        return false;
    }
    SDL_QueueAudio(device, pcm.data(),
                   static_cast<Uint32>(pcm.size() * sizeof(int16_t)));
    SDL_PauseAudioDevice(device, 0);
    g_preview_device = device;
    g_preview_track = index;
    g_preview_pcm.pcm = std::move(pcm);
    g_preview_pcm.rate = static_cast<int>(got.freq);
    g_preview_pcm.latency = static_cast<int>(got.samples);
    return true;
}

bool play_audio_file(const std::string& path, int index, float gain = 1.0f) {
    std::vector<int16_t> mono;
    int rate = 0;
    if (!load_audio_mono(path, mono, rate)) return false;
    if (gain != 1.0f) {
        for (auto& sample : mono)
            sample = static_cast<int16_t>(std::clamp(
                std::lround(sample * gain), -32768L, 32767L));
    }
    return play_audio_mono(mono, rate, index);
}

void stop_preview_impl();

// ---- What the selected ROM actually has in each sound slot ----------------
// The catalog names describe the retail game. Randomizers and hacks repoint
// some slots at their own songs (the Randovania patcher replaces the credits
// song and fills two empty music slots, for example), so the list marks the
// replaced slots and lists sounds in retail-empty slots as extras. Previews
// render from the selected ROM, so the preview cache is tied to it as well.
enum RomSoundState : unsigned char { kRomSoundRetail, kRomSoundChanged, kRomSoundAdded };

struct RomSounds {
    std::string path;        // ROM the scan below describes
    std::uint64_t key = 0;   // content hash of that ROM, 0 = unreadable
    std::array<unsigned char, MF_SOUND_COUNT> state{};
    std::array<std::string, MF_SOUND_COUNT> names;
};
RomSounds g_rom_sounds;
bool g_rom_sounds_scanned = false;
// The hint the last scan ran with. The list asks for names/categories for
// every row on every frame; without this each ask rebuilt the effective ROM
// path (and read rom.cfg from disk whenever no hint was set yet).
std::string g_scan_hint;

std::string current_rom_path() {
    return g_rom_hint.empty() ? read_first_line("rom.cfg") : g_rom_hint;
}

std::uint64_t fnv1a(const std::vector<unsigned char>& bytes) {
    std::uint64_t h = 1469598103934665603ull;
    for (unsigned char b : bytes) h = (h ^ b) * 1099511628211ull;
    return h;
}

// Drops cached previews rendered from a different ROM.
void sync_preview_cache(std::uint64_t key) {
    if (!key) return;
    const std::filesystem::path dir =
        std::filesystem::path(exe_dir()) / "music_preview_cache";
    const std::filesystem::path stamp = dir / "rom.key";
    char want[32];
    std::snprintf(want, sizeof(want), "%016llx",
                  static_cast<unsigned long long>(key));
    if (read_first_line(stamp.string().c_str()) == want) return;
    stop_preview_impl();
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("track_", 0) == 0 && e.path().extension() == ".wav")
            std::filesystem::remove(e.path(), ec);
    }
    std::filesystem::create_directories(dir, ec);
    if (std::FILE* f = std::fopen(stamp.string().c_str(), "w")) {
        std::fprintf(f, "%s\n", want);
        std::fclose(f);
    }
}

void scan_rom_sounds() {
    if (g_rom_sounds_scanned &&
        (g_rom_hint == g_scan_hint ||
         (!g_rom_hint.empty() && g_rom_hint == g_rom_sounds.path)))
        return;
    const std::string path = current_rom_path();
    g_scan_hint = g_rom_hint;
    if (g_rom_sounds_scanned && g_rom_sounds.path == path) return;
    g_rom_sounds_scanned = true;
    g_rom_sounds = RomSounds{};
    g_rom_sounds.path = path;
    if (path.empty()) return;
    std::vector<unsigned char> rom;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        unsigned char buf[1 << 16];
        std::size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 &&
               rom.size() <= (32u << 20))
            rom.insert(rom.end(), buf, buf + n);
        std::fclose(f);
    }
    const std::size_t table_end = MF_SOUND_TABLE_OFFSET + MF_SOUND_COUNT * 8u;
    if (rom.size() < table_end || rom.size() > (32u << 20)) return;
    g_rom_sounds.key = fnv1a(rom);
    sync_preview_cache(g_rom_sounds.key);
    if (std::memcmp(&rom[0xAC], "AMTE", 4) != 0) return;  // USA table layout only
    const unsigned int null_header = mf_sound_retail_null_header();
    for (int id = 0; id < MF_SOUND_COUNT; ++id) {
        const unsigned char* e = &rom[MF_SOUND_TABLE_OFFSET + id * 8u];
        const unsigned int header = e[0] | (e[1] << 8) | (e[2] << 16) |
                                    (static_cast<unsigned int>(e[3]) << 24);
        const unsigned int retail = mf_sound_retail_header(id);
        const MfSoundEntry* entry = mf_sound_entry(id);
        if (header == retail || header == null_header || !entry) continue;
        const bool sfx = id >= MF_SOUND_FIRST_SFX;
        if (entry->category >= 0) {
            g_rom_sounds.state[id] = kRomSoundChanged;
            g_rom_sounds.names[id] =
                std::string(entry->name) + " (replaced by your ROM)";
        } else if (retail == null_header) {
            g_rom_sounds.state[id] = kRomSoundAdded;
            g_rom_sounds.names[id] =
                (sfx ? "Extra Sound #" : "Extra Song #") + std::to_string(id);
        }
    }
}

// `warm` renders into the cache only (an effect prepared ahead of time):
// it never queues the result for playback.
void render_original_preview(int index, std::string output, std::string rom,
                             bool warm = false) {
    std::filesystem::create_directories(
        std::filesystem::path(output).parent_path());
    std::string exe_path;
#if defined(_WIN32)
    char exe[MAX_PATH * 4] = {};
    GetModuleFileNameA(nullptr, exe, sizeof(exe));
    exe_path = exe;
#else
    std::error_code ec;
    exe_path = (std::filesystem::current_path(ec) / "MetroidFusionRecomp").string();
#endif
    std::string cmd = "\"";
    cmd += exe_path;
    cmd += "\" --preview-music ";
    cmd += std::to_string(index);
    cmd += " --preview-out \"";
    cmd += output;
    // Songs render 10 s; sound effects stop early once the effect ends.
    cmd += index >= MF_SOUND_FIRST_SFX ? "\" --preview-seconds 6 --no-window"
                                       : "\" --preview-seconds 10 --no-window";
    if (!rom.empty()) {
        cmd += " --rom \"";
        cmd += rom;
        cmd += "\"";
    }
    const std::string bios = read_first_line("bios.cfg");
    if (!bios.empty()) {
        cmd += " --bios \"";
        cmd += bios;
        cmd += "\"";
    }

    bool ok = false;
#if defined(_WIN32)
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back('\0');
    const std::string dir = exe_dir();
    if (CreateProcessA(exe_path.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        g_preview_process.store(reinterpret_cast<std::uintptr_t>(pi.hProcess));
        if (g_preview_cancel.load()) TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        g_preview_process.store(0);
        ok = code == 0;
    }
#else
    ok = std::system(cmd.c_str()) == 0;
#endif
    if (warm) {
        if (!ok) {
            std::error_code ec;
            std::filesystem::remove(output, ec);
        }
    } else if (!g_preview_cancel.load() && ok &&
        std::filesystem::exists(output)) {
        g_preview_ready.store(index);
    } else {
        g_preview_pending.store(-1);
    }
    g_preview_cancel.store(false);
}

void stop_preview_impl() {
    g_preview_cancel.store(true);
    const std::uintptr_t process = g_preview_process.exchange(0);
#if defined(_WIN32)
    if (process)
        TerminateProcess(reinterpret_cast<HANDLE>(process), 1);
#endif
    if (g_preview_thread.joinable()) g_preview_thread.join();
    g_preview_pending.store(-1);
    g_preview_ready.store(-1);
    g_preview_cancel.store(false);
    if (g_preview_device) {
        if (SDL_WasInit(SDL_INIT_AUDIO)) {
            SDL_ClearQueuedAudio(g_preview_device);
            SDL_CloseAudioDevice(g_preview_device);
        }
        g_preview_device = 0;
    }
    g_preview_track = -1;
    g_preview_pcm = PreviewPcm{};
}

// ---- Visualizer ------------------------------------------------------------------
// The spectrum of what the preview device is playing right now: the samples at
// the playhead (queued minus still waiting, minus the device's own buffer),
// Hann-windowed through a 4096-point FFT, summed into log-spaced bands from
// 40 Hz up and scaled from -60 dBFS (0) to 0 dBFS (1).
constexpr int kFftSize = 4096;

void fft_in_place(std::vector<double>& re, std::vector<double>& im) {
    const std::size_t n = re.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double angle = -2.0 * 3.14159265358979323846 / static_cast<double>(len);
        const double wr = std::cos(angle), wi = std::sin(angle);
        for (std::size_t i = 0; i < n; i += len) {
            double cr = 1.0, ci = 0.0;
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::size_t a = i + k, b = a + len / 2;
                const double tr = re[b] * cr - im[b] * ci;
                const double ti = re[b] * ci + im[b] * cr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
                const double next = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = next;
            }
        }
    }
}

int preview_levels_impl(void*, float* out, int count) {
    if (!out || count <= 0) return 0;
    for (int b = 0; b < count; ++b) out[b] = 0.0f;
    const PreviewPcm& p = g_preview_pcm;
    if (!g_preview_device || g_preview_track < 0 || p.pcm.empty() || p.rate <= 0) return 0;
    const long long total = static_cast<long long>(p.pcm.size());
    const long long waiting =
        static_cast<long long>(SDL_GetQueuedAudioSize(g_preview_device) / sizeof(int16_t));
    const long long head = total - waiting - p.latency;
    if (head <= 0) return count;  // still in the device buffer: silence so far
    // Reused buffers and a precomputed Hann window: this runs every frame
    // the meter is visible, so it must not allocate or re-cosine per call.
    static thread_local std::vector<double> re, im;
    re.assign(kFftSize, 0.0);
    im.assign(kFftSize, 0.0);
    static const std::array<double, kFftSize> hann = [] {
        std::array<double, kFftSize> window{};
        for (int i = 0; i < kFftSize; ++i)
            window[static_cast<std::size_t>(i)] =
                0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * i / (kFftSize - 1));
        return window;
    }();
    for (int i = 0; i < kFftSize; ++i) {
        const long long at = head - kFftSize + i;
        const double s = at >= 0 && at < total ? p.pcm[static_cast<std::size_t>(at)] / 32768.0 : 0.0;
        re[static_cast<std::size_t>(i)] = s * hann[static_cast<std::size_t>(i)];
    }
    fft_in_place(re, im);
    // A full-scale sine peaks at kFftSize / 4 through the Hann window.
    const double full = kFftSize / 4.0;
    const double nyquist = p.rate / 2.0;
    const double lo = 40.0, hi = std::min(16000.0, nyquist);
    const double bin_hz = static_cast<double>(p.rate) / kFftSize;
    for (int b = 0; b < count; ++b) {
        const double f0 = lo * std::pow(hi / lo, static_cast<double>(b) / count);
        const double f1 = lo * std::pow(hi / lo, static_cast<double>(b + 1) / count);
        int k0 = static_cast<int>(std::floor(f0 / bin_hz));
        int k1 = static_cast<int>(std::ceil(f1 / bin_hz));
        k0 = std::clamp(k0, 1, kFftSize / 2 - 1);
        k1 = std::clamp(k1, k0 + 1, kFftSize / 2);
        double power = 0.0;
        for (int k = k0; k < k1; ++k) {
            const double mag = std::hypot(re[static_cast<std::size_t>(k)], im[static_cast<std::size_t>(k)]) / full;
            power += mag * mag;
        }
        const double db = 10.0 * std::log10(std::max(power, 1e-12));
        out[b] = static_cast<float>(std::clamp((db + 60.0) / 60.0, 0.0, 1.0));
    }
    return count;
}

int previewing_impl() {
    // (polled every frame) close a finished effect sound's device
    if (g_effect_device && SDL_GetQueuedAudioSize(g_effect_device) == 0)
        close_effect_device();
    const int pending = g_preview_pending.load();
    if (pending >= 0) {
        const int ready = g_preview_ready.load();
        if (ready >= 0) {
            g_preview_ready.store(-1);
            g_preview_pending.store(-1);
            if (g_preview_thread.joinable()) g_preview_thread.join();
            if (play_audio_file(preview_cache_path(ready), ready)) return ready;
            return -1;
        }
        return pending;
    }
    if (g_preview_track < 0 || !g_preview_device) return -1;
    if (SDL_GetQueuedAudioSize(g_preview_device) == 0) {
        stop_preview_impl();
        return -1;
    }
    return g_preview_track;
}

// Joins the preview thread at exit: a joinable std::thread left behind
// would abort the process.
void ensure_exit_hook() {
    static bool exit_hook_registered = false;
    if (!exit_hook_registered) {
        exit_hook_registered = true;
        std::atexit([] { stop_preview_impl(); close_effect_device(); });
    }
}

int preview_track_impl(void*, int index) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return 0;
    ensure_exit_hook();
    load_locked();
    stop_preview_impl();

    const std::string path = g_paths[static_cast<std::size_t>(index)];
    if (!path.empty()) {
        // Audition the replacement as it will play in game, trim included.
        const float gain =
            static_cast<float>(g_trim_volume[static_cast<std::size_t>(index)]) / 100.0f;
        return play_audio_file(path, index, gain) ? 1 : 0;
    }

    const std::string cached = preview_cache_path(index);
    if (std::filesystem::exists(cached)) {
        if (play_audio_file(cached, index)) return 1;
        std::error_code ec;
        std::filesystem::remove(cached, ec);
    }

    if (g_preview_thread.joinable()) g_preview_thread.join();
    g_preview_pending.store(index);
    g_preview_ready.store(-1);
    g_preview_cancel.store(false);
    g_preview_track = index;
    std::string rom = g_rom_hint;
    if (rom.empty()) rom = read_first_line("rom.cfg");
    g_preview_thread = std::thread(render_original_preview, index, cached, rom, false);
    return 1;
}

void set_rom_path_impl(void*, const char* path) {
    g_rom_hint = path ? path : "";
    scan_rom_sounds();
}

// Launcher effect sound: the original from the ROM, rendered once into the
// preview cache (prepare) and then played straight from it (play).
std::atomic<bool> g_effect_rendering{false};

int prepare_effect_impl(void*, int index) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return 0;
    const std::string cached = preview_cache_path(index);
    if (std::filesystem::exists(cached)) return 1;
    // Busy with a preview or an earlier prepare: leave it be.
    if (g_effect_rendering.load() || g_preview_pending.load() >= 0) return 0;
    if (g_preview_thread.joinable()) g_preview_thread.join();
    std::string rom = g_rom_hint;
    if (rom.empty()) rom = read_first_line("rom.cfg");
    if (rom.empty()) return 0;
    ensure_exit_hook();
    g_effect_rendering.store(true);
    g_preview_cancel.store(false);
    g_preview_thread = std::thread([index, cached, rom] {
        render_original_preview(index, cached, rom, true);
        g_effect_rendering.store(false);
    });
    return 0;
}

int play_effect_impl(void*, int index) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return 0;
    if (g_effect_rendering.load()) return 0;   // not rendered yet: stay silent
    const std::string cached = preview_cache_path(index);
    if (!std::filesystem::exists(cached)) return 0;
    // play_audio_file opens the preview device; hand it over to the effect
    // slot, leaving any music preview state as it was.
    const SDL_AudioDeviceID prev_device = g_preview_device;
    const int prev_track = g_preview_track;
    PreviewPcm prev_pcm = std::move(g_preview_pcm);
    close_effect_device();
    g_preview_device = 0;
    const bool ok = play_audio_file(cached, index);
    if (ok) g_effect_device = g_preview_device;
    g_preview_device = prev_device;
    g_preview_track = prev_track;
    g_preview_pcm = std::move(prev_pcm);
    if (ok) {
        ensure_exit_hook();
        return 1;
    }
    std::error_code ec;
    std::filesystem::remove(cached, ec);
    return 0;
}

void stop_preview_cb(void*) { stop_preview_impl(); }
int previewing_cb(void*) { return previewing_impl(); }

// Two categories after the catalog's own hold the sounds the ROM added in
// retail-empty slots: songs, then sound effects.
int extra_category(bool sfx) { return mf_sound_category_count() + (sfx ? 1 : 0); }

const char* provider_name(void*, int index) {
    const MfSoundEntry* entry = mf_sound_entry(index);
    if (!entry) return nullptr;
    scan_rom_sounds();
    if (g_rom_sounds.state[static_cast<std::size_t>(index)] != kRomSoundRetail)
        return g_rom_sounds.names[static_cast<std::size_t>(index)].c_str();
    return entry->name;
}

const char* provider_category_name(void*, int category) {
    if (category == extra_category(false) || category == extra_category(true))
        return "Added by Your ROM";
    const MfSoundCategory* c = mf_sound_category(category);
    return c ? c->name : nullptr;
}

int provider_category_is_sfx(void*, int category) {
    if (category == extra_category(true)) return 1;
    if (category == extra_category(false)) return 0;
    const MfSoundCategory* c = mf_sound_category(category);
    return c ? c->is_sfx : 0;
}

int provider_track_category(void*, int index) {
    const MfSoundEntry* entry = mf_sound_entry(index);
    if (!entry) return -1;
    scan_rom_sounds();
    if (g_rom_sounds.state[static_cast<std::size_t>(index)] == kRomSoundAdded)
        return extra_category(index >= MF_SOUND_FIRST_SFX);
    return entry->category;
}

const char* provider_path(void*, int index) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return nullptr;
    load_locked();
    return g_paths[static_cast<std::size_t>(index)].c_str();
}

void provider_set(void*, int index, const char* path) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return;
    load_locked();
    std::string value = path ? trim(path) : std::string();
    if (g_paths[static_cast<std::size_t>(index)] == value) return;
    if (g_preview_track == index) stop_preview_impl();
    g_paths[static_cast<std::size_t>(index)] = value;
    save_locked();
}

int trim_get_cb(void*, int index, int* volume, int* loop_start_ms,
                int* loop_end_ms) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return 0;
    load_locked();
    const auto slot = static_cast<std::size_t>(index);
    if (volume) *volume = g_trim_volume[slot];
    if (loop_start_ms) *loop_start_ms = g_loop_start_ms[slot];
    if (loop_end_ms) *loop_end_ms = g_loop_end_ms[slot];
    return 1;
}

void trim_set_cb(void*, int index, int volume, int loop_start_ms,
                 int loop_end_ms) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return;
    load_locked();
    const auto slot = static_cast<std::size_t>(index);
    volume = std::clamp(volume, 0, 200);
    loop_start_ms = std::max(loop_start_ms, 0);
    loop_end_ms = std::max(loop_end_ms, 0);
    if (g_trim_volume[slot] == volume && g_loop_start_ms[slot] == loop_start_ms &&
        g_loop_end_ms[slot] == loop_end_ms)
        return;
    if (g_preview_track == index) stop_preview_impl();
    g_trim_volume[slot] = volume;
    g_loop_start_ms[slot] = loop_start_ms;
    g_loop_end_ms[slot] = loop_end_ms;
    save_locked();
}

}  // namespace

extern "C" const void* mf_music_launcher_provider(void) {
    mf_music_reload();
    static const RecompLauncherCMusic provider = {
        nullptr,
        MF_MUSIC_TRACK_COUNT,
        provider_name,
        provider_path,
        provider_set,
        preview_track_impl,
        stop_preview_cb,
        previewing_cb,
        set_rom_path_impl,
        mf_sound_category_count() + 2,   // + the "Added by Your ROM" pair
        provider_category_name,
        provider_category_is_sfx,
        provider_track_category,
        208,                    // Normal Missile Explode (Zack's exit)
        prepare_effect_impl,
        play_effect_impl,
        preview_levels_impl,
        trim_get_cb,
        trim_set_cb,
    };
    return &provider;
}

extern "C" void mf_music_reload(void) {
    g_loaded = false;
    load_locked();
}

extern "C" int mf_music_track_count(void) {
    load_locked();
    return MF_MUSIC_TRACK_COUNT;
}

extern "C" const char* mf_music_track_name(int index) {
    return provider_name(nullptr, index);
}

extern "C" const char* mf_music_track_path(int index) {
    if (index < 0 || index >= MF_MUSIC_TRACK_COUNT) return nullptr;
    load_locked();
    return g_paths[static_cast<std::size_t>(index)].c_str();
}

extern "C" void mf_music_set_track_path(int index, const char* path) {
    provider_set(nullptr, index, path);
}

extern "C" int mf_music_replacements_enabled(void) {
    load_locked();
    return g_enabled ? 1 : 0;
}

extern "C" void mf_music_set_replacements_enabled(int enabled) {
    load_locked();
    const bool next = enabled != 0;
    if (g_enabled == next) return;
    g_enabled = next;
    save_locked();
}

extern "C" void mf_music_track_trim(int index, int* volume, int* loop_start_ms,
                                    int* loop_end_ms) {
    trim_get_cb(nullptr, index, volume, loop_start_ms, loop_end_ms);
}

extern "C" void mf_music_set_track_trim(int index, int volume, int loop_start_ms,
                                        int loop_end_ms) {
    trim_set_cb(nullptr, index, volume, loop_start_ms, loop_end_ms);
}
