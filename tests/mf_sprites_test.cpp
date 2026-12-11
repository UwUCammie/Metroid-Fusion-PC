#include "mf_music.h"
#include "mf_options.h"
#include "mf_replay.h"
#include "mf_skin_pack.h"
#include "mf_sprites.h"
#include "recomp_launcher.h"

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// MfSkinPack::load clears the in-game skin cache (src/mf_skin.cpp), which
// this launcher-only test does not link.
void mf_skin_invalidate_cache() {}

// The replay recorder reads guest RAM through the bus; with the stubs at
// zero the game mode is never "in game", so a tick records nothing.
extern "C" uint8_t bus_read_u8(uint32_t) { return 0; }
extern "C" uint16_t bus_read_u16(uint32_t) { return 0; }

namespace {

std::string read_text(const std::filesystem::path& path) {
    std::ifstream f(path);
    return std::string(std::istreambuf_iterator<char>(f),
                       std::istreambuf_iterator<char>());
}

int build_from_folder(const RecompLauncherCSprites* p,
                      const std::filesystem::path& dir,
                      const std::filesystem::path& pack, const char* rom,
                      const char* label, std::uintmax_t min_size) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    char msg[512] = {};
    const int made =
        rom ? p->make_rom_template(p->ctx, rom, dir.string().c_str(), msg,
                                   sizeof(msg))
            : p->make_template(p->ctx, dir.string().c_str(), msg, sizeof(msg));
    std::printf("%s template=%d\n", label, made);
    std::printf("%s template: %s\n", label, msg);
    if (!made) return 1;

    const auto bmp = (dir / "samus.bmp").string();
    const auto pal = (dir / "palettes.txt").string();
    const int built = p->build_from_sheet(p->ctx, bmp.c_str(), pal.c_str(), msg,
                                          sizeof(msg));
    std::printf("%s build=%d\n", label, built);
    std::printf("%s build: %s\n", label, msg);
    if (!built) return 1;

    const auto pack_file = pack;
    const auto size = std::filesystem::file_size(pack_file, ec);
    std::printf("%s pack_bytes=%llu\n", label,
                static_cast<unsigned long long>(ec ? 0 : size));
    if (ec || size < min_size) return 1;

    const std::string palette_text = read_text(dir / "palettes.txt");
    for (const char* row : {"28dd7c", "28dd9c", "28ddbc", "28dddc"}) {
        const std::string active = std::string("\n") + row + " ";
        if (palette_text.find(active) == std::string::npos) {
            std::printf("%s missing active palette row %s\n", label, row);
            return 1;
        }
    }
    if (!std::getenv("MF_TEST_KEEP"))
        std::filesystem::remove(pack, ec);
    return 0;
}


// MF_TEST_FULL_PACK: a full-body (MFS3/MFS4) pack. Saving suit colours must
// keep its sprites and frame bindings byte for byte, and with MF_TEST_ROM the
// preview poses must come back at the pack's scale.
int check_full_pack(const RecompLauncherCSprites* p,
                    const std::filesystem::path& pack, const char* source,
                    const char* rom) {
    std::error_code ec;
    if (!p->install_pack(p->ctx, source)) {
        std::printf("full: install failed\n");
        return 1;
    }
    auto read_bin = [](const std::filesystem::path& path) {
        std::ifstream f(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f),
                           std::istreambuf_iterator<char>());
    };
    const std::string before = read_bin(pack);
    const unsigned scale = static_cast<unsigned char>(before[4]);
    std::uint16_t banks[4 * 16] = {};
    for (int b = 0; b < 4 && b < p->palette_count; ++b)
        if (!p->palette_get(p->ctx, b, banks + b * 16)) return 1;
    banks[1] = 0x001f;                       // Fusion colour 1 -> red
    char msg[256] = {};
    if (!p->palette_save(p->ctx, banks, msg, sizeof(msg))) {
        std::printf("full: save failed: %s\n", msg);
        return 1;
    }
    const std::string after = read_bin(pack);
    std::uint16_t check[16] = {};
    p->palette_get(p->ctx, 0, check);
    // Header, sprites and bindings come first and must be unchanged.
    const std::size_t head = before.size() < 4096 ? before.size() : 4096;
    const bool kept = after.size() >= head && after.compare(0, head, before, 0, head) == 0;
    std::printf("full: magic=%.4s kept=%d colour1=%04x\n", after.c_str(), kept ? 1 : 0, check[1]);
    if (!kept || check[1] != 0x001f || after.compare(0, 4, before, 0, 4) != 0) return 1;
    if (rom && rom[0] && p->pose_pixels_scaled) {
        static unsigned char px[384 * 384];
        for (int i = 0; i < p->pose_count; ++i) {
            int w = 0, h = 0, k = 0;
            const int ok = p->pose_pixels_scaled(p->ctx, rom, i, px, sizeof(px), &w, &h, &k);
            std::printf("full: pose %d ok=%d %dx%d scale=%d\n", i, ok, w, h, k);
            if (!ok || (i < 2 && static_cast<unsigned>(k) != scale)) return 1;
        }
    }
    std::filesystem::remove(pack, ec);
    return 0;
}

// The SA-X enemy target edits sax.mfs. With the cartridge Samus look on (and
// no pack) it is drawn as the cartridge Samus in SA-X colours; saving colours
// writes a colours-only sax.mfs, and installing needs full-body art
// (colour/tile packs are refused). With the look off there is no suit bank to
// edit until a full-body pack is installed.
int check_sax_target(const RecompLauncherCSprites* p, const std::filesystem::path& dir,
                     const char* full, const char* rom) {
    if (p->target_count < 2 || !p->set_target || !p->target_name) return 1;
    std::error_code ec;
    const auto sax = dir / "sax.mfs";
    std::filesystem::remove(sax, ec);
    p->set_target(p->ctx, 1);
    char msg[256] = {};
    // Look off (the default): the vanilla SA-X sprite has no suit bank.
    if (p->look_set) p->look_set(p->ctx, 0);
    const int st_off = p->status(p->ctx, msg, sizeof(msg));
    std::printf("sax: look off status=%d (%s) banks=%d\n", st_off, msg,
                p->palette_count);
    int failed = st_off != 0 || p->palette_count != 0;
    // Look on: the SA-X suit bank appears for editing.
    if (p->look_set) p->look_set(p->ctx, 1);
    const int st = p->status(p->ctx, msg, sizeof(msg));
    const char* bank_name = p->palette_name(p->ctx, 0);
    std::printf("sax: target=%s status=%d (%s) banks=%d bank0=%s\n", p->target_name(p->ctx, 1), st,
                msg, p->palette_count, bank_name ? bank_name : "-");
    failed |= st != 0 || p->palette_count != 1 || !bank_name || std::strcmp(bank_name, "SA-X") != 0;
    std::uint16_t bank[16] = {}, orig[16] = {};
    p->palette_get(p->ctx, 0, orig);
    std::memcpy(bank, orig, sizeof(bank));
    bank[1] ^= 0x1f;
    const int colours_saved = p->palette_save(p->ctx, bank, msg, sizeof(msg));
    const int colours_status = p->status(p->ctx, msg, sizeof(msg));
    std::printf("sax: colours-only save=%d status=%d (%s)\n", colours_saved, colours_status, msg);
    if (!colours_saved || colours_status != 1 || !std::filesystem::exists(sax, ec)) failed = 1;
    // Back to the cartridge colours: nothing is left to save, so sax.mfs goes.
    if (!p->palette_save(p->ctx, orig, msg, sizeof(msg)) || std::filesystem::exists(sax, ec)) {
        std::printf("sax: cartridge colours kept a sax.mfs\n");
        failed = 1;
    }
    static unsigned char px[384 * 384];
    if (rom && rom[0]) {
        for (int i = 0; i < p->pose_count; ++i) {
            int w = 0, h = 0, k = 0;
            const int ok = p->pose_pixels_scaled(p->ctx, rom, i, px, sizeof(px), &w, &h, &k);
            std::printf("sax: cartridge pose %d ok=%d %dx%d scale=%d\n", i, ok, w, h, k);
            if (!ok || k != 1 || w < 8 || h < 8) failed = 1;
        }
    }
    // A colours-only pack has nothing to draw over the SA-X.
    const auto tiles_only = dir / "mf_sprite_test_colours.mfs";
    {
        std::ofstream f(tiles_only, std::ios::binary);
        const unsigned char rec[4] = {0x7c, 0xdd, 0x28, 0x80};
        f.write("MFS1", 4);
        f.write(reinterpret_cast<const char*>(rec), 4);
        f.write(std::string(32, '\0').data(), 32);
    }
    if (p->install_pack(p->ctx, tiles_only.string().c_str())) {
        std::printf("sax: accepted a colours-only pack\n");
        failed = 1;
    }
    std::filesystem::remove(tiles_only, ec);
    if (full && full[0]) {
        if (!p->install_pack(p->ctx, full)) {
            std::printf("sax: full pack install failed\n");
            failed = 1;
        } else {
            std::printf("sax: installed status=%d\n", p->status(p->ctx, msg, sizeof(msg)));
            p->palette_get(p->ctx, 0, bank);
            bank[1] = 0x001f;
            const int saved = p->palette_save(p->ctx, bank, msg, sizeof(msg));
            std::uint16_t check[16] = {};
            p->palette_get(p->ctx, 0, check);
            std::printf("sax: save=%d colour1=%04x (%s)\n", saved, check[1], msg);
            if (!saved || check[1] != 0x001f) failed = 1;
            if (rom && rom[0]) {
                // A native SA-X pack renders at its own scale; a Samus pack
                // installed here resolves through the cartridge Samus frame
                // at 1x unless its frames hide the arm cannon, so only
                // require a rendered pose, not the pack's scale.
                for (int i = 0; i < p->pose_count; ++i) {
                    int w = 0, h = 0, k = 0;
                    const int ok = p->pose_pixels_scaled(p->ctx, rom, i, px, sizeof(px), &w, &h, &k);
                    std::printf("sax: pack pose %d ok=%d %dx%d scale=%d\n", i, ok, w, h, k);
                    if (!ok || k < 1 || w < 8 || h < 8) failed = 1;
                }
            }
        }
        p->clear_pack(p->ctx);
    }
    if (p->look_set) p->look_set(p->ctx, 0);
    p->set_target(p->ctx, 0);
    if (p->palette_count != 4) failed = 1;
    std::filesystem::remove(sax, ec);
    std::filesystem::remove(dir / "sax.mfs.bak", ec);
    return failed;
}

}  // namespace

int main(int argc, char** argv) {
    const auto* p =
        static_cast<const RecompLauncherCSprites*>(mf_sprites_launcher_provider());
    if (!p || !p->status || !p->make_template || !p->build_from_sheet ||
        !p->make_rom_template)
        return 2;

    std::error_code ec;
    const auto exe =
        std::filesystem::absolute(argc > 0 ? argv[0] : "mf_sprites_test.exe",
                                  ec);
    const auto pack = exe.parent_path() / "samus.mfs";
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "mf_sprite_test";
    const std::filesystem::path rom_dir =
        std::filesystem::temp_directory_path() / "mf_sprite_test_rom";
    std::filesystem::remove(pack, ec);
    char msg[512] = {};
    std::printf("status=%d\n", p->status(p->ctx, msg, sizeof(msg)));
    std::printf("status: %s\n", msg);

    int failed = build_from_folder(p, dir, pack, nullptr, "blank", 100);

    const char* rom = std::getenv("MF_TEST_ROM");
    if (rom && rom[0]) {
        if (failed) return 1;
        failed = build_from_folder(p, rom_dir, pack, rom, "rom", 10000);
    }

    const char* full = std::getenv("MF_TEST_FULL_PACK");
    if (!failed && full && full[0]) failed = check_full_pack(p, pack, full, rom);
    if (!failed) failed = check_sax_target(p, pack.parent_path(), full, rom);

    if (!failed) {
        // Per-track trim persists in music.ini ([MusicTrim]) across a reload.
        const auto ini = exe.parent_path() / "music.ini";
        const bool ini_existed = std::filesystem::exists(ini, ec);
        mf_music_set_track_trim(74, 55, 1200, 45000);
        int volume = 0, loop_start = 0, loop_end = 0;
        mf_music_track_trim(74, &volume, &loop_start, &loop_end);
        mf_music_reload();
        mf_music_track_trim(74, &volume, &loop_start, &loop_end);
        std::printf("trim vol=%d loop=%d-%d\n", volume, loop_start, loop_end);
        if (volume != 55 || loop_start != 1200 || loop_end != 45000) failed = 1;
        mf_music_set_track_trim(74, 100, 0, 0);
        if (!ini_existed) std::filesystem::remove(ini, ec);
    }

    if (!failed) {
        // Installing the already-installed pack (same file) is a no-op
        // success, not a copy onto itself.
        const auto source = exe.parent_path() / "mf_sprite_test_source.mfs";
        {
            std::ofstream f(source, std::ios::binary);
            const unsigned char rec[4] = {0x7c, 0xdd, 0x28, 0x80};
            f.write("MFS1", 4);
            f.write(reinterpret_cast<const char*>(rec), 4);
            f.write(std::string(32, '\0').data(), 32);
        }
        std::filesystem::remove(pack, ec);
        const int first = p->install_pack(p->ctx, source.string().c_str());
        const auto installed_size = std::filesystem::file_size(pack, ec);
        const int second = p->install_pack(p->ctx, pack.string().c_str());
        const auto after_size = std::filesystem::file_size(pack, ec);
        std::printf("same-file install first=%d second=%d bytes=%llu/%llu\n",
                    first, second,
                    static_cast<unsigned long long>(installed_size),
                    static_cast<unsigned long long>(after_size));
        if (!first || !second || installed_size != after_size || ec) failed = 1;
        std::filesystem::remove(source, ec);
        std::filesystem::remove(pack, ec);
    }

    if (!failed && rom && rom[0] && p->save_preview_sheet) {
        char sheet_msg[256] = {};
        const int ok = p->save_preview_sheet(p->ctx, rom, sheet_msg,
                                             sizeof(sheet_msg));
        const auto sheet = exe.parent_path() / "samus_preview.bmp";
        const auto sheet_size = std::filesystem::file_size(sheet, ec);
        std::printf("preview sheet=%d bytes=%llu (%s)\n", ok,
                    static_cast<unsigned long long>(ec ? 0 : sheet_size),
                    sheet_msg);
        if (!ok || ec || sheet_size <= 54) failed = 1;
        std::filesystem::remove(sheet, ec);
        if (p->save_preview_sheet(p->ctx, nullptr, sheet_msg,
                                  sizeof(sheet_msg)) != 0)
            failed = 1;
    }

    if (!failed && rom && rom[0] && p->import_reference) {
        const char* refdir = std::getenv("MF_TEST_REFERENCE_DIR");
        if (refdir && refdir[0]) {
            char import_msg[256] = {};
            const int ok = p->import_reference(p->ctx, refdir, rom, import_msg,
                                               sizeof(import_msg));
            const auto pack_size = std::filesystem::file_size(pack, ec);
            char status_msg[256] = {};
            const int st = p->status(p->ctx, status_msg, sizeof(status_msg));
            std::printf("reference import=%d bytes=%llu status=%d (%s / %s)\n",
                        ok, static_cast<unsigned long long>(ec ? 0 : pack_size),
                        st, import_msg, status_msg);
            if (!ok || ec || pack_size < 100000 || st != 1) failed = 1;
            if (!std::getenv("MF_TEST_KEEP")) std::filesystem::remove(pack, ec);
        }
    }

    if (!failed) {
        // Replay recorder: a tick with no game running records nothing,
        // and the HTML export embeds the trace and captured minimap.
        mf_replay_reset();
        if (rom && rom[0]) {
            // Init with the ROM so the export carries the file-select
            // Samus helmet extracted from it.
            std::ifstream rf(rom, std::ios::binary | std::ios::ate);
            std::vector<std::uint8_t> rom_bytes;
            if (rf) rom_bytes.assign(static_cast<std::size_t>(rf.tellg()), 0);
            rf.seekg(0);
            if (!rom_bytes.empty() &&
                rf.read(reinterpret_cast<char*>(rom_bytes.data()),
                        static_cast<std::streamsize>(rom_bytes.size())))
                mf_replay_init("", rom_bytes.data(), rom_bytes.size());
        }
        mf_replay_tick();
        if (!mf_replay_data().samples.empty()) failed = 1;
        if (mf_replay_export_now()) failed = 1;  // nothing recorded yet
        MfReplayData data;
        data.map_events = {{0.0f, 1, 167, 0x1123}, {15.0f, 1, 168, 0x1145}};
        data.item_events = {{15.0f, 1, 9.8f, 5.9f, "Missile Tank"}};
        data.samples = {{0.0f, 1, 3, 7.2f, 5.1f},
                        {15.0f, 1, 3, 9.8f, 5.9f},
                        {30.0f, 2, 0, 3.0f, 4.0f, true}};
        data.beaten = true;
        const auto html = exe.parent_path() / "mf_replay_test.html";
        const bool ok = mf_replay_write_html(html.string().c_str(), data);
        const std::string text = ok ? read_text(html) : std::string();
        const bool helmet_ok = !rom || !rom[0] ||
                               text.find("const HELMET={px:") != std::string::npos;
        const bool map_ok = text.find("data:image/webp;base64,") != std::string::npos;
        const bool content = ok && helmet_ok &&
                             text.find("const FULL=") != std::string::npos &&
                             text.find("id=\"zoomin\"") != std::string::npos &&
                             text.find("setTransform") != std::string::npos &&
                             (!rom || !rom[0] ||
                              (text.find("#0029ee") == std::string::npos &&
                               text.find("#ee2910") != std::string::npos)) &&
                             text.find("Sector 1 (SRX)") != std::string::npos &&
                             text.find("[0,1,72,51]") != std::string::npos &&
                             text.find("[300,2,30,40,1]") != std::string::npos &&
                             text.find("Missile Tank") != std::string::npos &&
                             text.find("[0,167,4387]") != std::string::npos;
        std::printf("replay html=%d content=%d bytes=%zu name=%d p0=%d p2=%d helmet=%d map=%d\n",
                    ok ? 1 : 0, content ? 1 : 0, text.size(),
                    text.find("Sector 1 (SRX)") != std::string::npos ? 1 : 0,
                    text.find("[0,1,72,51]") != std::string::npos ? 1 : 0,
                    text.find("[300,2,30,40,1]") != std::string::npos ? 1 : 0,
                    helmet_ok ? 1 : 0, map_ok ? 1 : 0);
        if (!content) failed = 1;
        {
            // Writing an export removes older timestamped replay_*.html
            // snapshots beside it, keeping a single latest file.
            const auto stale = exe.parent_path() / "replay_20000101_000000.html";
            { std::ofstream stale_file(stale); stale_file << "stale"; }
            const bool rewrote = mf_replay_write_html(html.string().c_str(), data);
            const bool cleaned = rewrote && !std::filesystem::exists(stale, ec) &&
                                 std::filesystem::exists(html, ec);
            std::printf("replay cleanup=%d\n", cleaned ? 1 : 0);
            if (!cleaned) failed = 1;
        }
        if (!std::getenv("MF_TEST_KEEP")) std::filesystem::remove(html, ec);

        // Checkpoint round-trip: samples (with break), beaten flag and
        // minimap survive a write/read unchanged.
        const auto ck = exe.parent_path() / "mf_replay_test.mfrec";
        const bool wrote = mf_replay_write_checkpoint(ck.string().c_str(), data);
        MfReplayData back;
        const bool read_ok = mf_replay_read_checkpoint(ck.string().c_str(), back);
        const bool ck_ok = wrote && read_ok && back.samples.size() == 3 &&
                           back.samples[2].brk && back.beaten &&
                           back.map_events.size() == 2 &&
                           back.map_events[0].index == 167 &&
                           back.map_events[0].value == 0x1123 &&
                           back.item_events.size() == 1 &&
                           back.item_events[0].name == "Missile Tank";
        std::printf("replay checkpoint=%d content=%d samples=%zu\n",
                    wrote ? 1 : 0, ck_ok ? 1 : 0, back.samples.size());
        if (!ck_ok) failed = 1;
        std::filesystem::remove(ck, ec);
    }

    if (!failed) {
        // The launcher Extras toggle for recording round-trips through
        // config.ini (record_replay, on by default).
        const auto cfg = exe.parent_path() / "config.ini";
        const bool cfg_existed = std::filesystem::exists(cfg, ec);
        mf_options_init(exe.string().c_str());
        int count = 0;
        const auto* opts = mf_game_options(&count);
        const RecompLauncherCGameOption* found = nullptr;
        for (int i = 0; i < count; ++i)
            if (std::strcmp(opts[i].key, "fusion.record_replay") == 0)
                found = &opts[i];
        bool ok = found && found->get && found->set;
        if (ok) {
            found->set(1);
            ok = found->get() == 1;
            found->set(0);
            ok = ok && found->get() == 0;
            found->set(1);
        }
        std::printf("extras record_replay=%d found=%d\n", ok ? 1 : 0,
                    found ? 1 : 0);
        if (!ok) failed = 1;
        if (!cfg_existed) std::filesystem::remove(cfg, ec);
    }

    if (!failed) {
        // SA-X elevator ride: the cartridge front-facing elevator frame
        // builds from the ROM, and the pack helpers agree on what a pack
        // carries (the user's SA-X pack has the frame; an empty one not).
        MfSkinPack empty_pack;
        MfSkinPack::ResolvedFrame rf{};
        bool ok = !mf_sax_pack_has_elevator_frame(empty_pack) &&
                  !mf_sax_pack_elevator_frame(empty_pack, rf);
        int pack_has = -1;
        if (rom && rom[0]) {
            std::ifstream f(rom, std::ios::binary | std::ios::ate);
            std::vector<std::uint8_t> bytes;
            if (f) bytes.assign(static_cast<std::size_t>(f.tellg()), 0);
            f.seekg(0);
            if (!bytes.empty() && f.read(reinterpret_cast<char*>(bytes.data()),
                                         static_cast<std::streamsize>(bytes.size())) &&
                mf_sax_cartridge_elevator_frame(bytes.data(), bytes.size(), rf))
                ok = ok && rf.width >= 16 && rf.height >= 32 && rf.pixels_4bpp;
            else
                ok = false;
            std::printf("sax elevator cartridge=%dx%d\n", rf.width, rf.height);
            std::vector<std::uint8_t> pad;
            ok = ok && mf_sax_elevator_pad_pixels(bytes.data(), bytes.size(), pad) &&
                 pad.size() == 128;
            int pad_nonzero = 0;
            for (std::uint8_t b : pad) pad_nonzero += b != 0;
            ok = ok && pad_nonzero > 16;
            std::printf("sax elevator pad bytes=%zu nonzero=%d\n", pad.size(), pad_nonzero);
            if (full && full[0]) {
                std::ifstream pf(full, std::ios::binary | std::ios::ate);
                std::string pbytes;
                if (pf) pbytes.assign(static_cast<std::size_t>(pf.tellg()), '\0');
                pf.seekg(0);
                MfSkinPack p2;
                MfSkinPack::ResolvedFrame rf2{};
                if (!pbytes.empty() &&
                    pf.read(pbytes.data(), static_cast<std::streamsize>(pbytes.size())) &&
                    p2.load(pbytes)) {
                    pack_has = mf_sax_pack_has_elevator_frame(p2) ? 1 : 0;
                    ok = ok && (mf_sax_pack_elevator_frame(p2, rf2) == (pack_has != 0));
                }
            }
        }
        {
            // The baked-in elevator frame (from the author's pack) always
            // resolves, at the pack's scale, with no ROM needed.
            MfSkinPack::ResolvedFrame bf{};
            unsigned bscale = 0;
            const bool baked = mf_sax_baked_elevator_frame(bf, bscale) &&
                               bf.pixels_4bpp && bf.width == 50 && bf.height == 80 &&
                               bscale == 2;
            std::printf("sax elevator baked=%d %dx%d scale=%d\n", baked ? 1 : 0,
                        bf.width, bf.height, bscale);
            ok = ok && baked;
        }
        std::printf("sax elevator frame=%d pack_has=%d\n", ok ? 1 : 0, pack_has);
        if (!ok) failed = 1;
    }

    if (std::getenv("MF_TEST_KEEP")) return failed ? 1 : 0;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::remove_all(rom_dir, ec);
    return failed ? 1 : 0;
}
