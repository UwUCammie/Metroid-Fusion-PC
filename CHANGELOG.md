# Changelog

## Unreleased

- **Playable Sector 1 prologue before the new-file intro.** Starting a new file now opens in the original, unmodified Sector 1 room 0 (its vanilla sprites, native X parasites and music; nothing injected), entered from its upper-left doorway. Play as Samus; the moment any X parasite touches her, she absorbs it with the usual flash and sound, the screen fades to black, and the stock new-file intro cutscene plays from the start, followed by the normal new-game save, BSL map briefing and Main Deck start. **Skip new-game intro** still works: press Start during the prologue (or during the intro) to skip straight to the briefing. The clock, explored-map bits and replay recording are reset before the intro hand-off, and the roaming SA-X stays dormant during the prologue. Works on retail, Special Edition and MARS randomizer ROMs (randomizer ROMs that patch out the intro keep their own shortened intro).

## 1.3.22 — 2026-12-15

- **Fixed co-op crash in widescreen with Lighting enabled & hardened partner projectile composition.** In widescreen co-op (`16:9` / `Stretch to window`), the netplay runner passed the native `240×160` PPU's OBJ-ID capture buffer into `mf_lighting_overlay` for `284×160` / `304×160` frames, causing a 7–10 KiB heap buffer overread when lighting was enabled (Subtle, Moody, or Retro). `GbaNetplayPresentation` now captures and exposes full-width OBJ-IDs matching the widescreen surface, `activate_timeline` preserves capture state across rollbacks, and co-op projectile/OAM/tile readers use 64-bit ROM bounds and full 16-bit OAM counts.
- **Fixed custom `samus.mfs` skin upload in online lobbies.** Updated the lobby server middleware to accept binary `application/octet-stream` payloads on `/api/mf/lobby/ready` instead of returning HTTP 415.
- **Added lightweight, fast automated co-op partner-firing tests.** Added zero-ROM synthetic unit tests (`test_coop_partner_firing_synthetic` + `multiplayer_view_tests` OBJ-ID parity) and a real-ROM co-op partner-firing integration test (`test_coop_partner_firing_real_rom`) covering beams, charged shots, missiles, bombs, power bombs, enemy hits, breakable blocks, local/peer skins, widescreen presentation, lighting overlays, and rollback.

## 1.3.21 — 2026-12-15

- **Fixed Netplay launcher freezes and removed the lobby ready-up requirement.** Lobby authentication, login polling, lobby list refreshes, room status polling, leaving a room, and custom `samus.mfs` skin uploads now run asynchronously off the UI thread so the launcher never freezes when entering Netplay, joining a lobby, or pressing Start. Custom Samus skins are uploaded as raw binary in 64 KiB chunks (halving upload size and avoiding timeouts on large full-body packs), and both client and server no longer require players to ready up before the host can start the match.

## 1.3.20 — 2026-12-15

- **Pickup alerts is now a lobby option too.** The co-op pickup alert banner can now be toggled by the host on the Netplay **NEW LOBBY** screen (**Pickup alerts**, **On** by default) alongside Healthlink, Deathlink and Instant pickups. The choice is stored with the lobby, shown in the lobby's options list, and applies to everyone in the match (the lobby server carries it too). Local co-op, which has no lobby, still follows the **Co-op pickup alerts** switch under Q.O.L/Extras.
- **Cheat: Every shot charged.** New Cheats option (launcher Cheats page and the in-game Cheats menu): every beam shot fires as a charged attack without holding B, no Charge Beam item required (shots use the charged variant of whatever beams you own). Missiles unchanged. Single player only, needs Cheats on.
- **The roaming SA-X pressures campers with Power Bombs, and keeps its damage between rooms.** In the same room, when it is chasing but cannot hit you — you are unreachable, it has no firing lane, or it cannot close the distance — it now lays Power Bombs to flush you off advantageous terrain (0.25–0.75s of that state, 4s cooldown). Damage it has taken also persists when it follows you into the next room, until it dies or the pursuit ends (losing you heals it, as before).
- **Roaming SA-X fixes: no free aggro, no zoom cutoff or right-edge blipping, red map helmet.** When the SA-X comes into your room on its own (hunting through a door or by elevator, rather than chasing you through it), it no longer starts out aggressive: it only aggros when its vision actually spots you, and it no longer knows where you are before that. At 1.25x camera zoom the full-body SA-X sprite could still be cut off crossing the bottom margin (its anchor wrapped past the native screen height), and blip in and out at the right edge (the origin-based cull dropped it while its trailing parts were still visible, and the fallback anchor wrapped past native X 256); it now unwraps with the same true-position anchors as every other sprite, with wider edge slack. The pause-map SA-X helmet is properly red again — its marker is now added from a stable hook point that works on randomizer ROMs, drawn over the stock blue Samus marker when they share a tile, and the dome's grey-green shading entries are reddened along with the blue ones.
- **The roaming SA-X has a Speed Booster, and it's faster than yours.** When a chase starts with a long straight run of floor between it and you (10 blocks or more), the SA-X usually goes for a boost run instead of shooting: it charges for about 8 blocks (Samus needs around 26), then speeds up to 26 sub-pixels a frame, 30% faster than Samus's top boost speed of 20. While it boosts, it glows in the SA-X's own green screw-attack colours with Samus's echo trail behind it, makes the booster sounds, and smashes through speed booster blocks in front of it and under its feet. Walls end the boost, as they end yours. The glow and echoes are drawn on full-body SA-X packs and the cartridge Samus look; the vanilla SA-X sprite boosts without them.
- **...and it shinesparks.** While boosting, or for 3 seconds after a boost ends anywhere but a wall (the way Samus stores a charge), the SA-X sparks at you when you're straight above it, up and ahead on its diagonal, or across a gap on its level. It winds up in the air for a third of a second (Samus takes half a second), then flies a third faster than Samus's spark: 32 sub-pixels a frame straight, 26 × 16 diagonally. It breaks speed booster blocks on the way, stops at the first wall or ceiling with a screen shake, and drops. With a full-body SA-X pack it uses that pack's shinespark frames (wind-up, upward and sideways), and the cartridge Samus look uses the cartridge ones; the vanilla SA-X sprite sparks in its standing pose.
- **The SA-X sprite pack is built in.** The full-body SA-X pack (SA-X sprites by TheMa-X) now ships inside the game, so the roaming SA-X uses it with nothing installed: its speed booster, shinespark and elevator ride all draw in that art. An installed full-body `sax.mfs` still replaces it, and a colours-only `sax.mfs` (saved from the Sprites page) recolours it. The Sprites page previews and edits it like an installed pack. Samus's own sprites are unchanged.
- **The roaming SA-X's Power Bombs hit for 50, and it lays them more readily.** They used to do 20 (12 with Varia, 6 with Gravity). Now it's a flat 50 whatever your suit: 25 on Easy, 75 on Hard. The story's own SA-X keeps its normal Power Bomb damage. Its terrain-pressure Power Bombs also trigger much sooner in a chase than the old stuck-only flush with its 15-second cooldown.
- **The SA-X opens doors instead of standing in them.** When the roaming SA-X came into your room through a door on its own, it appeared in the door tunnel behind the hatch and stood there shooting at you. Hatches above your security level stayed shut, since its Ice Beam can't open them. It now waits out of sight, opens the hatch (any level, as you'd expect of a copy of a fully powered Samus) and runs straight in, and it holds its fire until it's out of the doorway. If the room has its doors locked, it waits until they unlock.
- **The SA-X no longer vanishes at the screen edges.** With camera zoom-out or widescreen, the full-body SA-X sprite was cut off as soon as it crossed the normal 240-pixel screen edge, and disappeared completely past 256 pixels on the right. It now shows across the whole wider view, like every other sprite.
- **The SA-X really walks into your room now, and only through doors and elevators.** The room map its hunter walks was broken: every room was recorded as one map square wide and up to 26 tall, so it crossed into rooms it had no door to and couldn't find the doors into yours, and it only ever came in if it was already chasing you and happened to stop on the exact door square. It now reads the rooms and doors from the ROM you're playing (so randomizer door wiring is respected), heads for the doors into your room, and walks in through one whether it's chasing you or still hunting: it opens the hatch out of sight and runs in. It no longer appears at a random spot in the room when it can't find a door: it comes through a door or rides the elevator in, or doesn't come at all. Entries through shaft openings at the top or bottom of a room put it in the open over a floor instead of inside the opening or the ground.
- **The SA-X pack's Screw Attack and Speed Booster are green.** With the full-body SA-X pack (or the cartridge Samus look), the SA-X's screw attack used to show as a plain somersault in its suit colours, and its Speed Booster glowed in Samus's pink and blue. The screw attack now uses the pack's screw-attack art in the SA-X's green screw colours, flickering the way the vanilla SA-X's does, and the Speed Booster and shinespark glow, echoes included, use the same greens. A pack can still set its own booster colours. The built-in SA-X pack also carries these greens as screw-attack and Speed Booster colours, so when you wear it as Samus (samus.mfs), your own screw attack, Speed Booster and shinespark glow green too, instead of Samus's yellow, magenta and pink.
- **Fixed: a glowing SA-X can be hurt.** Every SA-X jump is a Screw Attack spin, and beams bounce off it, as in the original game. A boost often ends in a jump, and the SA-X keeps glowing for 3 seconds after with its stored shinespark charge, so shots at a glowing SA-X mostly bounced off. While it glows (boosting or holding a charge), the charged Wave Beam now hurts it mid-spin too. Its ordinary spin jumps still block beams.
- **Fixed: the SA-X's shinespark sound no longer keeps playing.** The shinespark sound runs until the game stops it, and the SA-X's spark never stopped it, so it carried on after the crash (most noticeable on upward sparks). It now stops when the spark ends, as Samus's does, unless you're shinesparking yourself.
- **Fixed: enemies no longer turn into pieces of the SA-X when it walks in.** To make room for its sprite sheet, the SA-X moves the room's enemy graphics to another slot. When it came through a door into a room you were already in, enemies already on screen weren't told about the move: they kept drawing from the old slot, now holding the SA-X's tiles and colours, so they showed up as glitchy SA-X pieces (most visible on frozen ones, which sit still). They now move along with their graphics, frozen colours included. X parasites floating in the room are also no longer deleted when there's no free slot for the enemies.
- **Fixed:** the `mf_skin_tests` test links again, and `patches/gbarecomp.patch` no longer carries `-dirty` submodule lines.
- **Local co-op in two windows.** The launcher's **LOCAL CO-OP** button (next to NETPLAY) launches straight into a loopback co-op session and spawns a second game window for player 2 — same machine, no network setup, with per-player devices sampled independently (player 1: first gamepad + its keyboard binds; player 2: second gamepad or WASD+F/R/T/Y + numpad keys, rebindable in `keybinds.ini [player2]`) so both can play at once. The second window uses `saves\local_coop_p2.sav`.
- **Replay viewer: zoom, speed, and fresh runs.** The exported replay page gained map zoom (Zoom +/−/Reset buttons, mouse wheel, drag to pan) over the detailed sector art (which now covers the full window, cropped edges pannable), and renders much faster on long runs (the revealed-map layer is cached offscreen instead of redrawn every frame, and the route trail is batched without per-segment shadows). Starting a new game now clears the previous run's recorded route and checkpoint instead of appending to it, and checkpoints are stamped with the ROM fingerprint and save slot (`replays/current.stamp`) so another ROM's or file's recording is never resumed into yours; loading the same slot's progressed save after quitting still resumes the same run. Samus's helmet marker (and the pause-map SA-X icon) now uses the proper red dome colours instead of the file-select row's blues.
- **Replay viewer: detailed sector maps and the real Samus head.** The exported replay page now draws the route over the stitched sector maps (full room art) instead of flat coloured tiles: every tile shows at full colour from the start (no fog-of-war dimming), and hidden rooms get a green tint. Samus is marked with the file-select helmet sprite instead of a drawn head. Maps are embedded at native resolution and rendered at native size (the offscreen layer matches the source image, so zoom stays crisp), calibrated per sector against the cartridge minimap layouts; the legend lists only Samus and items, with smaller map icons. Exports stay a single self-contained HTML file.
- **The SA-X faces you on the elevator ride, pad and all.** When the roaming SA-X follows you through an elevator, it used to glide in side-facing with nothing under its feet. It now rides front-facing in your sprite pack's own elevator art (in the vanilla SA-X colours): your SA-X pack's frame when it has one, otherwise the front-facing frame baked in from the author's pack (`mf_sax_elevator_art.inc`) — never the cartridge Samus sprite. The elevator pad is composited under its feet in every mode (neither art carries a pad, since in game it rides in Samus's arm-cannon slot; pad colours are remapped into the SA-X suit bank so they stay visible), the room's pad sprite stays hidden during the ride so it does not show through the glide, and the SA-X's body pose is held still while it rides so the anchor cannot shift. Samus's own elevator ride with a sprite pack also keeps its pad again (the pack frame's arm-cannon hiding no longer blanks the pad layer during her ride). The ride now waits in open shaft space and lands on the pad column's real floor surface, and after following you through a door it parks at that door's entry point instead of wherever it was in the previous room.
- **Roaming SA-X: walks through doors into your room, only via real connections.** While chasing between rooms it now steps into the room you're standing in through the actual connecting door (instead of waiting hidden in the doorway), and its sector hunter only crosses between minimap rooms that a door or elevator actually connects (a graph generated from the cartridge door/elevator tables), so it can no longer reach rooms from neighbouring ones with no door between them. Door follows only spawn it into your room when it actually reached that door — if it's still catching up in the previous room it keeps hunting abstractly and walks in through the door when it arrives — and wander encounters now spawn at the connecting door instead of materialising at a random floor spot.
- **The SA-X keeps its normal sprite again, and the cartridge Samus look is now an option.** 1.3.18 always drew the SA-X with the cartridge Samus sprites. Now it keeps its own SA-X sprite out of the box. To draw it as the cartridge Samus in SA-X colours, set **Sprite for** on the Sprites page to **SA-X** and turn on **Cartridge Samus look** (its colours can be edited there once it's on). A full-body SA-X pack (`sax.mfs`) still comes first.
- **Camera zoom-out: no more water at the top of the screen.** In rooms with water or other liquids (Sector 4, Sector 5 and others), the extra rows the zoom adds above the screen showed the liquid while its surface was far below you, or just above the screen's normal top edge. Those rows now show only what's really above the surface.
- **Camera zoom-out: enemies no longer flash at the bottom of the screen when you shoot.** Firing a shot shifts which sprite slot each enemy uses, and for a frame the zoomed view could place a sprite part using another sprite's position. Enemies just above the screen (like a Gadora) then showed up at the bottom, and parts of Samus could be drawn out of place. Each part now only uses a position that matches it.
- **See the SA-X on the map.** With Roaming SA-X on, the pause screen map now marks where the SA-X is with the front-facing Samus helmet from the file select screen: the room it's walking through, waiting in, or chasing you from. It isn't shown while it rests between hunts, before the story meets it, or after it's beaten. It's the **Roaming SA-X map icon** checkbox under Roaming SA-X on the Extras page (on by default).
- **Roaming SA-X and Infection levels are dropdowns.** On the Extras page, pressing the Roaming SA-X or Infection row now opens a list of its levels to pick from, instead of stepping through them with arrows (Left/Right still step).
- **Single wall jump works with Screw Attack.** Once you have Space Jump, the game stops letting you wall jump, so with Screw Attack the **Single wall jump** Q.O.L option did nothing. With the option on, you can now wall jump during a Screw Attack (and climb one wall). Space Jumping works as before.
- **The Music/SFX page's level meter shows the real sound.** While a song or sound effect previews, the bars used to bounce on their own. They now show the spectrum of what you're actually hearing, from bass on the left to treble on the right (40 Hz to 16 kHz), measured in decibels at the moment it plays, with peak marks that settle after a moment. Silence is flat, and short sound effects rise and fade with the sound.
- **Under-the-lid fixes.** Installing the already-installed sprite pack no longer copies the file onto itself; `music.ini` is now saved atomically (temp file + rename) so a crash mid-save cannot truncate it; the solo music/SFX volume levels no longer write guest RAM during netplay sessions; sprite pose previews are cached instead of re-rendered every frame; and the framework test executables (including the netplay loopback peers) are finally built by the default build, so a plain `ctest` run works instead of reporting 60+ missing executables.
- **Run replay.** While playing, Samus's route through the map is recorded (Audio > Record replay in game, or Record replay on the launcher's Extras page; on by default). Export it any time from the Audio menu, or automatically when the ending starts, when you quit, or when you leave gameplay (save and return to title) — handy for testing or sharing a run up to that point: `replays\replay.html` (the latest export, overwritten each time — older timestamped exports are cleaned up) next to the EXE opens in a browser as an animated sector-by-sector replay of the whole run — play/pause, scrub, speeds up to 1800x, auto-follow between sectors — with the full sector map underneath (every tile visible from the start — no fog of war), and collected items appear as markers (with a timestamped list) at the moment and place they were picked up. The trace is checkpointed to `replays\current.mfrec` while playing and resumes after quitting, and death respawns, teleports and save loads break the trail instead of drawing a line across the map. Start new replay (same menu) clears it for a fresh run.
- **Import the clean reference sheets as a sprite pack.** The Sprites page can now build an `MFS4` pack directly from a `samus_sprites` folder (the per-frame PNG sheet and its CSV index): frames are matched to cartridge OAM frames with a generated bindings table (`tools/samus/reference_bindings.tsv`, produced by `tools/samus/import_reference_frames.py`), converted to palette indices, and written with every suit's palette banks copied from the ROM. 370 of 447 cartridge frames bind confidently; the rest keep the cartridge art.
- **Per-track music trim.** Each replacement song/effect now has a volume trim and loop start/end points (the VOL / LOOP strip under the selected track on the Music/SFX page), stored in `music.ini` under `[MusicTrim]` and applied in game and in launcher previews. Replacements loop over just the trimmed range when the cartridge sound loops.
- **Now playing in the Audio menu.** The in-game Audio section shows the song the game is playing right now, marked when your replacement is loaded for it, so you can confirm at a glance which replacements actually fire.
- **Save preview sheet.** The Sprites page can render its preview poses to `samus_preview.bmp` / `sax_preview.bmp` next to the EXE for sharing or checking a pack outside the launcher.
- **New cheat: Warp keeps progress (randomizer seeds).** The randomizer's **Warp to start** (in place of Sleep on the pause screen) loads your last save at the starting room, so everything since that save is lost. With this cheat on, the warp takes you to the starting room with your items, ammo, map, beaten bosses, clock and everything else kept, even if you haven't saved yet. Nothing is written to the save file until you save, and a Game Over still goes back to your last save. It's on the Cheats page and in the in-game menu's Cheats section (needs Cheats on; greyed out on ROMs without the randomizer's warp).
- **Sprites page fixes.** Browsing for a pack and building one now validate the result with the game's own pack loader before anything is replaced, so a corrupt pack is refused with a message instead of going in and silently falling back to the cartridge sprites at boot. A pack already on disk that no longer validates is reported as unreadable on the Sprites page rather than as installed.
- **Launcher performance fixes.** The Sprites page no longer re-reads and re-parses the installed pack (up to 4 MiB) on every frame just to draw its status line or preview poses; the parsed pack is cached until the file changes, and the SA-X cartridge-look flag is no longer re-read from `config.ini` per call. The Music/SFX list no longer re-derives the selected ROM for every row on every frame, the spectrum meter reuses its FFT buffers and window instead of allocating per frame, and rapid-fire sound-effect replacements no longer spam the log on every retrigger.

## 1.3.19 — 2026-12-09

- **Roaming SA-X AI: fixed doorway & directional swiveling.** Fixed `SPRITE_STATUS_FACING_RIGHT` (`1<<9`) and `SPRITE_STATUS_X_FLIP` (`1<<6`) bitmasks (which previously caused SA-X to misread right-facing state and swivel on the spot, and spawned right-facing Super Missiles with mosaic instead of horizontal flip), fixed `SPOSE_USING_ELEVATOR` (`23`), decoded `CLIPDATA_TILEMAP_FLAG` (`0x8000`) dynamic tiles and live `gHatchData` state so SA-X steps cleanly through opened doors and broken blocks instead of getting trapped swiveling inside doorways, added slope/tank/stop-enemy passability and a room-edge doorway emergence guard, removed the `far_behind` cooldown bypass, and eliminated the 1-frame `kPoseRunningInit` fallthrough bounce.
- **Roaming SA-X AI: overhang-safe vertical jumps & relentless closing.** Upward jumps next to solid overhanging platforms now climb vertically up the clear shaft column until SA-X's feet clear the platform top before boosting horizontally onto the ledge (preventing ceiling head-bonks and falls), with upgraded 3-block jump arcs, Space-Jump apex recovery boosts, and a brief 28-frame sprint window between Ice Beam shots so SA-X closes distance instead of standing still firing beams.

## 1.3.18 — 2026-12-08

- **Roaming SA-X AI: eliminated shimmying & much more aggressive hunting.** Hooked `SaXArcCheckCollisionRunning` (`0x08019098`) natively for the roaming SA-X to remove stock's 1.875-block premature wall turnaround, premature ledge auto-jump, and hardcoded room-43 hijack (while preserving native slope alignment); added direction-commitment and overhang saddle-point hysteresis in room BFS so SA-X never oscillates beneath bridges or platforms; removed blind stock turnarounds after falling, jumping, and shooting; tightened sector hunting speed, bias (50%–92%), and multi-room door pursuit (up to 3 rooms, 7s gap); expanded vision/hearing ranges so weapon fire, Speed Booster, Shinespark, and Power Bombs immediately trigger active pursuit; and added fast-start sprint acceleration.
- **Full-body sprite packs can tell more poses apart.** A new sprite pack format, `MFS4`, lets a full-body pack bind its art to the exact pose (the game reuses one sprite layout for several animations with different art), and lets a frame hide the game's own arm cannon when the art draws its own. **Browse pack...** installs it like the others, the online lobby accepts it, and older packs work as before. See `docs/SAMUS_SKIN_FORMAT.md`.
- **The suit colour editor works with full-body sprite packs.** With a full-body pack such as an SA-X replacement installed, the Sprites page shows that pack's own art in the preview (at its full resolution) instead of the cartridge Samus, so you can recolour it and see the result. Saving keeps the pack's frames and adds your colours to it. **Copy from** now also offers every suit's original colours (*Orig. Fusion*, *Orig. Varia* and so on), including the suit you're editing, so the cartridge colours stay one click away even when a pack recolours every suit.
- **Full-body sprite packs can show missile mode.** A pack can now give a frame separate art for when missiles are armed, or let the game's open missile cannon show over its art, so arming missiles changes the cannon as it does on the cartridge sprite.
- **The SA-X looks like the cartridge Samus, and can have its own sprite.** The SA-X enemy is now drawn with Samus's base-game sprites in SA-X colours, whatever Samus sprite pack you use, so a custom Samus never turns up on the SA-X. To change it, set **Sprite for** on the Sprites page to **SA-X**: recolour it there, or install a full-body sprite pack (saved as `sax.mfs`) to draw it with that pack's art. **Remove pack** brings back the cartridge Samus look.
- **You can fight the roaming SA-X.** Once you have the Wave Beam, it plays by the SA-X boss's rules: charged Wave Beam shots (and Screw Attack or Speed Booster contact) hurt it, it gets knocked back like the boss, and it keeps its wounds while it follows you. It has the boss's health (350, half on Easy). Beaten, it kneels, then turns into its blue core-X in a mosaic shimmer (the same effect the SA-X monster uses when its core-X appears), which flies away and can't be absorbed. After **nine kills** on a save file it stops hunting you and the heart monitor goes away. Kills are kept in the save file, so save after a kill to keep it. Uncharged shots and missiles bounce off, as they do on the boss. With the Ice Beam, charged shots still hurt it (a little harder) and uncharged shots freeze it.
- **On the retail game, the roaming SA-X waits for the story.** It doesn't turn up until after the Main Deck elevator cutscene where the SA-X first appears; before that there is no SA-X and no heart monitor. Randomizer seeds and other hacks are unchanged (it can appear from the start).
- **Fixed the missile and Power Bomb HUD being cut off in zoom-out mode** with a high-resolution sprite pack installed.

## 1.3.17 — 2026-12-08

- **Roaming SA-X AI: long-corridor & tall-shaft pathfinding fixes.** Fixed the 48×32 room BFS window truncating targets in long corridors and tall shafts, replaced the linear BFS queue with a ring buffer so weighted edges can never overflow, keyed the navigation cache on quarter-blocks (and `allow_turn`) so edge-triggered jumps/drops/morphs never fire late, re-anchored the anti-camp stuck timer when Samus retreats so active pursuit never triggers false Power Bombs, improved mid-air vertical jump steering, and aligned spawn reachability flood-fill on pass-through platforms.
- **Lighting & Camera Zoom polish.** Prevented Moody and Retro lighting from locking a dark ambient reading during door fade-in transitions (and reset room darkness on savestate loads), fixed an off-by-one when stamping the final OAM unwrap slot (slot 127), and widened vertical draw-distance slack in 1.25× zoom to match horizontal margins.
- **Single-core 60 FPS performance optimizations.** Specialized the linear lighting composite loop for Moody vs Retro (removing per-pixel `floorf`, reusing quantized `sqrt` and co-located shadow raycasts, and processing pixel pairs with vertical-average carry), fused the bloom/emissive pass, cached widescreen/zoom margin fills per 8px tile row with scroll-aware invalidation, and checked function-hook addresses before atomic loads.

## 1.3.16 — 2026-12-08

- **Roaming SA-X AI: no more spinning, plus jumping, climbing and elevators.** Replaced the turnaround heuristic with true edge-based room BFS and hooked `unk_15dd4` natively so SA-X never spins on the spot under overhanging platforms. SA-X now jumps directly up through pass-through platforms, chains Space-Jump climbs up tall vertical shafts, emerges cleanly from open vertical passages, and follows Samus across both deck and sector elevators (riding the elevator smoothly into the destination room before resuming pursuit).
- **Lighting: data-driven Moody brightness and zero dark-room conflict.** Removed hardcoded area checks so Moody and Retro modes measure each room's natural brightness from its live background luminance and GBA room properties: well-lit areas stay bright and readable while naturally dark rooms deepen organically. Built-in GBA spotlight darkness sections (`BG_PROP_DARK_ROOM`) are no longer double-darkened or fought by a second spotlight circle.
- **Lighting: balanced X parasites and glows.** Toned down X parasite, beam, explosion, hatch, and global bloom/HDR intensities so X enemies and glowing sprites keep crisp pixel-art colours instead of blowing out to white.

## 1.3.15 — 2026-12-07

- **Smarter Roaming SA-X AI.** Roaming SA-X mode now hunts and navigates across sectors and rooms with BFS pathfinding, tile-accurate line-of-sight raycasts, sound awareness (Speed Booster, Shinespark and weapon fire), last-known-position memory, reachable spawn selection, diagonal/horizontal aim with muzzle clearance, directional Super Missile follow-ups when Samus is frozen on either side, and a telegraphed Power Bomb flush on a fair cooldown for unreachable camping spots. Powered entirely by native C++ hooks (zero ROM patches); normal play, online co-op and scripted story SA-X encounters are untouched.
- **Lighting upgrades and Retro mode.** Added a fourth **Retro** lighting setting (6-band pixel-art quantized shading over the Moody model), alongside linear-space cool-shadow hue shifting and an HDR highlight shoulder in **Moody** and **Retro** modes.
- **Widescreen & zoom: seamless structural wall fill.** Margin fill now samples each room's deep-interior solid BG1 wall/rock blocks and tiles full 16x16 blocks past room edges, never duplicating walkable floor surfaces, ceiling trim, emissive lights, or BG2-framed artwork such as the Docking Bay and Save/Navigation rooms.
- **Camera zoom polish.** Added native OAM X/Y unwrapping for sprites in all zoom margins, dark-room spotlight clamping so visibility stays centered at 1.25x, and automatic sharp pixel-art prescaling on non-integer zoom ratios.

## 1.3.14 — 2026-12-07

- **Lighting.** A new **Lighting** option (Q.O.L/Extras, or *Graphics* in the in-game menu, where it applies at once) with three settings: **Off**, **Subtle** (rooms keep their brightness while shots, explosions, X parasites and bright fixtures glow with dual-scale bloom), and **Moody** (rooms darken, Samus carries a light, and room walls and floors cast real-time 2D shadows). Drawn over the picture by the PC version, so online co-op and save states work seamlessly.
  - **What glows.** Beams glow in their own colours (icy blue once you have the Ice Beam) and missiles burn orange, following each shot's exact shape using per-pixel sprite IDs from the renderer. X parasites, Core-X forms, explosions, station pads and glowing scenery fixtures (such as Docking Bay neon strips) keep full vivid brightness with soft bloom. A power bomb floods the room as it grows. Sector 4's live wires crackle with a flickering white light, lava and acid light the room above them, openable hatches glow in their security colour while locked hatches stay dark, and a shinespark, Speed Booster or Screw Attack lights Samus up in gold, blue or green.
  - **2D wall shadows and screen-shake tracking.** In Moody mode, lights cast 2D raycast shadows against the room's solid walls and floors with a soft edge bleed, and lights, emitters and shadows stay locked to the room during explosions and boss screen shakes.
  - **Sector 6 uses Moody whenever Lighting is on** (Subtle or Moody); **Off** always stays completely off.
  - **Crisp HUD, smooth performance and co-op.** The HUD is composited pixel-for-pixel after lighting so energy digits and the minimap stay razor-sharp. Lighting snaps cleanly off on the pause screen, map, cutscenes and loading transitions, stays visible behind the in-game menu, caches GPU lighting across interpolated 120+ Hz frames, and works in online co-op too.
- **Widescreen: no more black bars beside walls.** Rooms fill the space the GBA camera never showed with black, and the wider view used to reveal it as black strips at the screen edges. Where the edge of the normal picture shows a wall and the margin beyond it would be black, the margin now continues that wall using the room's own tiles (preferring solid wall tiles on vertical margins) so patterns line up, and the minimap docks symmetrically to the corner. Items, breakable blocks and hatches are never copied, sprites near the right edge stay visible, and collisions and gameplay are untouched.
- **HD tile packs (for artists).** The game can now draw hi-res replacement art, at 2x, 3x or 4x, for any background or sprite tile, at your window's full resolution — including while Camera zoom is active. Put a pack in `hd_packs/<name>/` beside the exe and select it from the launcher's **HD tile pack** option (or set `hd_pack = <name>` in config.ini). A pack is a `pack.ini` (`scale=4`) and one indexed PNG per tile; pixel values are palette indices so fades, palette animation, colour effects, priorities, blending, widescreen margins and the HUD all work as normal. Set `hd_dump = 1` to dump seen 8x8 tiles, or use `tools/hd_extract_rom.py`, `tools/hd_pack_crisp.py` and `tools/hd_pack_scale2x.py` to build a starter pack.
- **Camera zoom (1.25x).** A new **Camera zoom** option (Q.O.L/Extras, or *Graphics* in the in-game menu) pulls the camera out to **1.25x**, showing a quarter more of the room in every direction (300x200 instead of 240x160, and wider in widescreen). The extra space is the room's real level, with restored 8 px tile-run rendering on top and bottom rows and full-screen framing on menus, maps and cutscenes. Sprite, projectile and particle draw distances expand via native C++ hooks (zero ROM patches), so switching Camera zoom in the in-game menu takes effect immediately with no restart. Works with lighting, widescreen wall fill, HD tile packs and hi-res Samus skins. Single player only.

## 1.3.13 — 2026-12-06

- **Difficulty (from the Japanese release).** Starting an empty file now asks for the difficulty, as the Japanese version does: a **Difficulty** window opens beside START with Easy / Normal / Hard (A picks, B goes back). It's the Japanese file select's own window, drawn with the game's graphics and font, and it works on US romhacks too. The **Difficulty** option on the Q.O.L/Extras page sets where its arrow starts. Each file remembers the difficulty it was started on (it's stored in the save itself, so copying and erasing files keep it right), and older files play on Normal, which is how the game always played outside Japan. **Easy** halves damage taken, X give five times as much energy and ammo, the SA-X, Arachnus, both Box fights and Ridley have half their health, and several bosses go easier (Arachnus rolls instead of slashing, Core-X shells recover faster, Gadora and Nettori's plants don't shoot, Serris, Yakuza, Omega, Mega-X and Nightmare are gentler). **Hard** takes half again as much damage, and tanks give half as much (50 energy, 2 missiles, 1 power bomb; the pause map and ending percentages count them correctly). Every change is the Japanese game's own, ported instruction by instruction; your ROM file is never modified. The in-game menu's *General* page shows the difficulty of the file you're playing. Single player only.
- **Language.** A new **Language** option (launcher, or *General* in the in-game menu, where it applies at once) switches the game's text to Japanese, German, French, Italian or Spanish using the translations already on the US cartridge: messages, Navigation conversations, the story scenes and parts of the file select. The title screen, pause-screen labels and other text drawn as pictures stay in English. Single player only.
- **New cheat: Debug menu.** Turns on the developers' debug screen that's still in the game (the same one the "Debug" ROM opens). With it on, pausing and pressing **R** opens a page where you can set energy, missiles and power bombs and their maximums, beams, bombs, suits and other abilities, security levels, maps, the story event and the in-game time, or quick save, in place of the status screen. It's on the Cheats page and in the in-game menu's Cheats section, and takes effect the next time you pause. It works on the Japanese release and its hacks too, where the page also sets the difficulty and language. Changes stay if you save. Your ROM file is never modified. Single player only.
- **Romhacks.** Hacks built on the US ROM, such as *Metroid Fusion Special Edition* and *TX-267* (expanded to 32 MiB), now get the same options as the retail game: widescreen, Difficulty, Language, sprite packs, no item freeze, the longer sprite draw distance and the pause menu's Quit. Each option still checks the code it changes and switches itself off if a hack rewrote that part. Hacks that move the pause screen's graphics or the Sleep messages, or recompress them, get Quit too, and a hack with its own Sleep button picture keeps it. Where a hack has shifted a difficulty change by a few instructions, the change is found in its new place.
  - **Online co-op works with US romhacks too.** Both players need the same hack. Progress is shared the way it is on the retail game.
  - **The launcher recognises them.** It names the ROM *US romhack*, *Japanese romhack* or *Japanese ROM* (TYPE: ROMHACK), shows the Fusion cartridge, and takes the region from the ROM.
  - **The launcher, the in-game menu and the item tracker use the hack's own font.** They find it through the game's own pointer, so Special Edition's restyled letters show up everywhere, and so does a font a hack has moved, as TX-267 does.
  - **Hacks of the Japanese ROM** run with their own difficulty and language menus and get the Debug menu cheat. Fusion's other options are off for them, since they would need porting to the Japanese game's code.
- **Custom Music/SFX** now shows what your ROM actually plays. Its names are the retail game's, but randomizers and hacks can put their own songs in some slots. The Randovania patcher, for example, replaces the credits song, so **Ending / Credits** previewed a song that isn't the credits theme. Slots your ROM has replaced are now marked *(replaced by your ROM)*, and songs or sounds it added in slots the retail game leaves empty are listed under **Added by Your ROM**. Previews are cached per ROM, so switching ROMs no longer plays previews made from the old one.
- **Item tracker.** A new **Item tracker** option (launcher, or *Graphics* in the in-game menu) opens a second window next to the game that shows what you've collected: beams, missiles and bombs, suits and movement, security levels, and energy, missile and power bomb tanks with your maximums. It uses the game's own font, and on randomizer (Randovania/MARS) ROMs every item is the pickup graphic the randomizer shows in the game, with the ones you haven't found darkened. On randomizer seeds it also counts Infant Metroids against the number the seed needs, and shows tanks found out of the number placed in the seed (for example *22/46*). Items you've switched off in the pause screen still count as found. On the retail ROM, which has no pictures for most upgrades, items are listed by name. Hover over anything for its name. For a calmer window, **Animations** in the tracker's right-click menu (or **Item tracker: still icons** under *Graphics* in the in-game menu) stops the icons from animating. Right-click the window for **Always on top** or to close it. Its size and position are remembered, and closing it turns the option off. Single player only.
- **Separate music and sound effect volumes.** The Audio settings page has **Music volume** and **Sound effects volume** under Volume, and the in-game menu's Audio section has both too, so you can turn the music down without losing the sound effects, or the other way round. They work on top of Volume, apply to custom music and sounds as well, and leave the game's own fades and its quieter music during Navigation conversations working. Single player only: online co-op plays everything at Volume.
- **Assist Tools is now called Cheats**, in the launcher and the in-game menu. Nothing else about it changed.
- The GAME card's **Options** button is now **Q.O.L/Extras**.
- **Q.O.L/Extras, Controller, Music/SFX and Sprites are now full pages** in the same style as the main screen, instead of pop-up windows.
  - **Q.O.L/Extras** lists the on/off options on the left and the challenge modes (Roaming SA-X, Infection and their radars) on the right, with what the highlighted option does underneath. A long description can be scrolled with the mouse wheel or a controller's right stick. **R** goes to Cheats.
  - **Controller** shows a Game Boy Advance with every binding wired to it: the D-pad, A, B, L, R, Start, Select, **Menu** and both autofire buttons, each with its keyboard key and controller button side by side. The part you point at lights up on the console. Source, **Layout** (standard or Nintendo A/B), deadzone, **Auto map** and **Reset** are underneath.
  - **Music/SFX** picks music or sound effects and a category on the left, and lists the tracks on the right, each with play, browse and clear buttons. **R** goes to Sprites.
  - **Sprites** puts Samus in the main screen's pod, recoloured live as you edit. Pick a suit and click a colour to change it, copy another suit's colours, then **Save colours**. Installing, building and removing sprite packs are on the same page. **R** goes to Music/SFX. With a controller or the keyboard, Up and Down move between the SUIT and SPRITE PACK lists only; pressing A (confirm) on a suit takes you into its palette, and B brings you back to the suit.

  **L**, **B** or **Esc** go back to the main screen from any of them.
- **New cheats: Infinite health, Infinite missiles and Infinite power bombs**, on the Cheats page and in the in-game menu's Cheats section. They keep what you already have topped up and never unlock anything: no Energy Tanks are added, and without the Missile or Power Bomb data there is nothing to refill. Infinite health also stops a single big hit from killing Samus, while the Omega Metroid's scripted hit still drops her to 1 energy so that scene plays as normal. They work while Cheats are on. Single player only.
- **New Q.O.L/Extras options:**
  - **Faster door transitions**: doors and passages fade out and back in twice as fast. A typical door takes 15 frames instead of 26; only loading the next room keeps its time.
  - **Faster elevators**: elevators ride at twice the speed, and the transitions between elevator rooms are twice as fast too.
  - **Fast message text**: Navigation messages type out at full speed (the speed you normally get by holding A) without holding a button.
  - **Accurate in-game clock**: the game counts a second every 64 frames, so its clock runs about 6% slow. With this on it counts 60 frames a second.
  - **No low-health alarm** silences the low-energy beeping.
  - **Map clock and item count**: the pause screen map shows the in-game time and the Energy, Missile and Power Bomb Tanks you've found (Select switches between the whole game and this sector) from the start, instead of only after you beat the game. Your save is not changed.

  All of them are single player only.
- **More Q.O.L/Extras options**, all on by default:
  - **Skip ADAM with Start**: pressing Start in a Navigation conversation (ADAM, Samus or the Federation) ends it at once, in about a quarter of a second, map pans and sector diagram included. The music changes later in the conversation still happen, and it counts as heard just as if you'd read it to the end, so ADAM doesn't repeat himself. Yes/no prompts take their usual answer.
  - **Skip monologues with Start**: pressing Start while Samus talks to herself (the opening and ending, the elevator rides and the Federation's message) skips straight to the fade-out.
  - **Morph Ball rests when still**: on the ground the ball stops rolling in place when Samus isn't moving, and only rolls while moving left or right. It stops on the frame it was showing and rolls on from there, and it still spins in the air during ball jumps, bomb bounces and falls.
  - **Charged shots keep spin**: releasing a charged shot no longer drops Samus out of a spin jump, wall jump, Space Jump or Screw Attack. The charge already carried through wall jumps; now the jump it's fired from keeps going too.
  - **Infinite Bomb Jump**, as in Super Metroid and Zero Mission: a bomb that goes off under the Morph Ball in mid-air bounces it as high as one on the ground, so you can climb by laying a bomb just after each bounce.
  - **Keep speed when landing**: landing from a jump with the direction still held carries your running speed straight into a run (or a roll in Morph Ball), instead of stopping dead.
  - **Single-wall wall jumps**, as in Super Metroid and Zero Mission: after a wall jump, pressing back towards the wall turns Samus straight back into a spin, so you can climb one wall.
  - **Zazabi weak to all weapons**: Zazabi is hurt by Super, Ice and Diffusion Missiles and by the charged Wide, Plasma and Wave Beams, as well as the Missile and charged Charge Beam that worked before.
  - **Chargeable Normal Beam**: the beam charges before you have the Charge Beam. Infection mode always turns it on.

  Each one checks the code it changes and switches itself off if a ROM rewrote it. Single player only.
- **New cheats: Reveal map, Reveal items and Reveal blocks.**
  - **Reveal map** shows every room of every sector on the map, grey as if you hadn't been there yet, secret areas included.
  - With it on, **Reveal items** also marks every item on the pause screen map before you've been in the room. The HUD minimap shows the rooms but not the item marks.
  - **Reveal blocks** shows what breakable blocks are, as if you had bombed them: shot, bomb, missile, power bomb, speed booster, screw attack and crumble blocks, and hidden tanks. They still break the usual way. Most of Fusion's breakable blocks already show what they are, so this mostly uncovers hidden tanks and the odd disguised block.

  Your save is never changed. They work while Cheats are on, and are single player only.
- **Roaming SA-X hunts you across the map.** Between encounters the SA-X now walks the sector map one screen at a time, drifting towards you, and you meet it when you walk into the room it has reached. It never walks into the room you're standing in, so it always turns up behind a door. It used to have a flat 20% chance of being in each room you entered.
  - **Roaming SA-X is now a dropdown** in Q.O.L/Extras: **Off**, **Rare**, **Normal**, **Frequent** or **Relentless**, with a **Radar** checkbox at the bottom of the same menu. The levels set how long it rests between hunts, how far away it starts, how fast it moves, and how often it heads for you instead of wandering; Relentless barely rests at all. Turning it off keeps your level for next time.
  - **The radar** (on by default) is an ECG circle next to the minimap, after the one in the game's prerelease screenshots: a coloured ring around a dark face with a faint, centred crosshair behind a trace that swings in big, rounded waves. It beats green while the SA-X is far away or resting, turns yellow and then orange as it closes in, and goes red when it's in your room or chasing you. The closer it is, the faster the beat, and in the yellow and red it turns irregular, with uneven beats and sudden runs. It borrows a little sprite space that the message banners use and hands it back whenever a banner appears. In rooms whose enemies share that space it only steps aside on the frames when one of them is on screen.
- **Infection mode**, a new dropdown in Q.O.L/Extras: **Off**, **Mild**, **Normal**, **Severe** or **Lethal**, with a **Radar** checkbox like Roaming SA-X's.
  - X still drift off to form their monsters as usual, but once you destroy a monster, the X it turns back into hunts Samus: it sets off almost at once, flies straight at her and never gives up or re-forms into an enemy.
  - Shooting a chasing X freezes it in place for about 2 seconds (4 with a charged shot), the way the Ice Beam freezes enemies. It blinks just before it thaws, and touching a frozen X still infects you.
  - Absorbing any X no longer heals or gives anything: green X give no missiles and red X no refill. It feeds a hidden infection that wears off again after a few seconds clear of them. Only Core-X (and the SA-X's core at the end) still give you their upgrades. Absorb too many too quickly and Samus dies on the spot. Mild takes about ten X in quick succession, Normal six, Severe four and Lethal three, and the harder levels also take longer to start recovering and recover more slowly. On Severe and Lethal the X fly faster. Core-X still heal you as usual.
  - The radar shows how infected you are: green when you're clean, through yellow and orange to red, with a faster and more erratic beat. Close to the limit its line shakes, static fills the face and the ring flickers.
  - Core-X no longer let out X: neither the ring of X that appears when a Core-X's shell starts to move nor the ones each hit on the shell used to knock loose.
  - The beam can be charged from the start (the **Chargeable Normal Beam** option is always on in this mode), and charged shots hurt anything a missile can, Core-X shells included, since missiles are harder to come by. Gerons and missile hatches, which stand in for missile blocks, still need missiles. Infection mode used to give the Charge Beam itself, which stopped the first Core-X from appearing and softlocked the game.
  - X come in random colours, since colour no longer changes what they give: yellow, green and red, plus blue, purple, pink, orange, cyan and white. Each extra colour needs a sprite palette the room's enemies aren't using, so rooms with only a few enemy types show more of them, and a room packed with enemy types sticks to the usual three.

  Single player only.
- **The Cheats page fits more cheats.** When the list is too long to sit above the note, the note moves under CONTROLS and the list uses the full height, so all eight cheats show at once. Lists that still don't fit, on any status-screen page, now have a scroll bar down their right edge: the thumb shows how much of the list is on screen, and you can click or drag along it to scroll.
- **Skip new-game intro** no longer skips the intro by itself: it plays as normal, and pressing Start during it skips to the start of the game.
- **The in-game menu** (Esc) is redrawn in the launcher's status-screen style. A silver **MENU** plate tops a metal bar whose green counters are the sections (**Graphics**, **Audio**, **Cheats**, **Controls**, **Save States**), each with a summary such as the volume or whether Cheats are on. Display and Graphics are one **Graphics** section now. The bar joins the settings panel below it, all lettered in the game's own font: a cyan list with ◀ value ▶ choices, ON/OFF switches and energy-tank volume bars; an INFO box explaining the highlighted row; and a gold **RESUME** button. It opens on the section you used last, over the dimmed game. Long sections scroll.
- **Controls in the in-game menu** has everything the launcher's controller page and hotkey list have, so you can rebind without leaving the game. Choose a row and press the new key or controller button (a stick direction or trigger works too); Esc cancels and Backspace clears it, and it gives up after 8 seconds. Rows are grouped under **Controller** (Up to Select, both autofire buttons and the Menu button), **Keyboard**, **Cheat shortcuts** (rewind and fast-forward on the keyboard and the controller) and **Hotkeys** (Fullscreen, Pause, Turbo, window size, volume and the FPS readout), next to **Controller A/B** and **Stick deadzone**. **Map all buttons** and **Map all keys** ask for each one in turn, and each group has a reset. Changes apply at once and are saved where the launcher keeps them, so the launcher shows them too. F1-F9 can't be hotkeys, because they are the save state keys.
- **Save States in the in-game menu**, the rightmost section. Each slot shows when it was saved, with **SAVE** and **LOAD** buttons (Left and Right choose) and a picture of the game taken when it was saved. Saving keeps the menu open and shows the new picture; saving over a used slot asks you to press again first, and loading goes straight back to the game. The State slot, Save state and Load state rows left the Cheats section, and save states no longer need Cheats switched on, in the menu or with the F1-F9 keys (Shift saves). Saving with Shift+F1-F9 takes a picture too, kept as a .bmp beside the state.
- **Opening the menu from a controller.** The controller page has a new **Menu** binding, set to the controller's **Select** (Back/View) button by default, so the menu no longer depends on the Guide button or a stick click. Because of that, the game's own Select has no controller button by default. Metroid Fusion only uses it for the A+B+Select+Start soft reset, so bind it on the controller page if you want that.
- **Full controller support in the menu.** LB/RB switch sections, the d-pad or left stick moves (held directions repeat), A changes the highlighted setting, B or Start resumes, and Up from the first row reaches the section bar. A and B follow the Controller A/B layout, so with Nintendo positions the right face button confirms. The buttons at the bottom name your keyboard or controller buttons, depending on which you last used. On a keyboard, Q/E, Page Up/Down or Tab switch sections. The button you close the menu with is no longer passed on to the game, so closing with B or A doesn't also jump or shoot.
- **Beta life bar** now lines up with the missile and power bomb counters beside it. The bar is centred on their icons, and the box under it is as tall as their number boxes, level with them, with the same digits. The box has fully rounded ends, and its right end lines up with the end of the bar.
- **Custom music is louder.** Replacement music tracks play about 3.5 dB louder, so they no longer sound quiet next to the game's own sound effects. Loud peaks are rounded off gently instead of clipping. Music volume still turns them down as before.
- Fixed power bomb blasts stopping at the edges of the original 4:3 screen in widescreen and adaptive view. The sides kept looking like the area outside the blast (or showed the room untouched) while the middle lit up, then went dark. The blast now continues across the whole width with its real shape.
- Fixed uneven pixels on the pause screen map, menus and other screens drawn at the original 4:3 width, which are stretched to fill a widescreen or adaptive view. The stretch was done at the Game Boy Advance's own resolution, so every few columns of pixels were doubled, and once scaled up to the window those columns were twice as wide as their neighbours: the map's item circles came out lopsided and text looked uneven. The stretch is now done at the window's resolution, so every pixel is the same width.
- Fixed the HUD jumping back to its 4:3 position during screen shakes (missile hits, power bombs, bosses, quakes) in adaptive view at its widest, whenever the camera was against the edge of a room.

## 1.3.12 — 2026-12-05

- **Multiplayer lobby options: Healthlink, Deathlink, and Instant pickups.** On the Netplay **HOST** tab you can now toggle **Healthlink** (shared energy pool across all players), **Deathlink** (any player's death kills all players), and **Instant pickups** (skip item/tank pickup freezes online). All three are **Off** by default and shown in the lobby room panel.
- **Co-op pickup alerts.** When a teammate picks up an upgrade, tank, security lock, map, or randomizer Infant Metroid, an on-screen banner shows who found it and what it was. Enabled by default; toggleable under **ROM Options → Co-op pickup alerts**.
- **Custom music in randomizer & co-op.** Custom Music/SFX now works in MARS randomizer ROMs and in online co-op / co-op randomizer (played locally without affecting rollback or other players).
- **Fixed multi-second co-op freeze during simultaneous boss fights.** Running two players fighting different bosses at the same time no longer stalls for several seconds; each co-op console now runs full frames independently with tighter rollback replay budgets.
- **Fixed the final hangar bay (Omega Metroid) and ending in co-op.** All players now enter the final hangar bay together (including in MARS randomizer), can see each other in the room (including with hi-res skins), and any player — host or guest — can trigger the Omega Metroid spawn, SA-X sequence, and shared boss fight. Once any player enters the ship at the end of the game, all players board and proceed to the ending and credits together.

## 1.3.11 — 2026-12-05

- **Private lobbies.** On the Netplay **HOST** tab you can now set **Visibility** to **Private** (or keep it **Public**). Private lobbies still appear under **BROWSE** marked **PRIVATE**, without exposing their room code, and ask for the join code when you try to enter. Friends can also join directly with the room code from the **CODE** tab.
- **Controller keyboard for join codes.** When entering a join code with a controller (either for a private lobby or on the **CODE** tab), an on-screen QWERTY keyboard appears automatically so you can type the code without a physical keyboard (D-pad/stick to move, A to type, X to delete, Start/Y to join, B to cancel).
- Fixed Windows file paths in the launcher (such as the BIOS/ROM INFO panels) showing a yen sign (`¥`) instead of a backslash (`\`) when rendered in the game's ROM font.

## 1.3.10 — 2026-12-05

- Fixed online co-op between players who are far apart (about 130 ms or more each way). Both games could decide they were the one running ahead and keep pausing for a moment. The timing information the games exchange now covers twice the range, and both sides read it the same way, so only the game that really is ahead waits. Distant players' games now also line up their clocks, which splits the remaining rollbacks evenly between both players instead of leaving nearly all of them on the host.
- The input delay no longer switches back and forth between two values on uneven connections. It now steps down only after about 5 seconds with clear headroom.
- Both players need this version (the lobby already requires matching builds).

## 1.3.9 — 2026-12-04

- **Online co-op responds quickly and almost never rolls back.** Your partner's button presses used to reach your game a few frames late, so each time they pressed or released a button the game rewound and replayed those frames (a rollback). That happened on about 1 in 5 frames even over a LAN, and replayed more frames the farther apart you were. Each player now gets a small input delay set from the measured connection: 1 frame on a LAN, 2–3 frames for most online play, and never more than 4. Your own controls take effect that many frames later, and your partner's presses arrive before your game needs them, so there is nothing to rewind. The delay starts from the lobby's ping and keeps adjusting during the match. It goes up as soon as the connection gets slower and comes back down after a few seconds of headroom. Beyond about 60 ms each way, the 4-frame cap leaves occasional 1–2 frame rollbacks rather than adding more input lag.
- **Both players' games stay in step.** Whoever started first used to run ahead of the other player by the network delay for the whole session, which doubled their rollbacks. PC clocks also drift apart over a long session. The game that is ahead now pauses briefly until both line up: one short wait when the match starts, then small adjustments.
- In two-player tests from a gameplay save, with buttons changing every few frames for 30 seconds, rollbacks dropped from 371 to 1 at 0 ms latency, from 699 to 7 at 25 ms each way (2772 replayed frames down to 10, almost all in the first second), and from 466 to 21 at 50 ms. At 80 ms each way, replayed frames were halved. Fewer rollbacks also means much less work for the PC during co-op, which matters most on slower machines. The results held with jitter, 2% packet loss, uneven connections and one player starting 3 seconds late. The game itself runs exactly as before: co-op state matched the previous build bit for bit at every latency tested.
- Co-op uses about 3–5% less CPU by skipping a per-instruction check that always gave the same answer.
- Both players need this version (the lobby already requires matching builds).

## 1.3.8 — 2026-12-04

- **Online co-op no longer slows down.** Sessions could fall to 75% speed, or about half speed on slower PCs, and stay there. Three causes are fixed:
  - **Rollback corrections never finished.** Whenever your partner's input arrived late and had to be corrected, the game kept running a second copy of both consoles to keep the picture moving while it re-ran the corrected frames. Unless the PC could run both Game Boys more than twice per frame, the correction never caught up, and the pacer slowed the whole game until it did. Corrections now catch up directly (a brief hitch instead of lasting slowdown), and the smooth second copy is only used when the PC has time to spare for it.
  - **Lateness was dropped instead of recovered.** After a correction, most of the time it took was dropped instead of being made up over the next frames, so frequent corrections added up to lost speed. Late frames now catch up.
  - **Room loads were slow.** The Game Boy BIOS routines the game uses while loading a room (decompression and memory copies) ran one instruction at a time with a full sync of both consoles after each one, so a single frame could take 60–70 ms. They now run in batches like the game's own code, about three times faster.

  In two-player tests with constant button presses, speed went from 90% to 99% with no added latency, 89% to 96% at 45 ms and 88% to 92% at 80 ms; a session that had fallen into the never-ending correction went from 75% to full speed, and delay-sync mode went from 97% to 100%. Both players need this version (the lobby already requires matching builds). The game runs exactly as before: co-op state matched the previous build bit for bit.
- **Netplay** uses the status-screen frame too. The green counters are tabs:
  - **BROWSE** shows the open lobbies in a framed monitor, with each lobby's host, player count, ping (signal bars, green under 100 ms, yellow under 160 ms, red above) and **ROM**. ROM reads *OK* when the host boots the same `.gba` as you, *DIFF* for a different file and *VER* for a different game version.
  - **HOST** makes a lobby: name it and pick the player count.
  - **CODE** joins a lobby by its room code.
  - **ACCOUNT** shows who you're signed in as.

  Switch tabs with LT/RT (or L/R), press A to join, Y to refresh and B to go back. The footer's gold button does the tab's action (JOIN, CREATE). Signing in happens on the same page, so there's no separate LAN/Online choice or sign-in screen.

  The lobby room matches. Its counters show the room code (give it to a friend so they can join directly), the seats filled, the worst ping and whether the match can start. The monitor lists each seat's player, ping, ROM match and status. **Your display** moved here, and the footer has LEAVE, SETTINGS (ROOM INFO for guests) and START.
- **Ping is real.** Every lobby and seat used to show 40 ms. Each launcher now times round trips to the room's relay server and reports them to the lobby. The ping shown for another player is your time plus theirs, which is the path your link-cable traffic actually takes. This needs the updated lobby server. Until then, ping shows "--", and the launcher sends no probes to a relay that doesn't understand them.
- Fixed every player except the host showing as **Player** in online lobbies. Joining players now appear under their uwucammie account name, like the host. The updated lobby server also fixes this for players still on older versions.
- Fixed the online lobby saying a player's ROM file is different when everyone has the same `.gba`. The check used the ROM from the last time you pressed PLAY, so after picking a different ROM in the launcher it compared the old one. Picking a ROM now saves it right away.

## 1.3.7 — 2026-12-04

- **Performance.** Frame interpolation now reaches the rate you set. At 120 Hz the display ran at about 69 fps on a still scene, because a frame with nothing to blend was skipped instead of shown again, and the frame pacer's sleep timer was too coarse to fit a second frame into the gap. It now holds a steady 119.5 fps, with frames evenly spaced about 8.4 ms apart. Every rate now reaches the one you set, including rates that aren't a whole multiple of the game's 59.73 fps: 144, 165, 170 and 240 Hz give 144, 165, 170 and 240 presents a second instead of being stuck near 120 (each game frame gets two or three presents, alternating so the average is exact). **Display refresh** in the launcher now presents at your monitor's refresh rate instead of always 120, and the in-game menu has the same choice. Running the game also takes about 45% less CPU, 3.7 ms per frame instead of 6.7 ms. Mod-function hooks are checked with a lookup table instead of a search on every instruction, simple arithmetic, branch and single load/store instructions skip a full CPU-state copy, the decoded-instruction cache is four times larger, the **Skip new-game intro** option only checks the one address it watches, and windowed play runs guest instructions in bursts between frames instead of going through the whole main loop after each one. The game itself runs exactly as before: the emulated state matches the previous build bit for bit.
- **Custom Sprites → Suit colours** has a **Copy colours from...** menu that puts another suit's colours on the selected suit in one step, for example the Varia Suit's colours on the Fusion Suit. It offers each other suit's cartridge colours, and your own edited colours for any suit you've changed.

## 1.3.6 — 2026-12-04

- The launcher's main screen is redrawn as the game's **status screen**. The header is a silver frame with a **NAVIGATION LINK** title plate, **L SETTINGS** and **ASSIST TOOLS R** shoulder tabs (the update button is a gold tab beside Settings) and four green counters: **ROM** (region), **TYPE** (Retail, Randomizer, Debug and so on), **MUSIC** and **SPRITES** (each simply *Custom* or *Original*). Below it, cyan list boxes (ROM, Controller, Customize, ROM Info) are wired into a magenta pod holding a new pixel-art cartridge with the Metroid Fusion label, with the ROM status under it. Adam, the version and NETPLAY/PLAY sit in the footer, all lettered in the game's own font. The whole screen works with a controller: the d-pad moves between rows, tabs and buttons (the selected row turns pink and a white cursor points at it), A selects, and **L**/**R** open Settings and Assist Tools. It scales in whole pixels to fit the window, with the floor drawn as dark grey squares on a dark blue grid, the shoulder tabs in the window's top corners, and the footer spanning the full width (version and Adam at the left, NETPLAY and PLAY at the right).
- **Settings** and **Assist Tools** use the same status-screen frame. On Settings the green counters are the categories (**Display**, **Audio**, **System**, **Hotkeys**, each showing a summary such as the aspect ratio or volume); the selected one opens its list, and an **INFO** box explains the highlighted row, with a picture of the game window to scale on your screen for Window scale. Choices change with left/right (◀ value ▶), switches read ON/OFF, volume is an energy-tank bar, and hotkeys are key caps; **DEFAULTS** sits beside NETPLAY. Assist Tools shows the on/off switch and the fast-forward speed as tanks, a Controls list with each action's key and controller button as caps, and an explanation underneath. **L**/**R** move between Settings, the main screen and Assist Tools, **B** (or Esc) goes back, and LT/RT switch Settings categories. Games whose settings need controls the list can't show (shader browser, HD packs, audio devices and similar) keep the previous Settings page. The version number stays in the bottom-left corner on these pages too, and on every status-screen page the controller's **Start** button presses PLAY (the PLAY button shows a Start-button icon).
- Settings no longer has **Window scale** or **Screen model**. The game window opens at 6x (1440×960), stepping down only when that would not fit the screen, and resizes freely; colours are always the game's own (the former Raw model). **View mode** is now called **Aspect ratio**.
- New ROM option **Roaming SA-X** (off by default, made for randomizer runs). The SA-X wanders the station and turns up in random rooms; walking into its room plays the SA-X appearance theme. If it spots you it gives chase with the chase music, waits a moment and blasts through the door after you, and keeps following from room to room. Lose it by getting far enough ahead or slipping through a couple of rooms before it catches up; it then goes elsewhere and leaves you alone for a while. It never appears on its own in boss, save, recharge or Navigation rooms (or any room with a story event), but it can follow you into them, except your ship's docking bay. Single player only; netplay is unaffected.
- New ROM option **Fast save loading** (off by default): move almost as soon as you spawn. After loading a file, starting a new game or continuing from a game over, Samus no longer stands waiting through the save-load glow, the ship's beam lowering her to the floor or the facing-the-screen pause; your first button press takes control. A new game's start in the docking bay goes from about 1.7 seconds before Samus can run to about 0.2 seconds. Single player only.
- New ROM option **Beta life bar** (off by default): the energy counter and tanks in the top-left corner are replaced by the life bar from Metroid Fusion's prerelease footage. A white-outlined green bar empties in proportion to the energy you have left, and a dark box under it reads your current energy (white) and maximum energy (green), up to 2099/2099. It is drawn in place of the game's own energy sprites, so it keeps the HUD's position, widescreen placement and fades, and works with randomizer and MARS-based ROMs and with custom sprite packs. Only the picture changes: energy, damage, the low-health alarm and save states are untouched. Single player only.
- The GAME card's **Options** menu is laid out in columns across a wide popup instead of one tall list, with shorter descriptions and a single "changes take effect on the next PLAY" note. In a small window only the option list scrolls, so Close stays in view. It now works with a controller: it opens with the first option selected, the D-pad moves between the options and Close, and B (or Esc) closes it.
- Custom Music/SFX: a replaced item-pickup (or other) jingle that is shorter than the original now brings the room music back as soon as it ends, instead of leaving silence for the rest of the original jingle's length (about 7 seconds for the item jingle).
- Fixed scrambled tiles at the far edges of widescreen and adaptive view while walking, in ROM hacks whose tilesets were saved by newer level editors (for example Data Pirate Station). Their tileset header failed a too-strict check, so the margins showed whatever was left in the game's tile ring instead of the room; the strip appeared on the side you walked toward. Also, when one background layer can't be matched to the room, only that layer falls back now, instead of every layer.
- Fixed rewind (and loading a save state) briefly showing a pillarboxed 4:3 frame with a cut-off HUD in widescreen or adaptive view, which made a held rewind flicker between aspect ratios.
- **Custom Music/SFX** now accepts MP3 (`.mp3`) files as well as OGG Vorbis (`.ogg`), for both songs and sound effects. The file picker shows both, and the format is detected from the file itself, so a mislabeled extension still plays. Paths with non-English characters now load too.
- **Custom Sprites** has a new **Suit colours** tab, a simple palette editor for the **Fusion Suit**, **Varia Suit**, **Gravity Suit** and **SA-X** colours. Three previews drawn from your ROM show Samus standing facing the screen with her arms at her sides (as on a save station or after loading), facing right, and curled up as the **Morph Ball**. Click one of the 15 colour swatches to change it with a colour picker (snapped to the colours the Game Boy Advance can show); pointing at a swatch makes every pixel that uses it blink in the previews. **Reset suit** restores the cartridge colours, **Undo changes** returns to the last saved colours, and **Save colours** writes them into `samus.mfs`, keeping any installed sprite pack's tiles. Colours left at the cartridge default aren't stored, and saving with every suit at its default removes a colours-only `samus.mfs`. The previous pack controls moved to a **Sprite pack** tab. Custom colours (and sprite-pack palettes) now fade with the screen when you pause, go through a door or use a navigation room, instead of flashing back to the stock suit during the fade. Save-station and damage flashes keep the cartridge colours.
- Online co-op lobbies now tell you exactly what differs before the match starts. Each launcher sends its ROM file's SHA-1 and its game build to the lobby, and the lobby shows which player has a different game version or a different `.gba` file (with both checksums), instead of a generic "you need the same ROM" failure after starting.

## 1.3.5 — 2026-12-03

- Unified the online co-op build identity across all clients so everyone on the latest launcher update can connect together cleanly.

## 1.3.4 — 2026-12-02

- Added **Custom Sprites** under **Custom Music/SFX** in Controller Settings. It installs `MFS1`/`MFS2`/`MFS3` Samus packs or builds one from a 1x-4x BMP/PNG tile atlas plus `palettes.txt`.
- **Atlas from ROM** decodes the cartridge tiles into an editable 2x sheet, writes a tile-range guide, and prefills the Fusion, Varia, Gravity and SA-X palette banks. A blank-atlas template is also available.
- Partial magenta tiles now work: magenta pixels are transparent, so artists can paint over only part of a tile.
- Fixed custom music only replacing the title theme. The item, save and message-popup jingles (and any song started on the game's second music player) are now detected and replaced. Short jingle replacements play once instead of looping, the cartridge song stays muted when the game restarts a replaced song, replacements follow the game's fade-outs and lowered dialogue volume, and songs are decoded in the background so starting one no longer stalls the game.
- **Custom Music** is now **Custom Music/SFX**. All 659 usable songs and sound effects can be replaced, split into Music and Sound Effects tabs and grouped into categories (Sector Music, Main Deck & Station, Boss Music, SA-X, Events & Missions, Jingles & Fanfares, Ambience, Title & Story, Samus, Weapons & Explosions, Enemies & Creatures, Bosses, X Parasites, Station Devices, Environment, Voice Announcements, Menus & Dialogue, Cutscenes and more), with a category filter, `#id` search and a replaced count per tab.
- Previously unnamed tracks now have descriptive names (for example *Appearance Jingle (Loading a Save)*, *Tension Before a Confrontation*, *Rumble / Quake Ambience*, *Suit Recovery Sting*, *Title Intro (Space View)*), and the cartridge's leftover placeholder loops are labeled as such. Sound effect names come from the game's own sound constants and the code that plays them.
- Replacements now track each of the game's eight sound players: a replacement restarts when the game retriggers the sound (rapid fire), loops only when the original loops, and fades out when a looping sound stops. **Play** on an original sound effect previews it straight from the cartridge.
- The Custom Music/SFX window can be moved and resized (drag an edge or the corner grip), remembers its size while the launcher is open, and has **Maximize**/**Restore** (or double-click the title bar) to fill the launcher window. The search box stretches with the window, and the song/replacement columns can be resized.
- The Fusion Debug ROM is now shown as **Debug ROM** in the launcher instead of being labeled a randomizer. Other USA-layout images (for example a padded dump) show as **USA-compatible ROM**.
- The controller page's **Assist Shortcuts** list only shows controller buttons for Rewind and Fast-forward. Their keyboard keys are still set on the **Assist Tools** page.
- The app icon now has a transparent background: just the yellow X, without the dark rounded square.
- Hovering over Zack (once unlocked) shows a small speech bubble with the credits. He is bigger (as tall as the footer, up to the divider) and now stands on the bottom edge of the launcher, a little further from NETPLAY.
- New **Navigation Room** launcher theme in the style of the B.S.L. station computers: a navy background with a faint cyan grid, cut-corner panels and buttons outlined in cyan, cyan section headings with a yellow marker, and a yellow-to-orange **PLAY** button. The header shows a station tagline instead of the logo and X, naming the current page (for example *B.S.L. RESEARCH STATION // SETTINGS*; *NAVIGATION LINK* on the main screen), the ROM card shows a Game Boy Advance-shaped Metroid Fusion cartridge (with "???" on the label until a known Metroid Fusion ROM is selected: the USA release, a MARS randomizer or a co-op layout ROM), and a new **Customize** panel opens Custom Music/SFX and Custom Sprites directly. Adam's line at the bottom left ("Launch when ready, Lady.") appears in a navigation-room message box with the purple eye, typed out in the game's own dialogue font, read from your ROM when it is a recognized Metroid Fusion ROM. Once Zack shows up, Adam asks "Who is that??", and on the Settings, Controller and Assist Tools pages, or while the ROM **Options**, **Custom Music/SFX** or **Custom Sprites** window is open, he asks "Any objections, Lady?". The version number is larger and easier to read. With a recognized ROM selected, all launcher text (buttons, headings, the header tagline and labels) uses the game's own font as well; without one it falls back to Rajdhani and Share Tech Mono (both SIL Open Font License). The in-game menu uses the same colors.

## 1.3.3 — 2026-11-30

- Fixed the online lobby’s Max Players selector so hosts can choose 2, 3, or 4 players.

## 1.3.2 — 2026-11-28

- Added high-resolution Samus sprite packs (`MFS2` 2×–4× tiles and `MFS3` full-body unbounded 2×–4× sprites) alongside full `MFS1` (1×) compatibility, including `--scale 2..4`, `--downscale-1x`, and `--frames` in `tools/samus/samus_sheets.py`, automatic 1× downsampling fallback, hardware-accurate foreground occlusion/blending/widescreen compositing, sticky VBlank-DMA tile/OAM matching, and hi-res co-op teammate rendering.
- Simplified Display settings to expose Window Scale only (removing the Scale2x/3x/4x internal-resolution upscaling toggle from the launcher and in-game Graphics menu so native 1× GBA rendering stays crisp at any window scale).

## 1.3.1 — 2026-11-28

- Added custom Samus sprite sheets and palettes for gameplay animations in the USA, compatible debug and MARS randomizer ROMs.
- Each co-op player can bring their own Samus artwork. Packs are shared through the lobby before play and do not affect saves or rollback.
- Included a blank sprite sheet template generator and pack builder.

## 1.3.0 — 2026-11-27

- Loads your GBA ROM at runtime. Existing ROM selections, saves and settings stay in place when you update.
- Supports the original USA ROM and compatible debug and MARS randomizer builds in online co-op. Everyone in the room needs the same ROM and launcher version.

- Stopped rendering co-op frames twice after switching from widescreen to native width, including when an adaptive window narrows to 3:2.
- Reduced widescreen co-op CPU use by reusing native background samples for the center of the frame.
- Reduced hybrid co-op CPU use during play and rollback by skipping redundant checks at the end of an instruction batch.
- Sped up co-op snapshot saves and restores by copying EEPROM buffers in one operation.
- Gave local co-op frames priority when a newly arrived rollback correction could run past their deadline.
- Kept local co-op frames responsive when a two-frame rollback is already in progress.
- Reduced rendering CPU use by skipping backgrounds hidden for a whole scanline and reusing window settings across uniform rows.
- Reduced audio mixing CPU use in co-op by reusing Direct Sound channel gains and grouping playback bookkeeping during rollback.
- Reduced rollback snapshot work by copying register arrays in bulk and writing link state directly into the save buffer.
- Reduced repeated instruction decoding when co-op players run different ARM or Thumb code at nearby addresses.
- Co-op leaves extra room for local frames after rollback runs late and gives corrections more time as unconfirmed inputs build up.
- Reduced interpreter CPU use during hybrid play and co-op rollback by sharing the ARM status word directly with the recompiled runtime.
- Reduced interpreter work during co-op by reusing checked ARM and Thumb instructions from RAM and ordinary cartridge reads.
- Reduced CPU work in GBA timers and reused sample-boundary calculations when both Direct Sound channels share a timer.
- Reduced native and widescreen sprite rendering work by clipping off-screen columns before sampling them.
- Reduced co-op interpreter work by skipping inactive ARM register copies when the instruction only uses the active registers.
- Reduced native and widescreen rendering work on scanlines with no eligible alpha blend targets.
- Reused emulator buffers when starting a co-op rollback, reducing allocation work while the local timeline is parked.
- Reduced co-op CPU use by keeping controller polling inside safe instruction batches.
- Reduced wireless-link CPU use by sharing the next radio deadline across consoles.
- Reused the blended frame texture across extra display refreshes between game frames.
- Reduced internal scaling work when matching neighboring scanlines let the renderer duplicate a row directly.
- Sped up 2x through 4x internal scaling by packing pixels before upscaling on compatible renderers.
- Reduced 3x internal scaling work by duplicating whole scanlines and applying corner corrections only where needed.
- Skipped redundant background clears when an opaque game frame fills a software-rendered window.
- Drew backdrop-only scanlines directly, including native rows hidden by display windows.
- Reduced the CPU work needed to sample affine and bitmap backgrounds.
- Reduced the CPU cost of alpha blending, brightness effects, and final color conversion. Skipped second-layer tracking on scanlines that cannot blend.
- Rendered native tiled backgrounds in priority order so covered pixels can be skipped while keeping the second layer needed for alpha blending.
- Skipped transparent texels before compositing native background tiles, reducing the cost of sparse alpha scenes.
- Grouped wrapped widescreen margin tiles and skipped transparent texels when compositing widescreen tile spans.
- Reduced CPU time for native and widescreen sprite rendering by reusing tile addresses across adjacent pixels.
- Reduced co-op interpreter CPU use by reusing decoded memory instructions after checking that the transfer cannot invoke a callback.
- Reduced co-op interpreter overhead by moving interrupt callback setup off the ordinary instruction path.
- Reduced repeated instruction decoding in co-op by giving ARM and Thumb code separate cache banks.
- Reduced co-op interpreter CPU use by reusing cached instruction safety classifications and checking live memory addresses on each access.
- Reduced co-op interpreter CPU use by copying only the registers used by common Thumb arithmetic and memory instructions.
- Reduced interpreter CPU work in hybrid play and co-op replay by skipping the diagnostic trace check on ordinary memory reads.
- Reduced co-op CPU work while drawing ahead during a rollback by skipping remote input rows that have yet to arrive.
- Reduced co-op interpreter CPU use by advancing the program counter directly after common Thumb instructions.
- Reduced co-op replay CPU work by copying back fewer registers after common ARM instructions.
- Reduced co-op instruction checks by deciding whether to reuse a decode when fetching the opcode.
- Skipped a redundant BIOS-prefetch check when co-op reuses a decoded instruction from RAM or ROM.
- Reduced co-op interpreter CPU work by copying fewer input registers for simple ARM loads and stores and skipping unused timing diagnostic writes.
- Sped up co-op simulation and replay by running checked ARM and Thumb arithmetic directly on the live registers.
- Reduced CPU work in solo and co-op by simplifying how the interpreter selects arithmetic and logic operations.
- Reduced co-op interpreter work by skipping condition evaluation for unconditional arithmetic and logic.
- Reduced co-op interpreter overhead when checked loads read working RAM.
- Reduced co-op CPU work by running checked loads and stores directly on the active registers.
- Reduced CPU work when checking instructions for co-op execution.
- Reduced ARM and Thumb instruction fetch overhead in co-op.

## 1.2.26 — 2026-11-27

- Reduced native and widescreen rendering CPU use with smaller scanline pixel buffers.
- Reduced co-op frame spikes on busy CPUs by leaving more time before the next local frame when replaying late inputs.
- Aligned co-op startup more closely so guests spend less time predicting inputs from players who are still loading.
- Reduced Save and Leave CPU work by replaying the final frames only as their real inputs arrive.

## 1.2.25 — 2026-11-27

- Reduced CPU use in native and widescreen rendering by skipping redundant scanline buffer initialization.
- Fixed a co-op freeze when a delayed controller input fell outside the recent retransmission window.
- Used native code for verified instructions copied into RAM during hybrid co-op, with interpreter fallback for changed instructions.
- Reduced CPU work when looking up GBA memory access timing.

## 1.2.24 — 2026-11-27

- Reduced CPU work when saving and restoring online co-op rollback snapshots.
- Reserved time for local co-op frames when late inputs need to be replayed.
- Reduced native-resolution rendering work by skipping fully transparent background tile rows.
- Reduced widescreen CPU work by reusing background tiles and converting only the final pixel to display color.
- Reduced widescreen room-map lookups by reusing tile entries across margin pixels.
- Reduced widescreen window masking and black-margin drawing work.
- Reduced widescreen sprite work by skipping sprites outside the current scanline.

## 1.2.23 — 2026-11-27

- Reduced online co-op memory use by sizing rollback history to the prediction window.
- Fixed a co-op Save and Leave timeout when late input arrived after a player had already simulated past the agreed save frame.
- Reduced repeated rollback work in three- and four-player co-op when one player's input arrives later than the others.
- Co-op now schedules Save and Leave as soon as the request is confirmed, including during rollback.

## 1.2.22 — 2026-11-27

- Reduced interpreter CPU work for instructions that load or store several registers at once.
- Reduced co-op CPU work by letting the release compiler optimize calls between the interpreter, scheduler, and emulated devices.
- Smoothed co-op frame spacing after CPU hitches by limiting how quickly delayed frames catch up.

## 1.2.21 — 2026-11-27

- Reduced co-op CPU work by looking up common Thumb instruction checks in a small table.
- Reduced graphics timing overhead by advancing the display clock in batches.
- Reduced co-op CPU work by reusing the decoded ARM instruction when running code from internal RAM.
- Reduced interpreter CPU work by copying register arrays in bulk.
- Reduced sprite rendering CPU work by skipping off-screen rows and simplifying pixel sampling.

## 1.2.20 — 2026-11-27

- Reduced co-op frame overhead by keeping both rollback timelines in memory and switching between them without round-tripping through save states.
- Sped up startup by scanning for the optional shadow audio mixer only when enabled.
- Reduced native rendering work by converting the final pixel to RGB after compositing.
- Reduced native renderer CPU use by decoding each background tile once per scanline and sharing window masks across layers.
- Reduced CPU work in co-op by speeding up the scheduler's guest instruction and memory checks.
- Reduced CPU cost for hybrid ROMs by making cached ARM and Thumb instruction lookups cheaper.
- Kept local co-op frames moving through shorter rollbacks and grouped late remote inputs to reduce repeated corrections.
- Reduced guest memory access CPU cost by inlining address mapping and checking cartridge devices only at their mapped addresses.
- Reduced co-op scheduler CPU work by inlining interrupt status and dispatch suspension checks.
- Reduced CPU work when checking whether hybrid ROM instructions can run as native code.
- Reduced copies and register initialization for interpreted instructions in hybrid ROMs.
- Reduced co-op CPU spikes by deferring speculative replays when the prediction window is full and remote input is still missing.
- Smoothed co-op frame pacing when one player falls behind and restored the normal frame rate as the session catches up.

## 1.2.19 — 2026-11-26

- Reduced co-op startup work by skipping rollback for guest button changes on shared menus and keeping interpolation within the real frame deadline.

## 1.2.18 — 2026-11-26

- Reduced the CPU cost of replaying late co-op inputs. New controls are sent before older input repairs, and a fast connection no longer ends retransmission while another player is still missing inputs or shared save data.
- Reduced CPU switching in co-op when another console is halted and waiting for a hardware event.
- Co-op keeps sampling controls and presenting frames during deeper rollback while the corrected simulation catches up. Save and leave stops each player at the agreed shared save frame.
- Reduced repeated native dispatch lookups and CPU switching when running modified ROMs in co-op.

## 1.2.17 — 2026-11-26

- Replaced Sleep in the pause menu with Quit. Sleep froze the game permanently and played loud noise. On the original USA ROM, the L button now reads QUIT, and choosing Yes closes the game like closing the window; progress since your last save is not kept, as before.
- In online co-op, Quit works like Esc → Save and leave: the shared game is saved and the session ends for everyone, and the same host can resume it later.
- ROMs that change the pause menu, such as MARS / Randovania seeds with Warp, are left exactly as they are.

## 1.2.16 — 2026-11-26

- Fixed the real cause of the audio pop on every room transition and every time the pause menu opens or closes. The fast BIOS path billed each long decompression as one block of time, so several of the sound driver's DMA interrupts merged into one. The driver counts those interrupts to rewind its sound buffer, so it lost count, and the right-channel stream ran off the end of the buffer and played unrelated memory for a frame. Interrupts are now delivered during these calls, as on real hardware. A sweep of 19 room loads with pause cycles went from 162 corrupted audio frames to 0.
- Removed the 1.2.14/1.2.15 output smoothing filters. They only softened the pop and also dulled loud, normal sound.

## 1.2.15 — 2026-11-26

- Added a second slew guard after the resampler/DRC stage. The default Windows audio path still produced an audible 7,099-step room-transition transient even after guest-side smoothing; the delivered bridge output is now limited to 4,062.
- Guest mixer state remains bit-identical, and the direct output path remains limited to 7,680.

## 1.2.14 — 2026-11-26

- Fixed the brief click/pop during solo room transitions. A host-only DAC slew limiter now smooths abrupt full-scale DirectSound effect starts without changing guest mixer state, timing, saves or netplay.
- Captured the same deterministic door transition before and after: the largest host-output step dropped from 30,336 to 7,680 in direct mode and from 21,954 to 7,099 through the default audio bridge.

## 1.2.13 — 2026-11-26

- Fixed the widescreen back layer not being drawn in margins. Stock Fusion gives BG3 priority 3; authentication had incorrectly rejected odd priorities, leaving black side borders and empty gaps.
- Room transitions now rebuild margins from the current room every frame instead of reusing the previous room's maps. Fade-out, door tunnel and fade-in stay wide without black borders or stale background tiles.
- Pause fades and mid-transition save-state restores remain wide; menus and unknown layouts still pillarbox.
- Water/fog BG0 layers using a smaller live hardware ring now wrap correctly in margins instead of disappearing.
- Docked HUD sprites are cropped to columns the native 240px screen could show, removing the white minimap edge line.
- Adaptive view is capped at 304px so rooms never repeat a stretched edge column.

## 1.2.12 — 2026-11-26

- Fixed a stray off-screen Samus/OAM fragment appearing in the top-right corner. Margin passthrough now applies only to sprites that cross a native viewport edge.
- Known room-map edges now continue into widescreen margins instead of exposing the backdrop through missing border tiles.
- Room transitions hold the last authorized wide scene while the next room loads, removing transient left/right black bars. Saves, rollback restores, pauses, cutscenes and unknown layouts still fail closed.
- Added regression coverage for off-screen OAM fragments, room-edge fill and transient scene holding.

## 1.2.11 — 2026-11-26

- Fixed enemies and bullets disappearing in widescreen margins. Authorized gameplay now lets ordinary OBJ pixels pass Fusion's native room-window mask while unsupported scenes still fail closed.
- Kept the selected widescreen surface stable through netplay room loads, rollback restores and incomplete mirror frames; native fallback frames are centered instead of temporarily shrinking to 240×160.
- Added **Adaptive / Stretch to window** beside **Native** and **16:9 fixed** in the launcher, solo settings and netplay display controls. Fixed 16:9 remains 284×160; adaptive follows the live window aspect up to the authored renderer limit.
- Repositioned Fusion's validated health, ammo, blinking icon and minimap OAM groups toward the widescreen edges. Native rendering, guest OAM and netplay state are unchanged.
- Fog/steam and other authenticated raw/LZ77 BG0/BG3 maps now wrap immediately in widescreen. A bad raw layer is suppressed on its own instead of pillarboxing the whole room.
- Co-op remote players, projectiles and minimap labels now follow the mirror's explicit per-side clip policy, including after rollback.

## 1.2.10 — 2026-11-25

- Fixed live 16:9 switching cropping or stretching the picture on maximized windows. Native and widescreen modes now change the SDL logical layout cleanly without relaunching.
- Added the widescreen control to the launcher's Display settings: **Aspect ratio** cycles between **Native** and **16:9 fixed**.

## 1.2.9 — 2026-11-25

- Added true 16:9 widescreen for the stock USA ROM, Fusion Debug, and verified MARS/Randovania layouts. The renderer authors 22 extra room pixels on each side from the live decompressed room maps instead of stretching the picture.
- The native 240×160 center, camera, game speed, saves and netplay simulation stay unchanged. Menus, unsupported effect rooms and unverified ROM layouts pillarbox automatically.
- Widescreen works in solo play and two- to four-player online co-op. Native and widescreen players can share a match with identical checkpoints.

## 1.2.8 — 2026-11-25

- Pressing Esc (or Guide / right-stick click on a controller) during online multiplayer now opens the in-game settings overlay instead of closing the game. Includes live graphics, audio, controller layout, frame interpolation, and Save and leave controls while keeping the match running.
- Fixed sprite edge texture artifacts on remote players when moving and jumping by building Samus's tile sheet and palette directly from the current frame's graphics descriptors instead of 1-frame-stale OBJ VRAM.
- Fixed Player 2–4 color palettes: Player 1 keeps authentic Samus colors, and Players 2–4 use clean luminance-preserving hue shifts that keep black sprite outlines and highlights crisp.
- Lower-latency online play: enabled 0-frame immediate local input rollback for 3- and 4-player rooms (matching 2-player), eliminated per-rollback session heap allocations by reusing the staging buffer, shortened remote correction wait windows, and batched rollback replay ticks.

## 1.2.7 — 2026-11-25

- Online co-op now seats two to four players. The host picks the room size, at least two players must join, and everyone must be ready before the host starts.
- The lobby relay and launcher seat table handle four players. Each player keeps their own controller and camera.
- Shared story progress, pickups, map tiles, broken blocks, enemies and save stations now follow every seated player, not just a pair.
- Save and leave waits for all seated players to confirm the same checkpoint before the shared campaign is written.

## 1.2.6 — 2026-11-25

- Lobby tokens refresh automatically after a site restart or deploy, so an open launcher can rejoin without signing out.
- Idle started rooms release their relay port after 30 minutes without traffic.
- Guests no longer re-ready themselves after the player clears Ready.
- A/B swap now still works after a custom controller remap.
- Alt+Enter reaches the fullscreen hotkey again while the menu is closed.
- Drag the edges or corners of the game window in solo play and co-op. The picture keeps its original aspect ratio.
- Modified ROMs use native code for more unchanged Thumb instructions, including stack transfers and arithmetic. Co-op also supports the verified Fusion Debug build and compatible expanded MARS ROMs.
- Co-op uses stock native dispatch for verified USA ROMs with only title, header-checksum or padding changes.
- Co-op spends less time replaying late inputs and writes confirmed campaign autosaves in the background.

## 1.2.5 — 2026-11-25

- Co-op applies each player's local controls immediately and rolls back locally when remote input arrives late.
- Removed synchronous lobby requests from gameplay to prevent recurring freezes.
- Keep the agreed save-and-leave frame available even when confirmation arrives late.

## 1.2.4 — 2026-11-24

- Added co-op for supported MARS and Randovania Metroid Fusion seeds. Both players need the same patched USA ROM. Pickups, upgrades and story flags are shared, and each seed has its own campaign save.
- Send freshly sampled online inputs immediately while throttling repeat packets.
- Compress shared campaign transfers to shorten the wait when resuming a lobby.

## 1.2.3 — 2026-11-24

- Shortened online rollback hitches by reusing the loaded cartridge instead of rescanning the ROM on each correction.
- Added redundancy and bounded retries for rollback control packets so lost packets recover sooner.
- Reduced per-frame snapshot work by sharing the serialized state between the frame digest and the rollback buffer.
- Fixed a lobby startup stall when the last acknowledgement of a shared save transfer gets lost.

## 1.2.2 — 2026-11-24

- Smoother online play. Each client draws only its own screen, skips drawing replayed rollback frames, and keeps smaller snapshots for recovery.
- The pause map shows your teammate as 1 or 2, even in another room. It names their area when they are on a different deck. Nearby teammates also appear on the HUD minimap.
- The agreed save-and-leave boundary stays available if packet loss delays confirmation.

## 1.2.1 — 2026-11-24

- Two-player campaign co-op lets you see each other and damage the same enemies in a shared room, or explore separate rooms. Abilities and tank upgrades are shared.
- Either player can use a save station to save the shared campaign while both keep playing. Starting another lobby from the same host resumes both players in their saved rooms.
- Shift+F1 saves both players together and leaves the session.
- The in-game Continue option can load a save made by either player.
- Shared story progress, security clearance, explored map tiles and permanently broken blocks now follow both players across rooms and saved sessions.

## 1.2.0 — 2026-11-24

- Added a two-player campaign co-op preview. Players have independent controls and cameras, can take different doors, and see each other and their shots when they share a room.
- Shared enemies take damage from either player. Campaign abilities and tank upgrades are shared, with separate health and ammo use.
- The host chooses the starting cartridge file. Bring the original USA ROM and the same launcher build. Later bosses and story sequences are still being tested.

## 1.1.5 — 2026-11-24

- Online sessions send a much smaller startup snapshot and skip redundant CPU state copies while running.
- Fixed rollback pacing that could slow the game when the same missing input was checked repeatedly.
- Both players need version 1.1.5 to connect. Netplay emulates a GBA link cable, and the original Fusion campaign is single-player.

## 1.1.4 — 2026-11-24

- Guests in online lobbies now become ready automatically. The host can start once both players join.

## 1.1.3 — 2026-11-24

- Enable Skip new-game intro in the in-game System menu before starting a new file.
- Debug and modified ROMs default to hybrid solo play, using verified native code and interpreting the remaining instructions.

## 1.1.2 — 2026-11-24

- Select debug builds and modified GBA ROMs using Browse For ROM. Alternate cartridges run in solo compatibility mode and keep separate saves and save states.
- Restored the GBA sprite mosaic effect used by enemy spawn and death animations.

## 1.1.1 — 2026-11-24

- Online hosting uses the uwucammie relay without asking for an IP address or local port.
- In-game display, graphics and audio settings are saved as you change them.
- Remap gamepad buttons, sticks and triggers in the launcher, or reset to the defaults.
- Press F or enable Show FPS in the Display menu to see real game FPS and total display FPS.
- Improved frame pacing and audio buffering, with headroom to reduce clipping.
- New installs default to native resolution with interpolation off. Existing graphics settings are kept.

## 1.1.0 — 2026-11-24

- The launcher now updates the game for you: when a new version is out, an Update button appears next to Settings, with these notes and a one-click install.
- In-game settings menu: press Esc, the controller's Home/Guide button, or click the right stick. It covers display, graphics, audio, save states and controller layout.
- New graphics options in game: screen model (GBA LCD colors), internal resolution and frame interpolation can be changed live.
- Fixed 2x, 3x and 4x internal resolution drawing the game squashed into the top of the window. 2x is the default, so this affected most players.
- Every connected controller works at once, and pads can be plugged in or out mid-game.
- The launcher can be used with a controller: any button highlights PLAY, then press A.
- Fixed Start not highlighting PLAY in the launcher.
- Controller remapping and an A/B swap (Nintendo button positions) through gamepad.ini or the in-game Controls page.
- The launcher's stick deadzone slider now applies in game.
- Fullscreen is always borderless.
- The mouse pointer resting over the in-game menu no longer fights controller navigation.
- Removed leftover launcher artwork from another console.

## 1.0.0 — 2026-11-24

- First release: native Windows build with launcher, 1x–4x internal resolution, frame interpolation, save states and two-player link-cable netplay through uwucammie.com.
