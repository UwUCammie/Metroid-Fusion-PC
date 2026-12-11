// mf_replay.h - run replay recording: Samus's path through the map.
//
// While playing (solo), the recorder samples Samus's sector, room and
// continuous minimap position a few times a second, records minimap tile
// changes (so the explored map fills in over time) and equipment changes
// (item pickups). The trace can be exported as a self-contained HTML page
// (replays/*.html) that animates the route sector by sector until the
// game is beaten (auto-exported when the ending mode starts) or on
// demand from the Audio menu.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct MfReplaySample {
    float t = 0.0f;        // seconds of in-game time
    std::uint8_t area = 0; // sector index 0..6
    std::uint8_t room = 0; // room index within the sector
    float mx = 0.0f;       // minimap tile coordinates (continuous)
    float my = 0.0f;
    bool brk = false;      // discontinuity before this sample (death
                           // respawn, teleport, savestate/file load,
                           // resumed session): no trail segment into it
};

// One minimap tile change, so the replay viewer can rebuild each
// sector's map exactly as the player saw it at any moment.
struct MfReplayMapEvent {
    float t = 0.0f;
    std::uint8_t area = 0;
    std::uint16_t index = 0;  // y * 32 + x in the 32x32 minimap
    std::uint16_t value = 0;  // new tile value
};

// One collected item (major upgrade, tank, security level, metroid),
// detected by diffing the equipment state between samples.
struct MfReplayItemEvent {
    float t = 0.0f;
    std::uint8_t area = 0;
    float mx = 0.0f;
    float my = 0.0f;
    std::string name;
};

struct MfReplayData {
    std::vector<MfReplaySample> samples;
    std::vector<MfReplayMapEvent> map_events;
    std::vector<MfReplayItemEvent> item_events;
    bool beaten = false;
};

// Called once at solo boot with the config.ini path (record_replay
// toggle) and the ROM (for the MARS permanent-upgrade layout check).
void mf_replay_init(const char* config_path, const std::uint8_t* rom,
                    std::size_t rom_size);

// Per-frame host tick (chained after the item tracker in the game).
void mf_replay_tick();

const MfReplayData& mf_replay_data();
void mf_replay_reset();
bool mf_replay_enabled();

// Exports the replay up to the current point (also automatic on quit,
// on leaving gameplay, at the ending, and on clean exit). Repeated
// calls with no new samples are a no-op. False when nothing is recorded.
bool mf_replay_export_now();

// In-game menu (Audio section): Now-playing-style rows for the recorder.
const void* mf_replay_menu_items(std::size_t* count);
int mf_replay_ui_get(const char* key, int* value_out);
int mf_replay_ui_set(const char* key, int value);
int mf_replay_ui_enabled(const char* key);
int mf_replay_ui_action(const char* key);

// Writes a self-contained animated replay page. False when there is
// nothing to show or the file cannot be written.
bool mf_replay_write_html(const char* path, const MfReplayData& data);

// Checkpoint persistence (replays/current.mfrec): the trace is appended
// periodically while playing and reloaded at boot, so quitting and
// returning resumes the same replay instead of starting over.
bool mf_replay_write_checkpoint(const char* path, const MfReplayData& data);
bool mf_replay_read_checkpoint(const char* path, MfReplayData& out);
