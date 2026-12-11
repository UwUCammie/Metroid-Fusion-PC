# Metroid Fusion PC — Samus Skin Pack Format (`MFS1` / `MFS2` / `MFS3` / `MFS4`)

`samus.mfs` overrides Samus's 4bpp sprite tiles and RGB555 palette banks at presentation time without modifying the GBA ROM, guest RAM, or save states.

## Versions

### `MFS1` (1× native GBA resolution)
- **Header (4 bytes):** ASCII `"MFS1"`
- **Records:** sequence of fixed 36-byte records (`4-byte little-endian key` + `32-byte payload`)
- **Tile payload:** 32 bytes (`8×8` 4bpp GBA tile, 2 pixels per byte, low nibble first; index `0` is transparent)
- **Palette payload:** 32 bytes (16 little-endian RGB555 words, bit 15 must be `0`)

### `MFS2` (Multi-resolution `1×–4×`)
- **Header (8 bytes):**
  - Bytes `0..3`: ASCII `"MFS2"`
  - Byte `4`: `scale` (`1`, `2`, `3`, or `4`; tile resolution is `(8 * scale) × (8 * scale)`)
  - Bytes `5..7`: reserved, must be `0x00, 0x00, 0x00`
- **Records:** variable-length records (`4-byte little-endian key` + payload):
  - **Graphics tile** (`(key & 0x80000000) == 0`): `32 * scale * scale` bytes (4bpp row-major, `4 * scale` bytes per row, low nibble = even pixel, high nibble = odd pixel)
  - **Palette bank** (`(key & 0x80000000) != 0`): 32 bytes (16 little-endian RGB555 words, bit 15 must be `0`)

### `MFS3` (Multi-resolution `1×–4×` with full-body unbounded frame overrides)
- **Header (8 bytes):**
  - Bytes `0..3`: ASCII `"MFS3"`
  - Byte `4`: `scale` (`1`, `2`, `3`, or `4`)
  - Byte `5`: reserved, must be `0x00`
  - Bytes `6..7`: little-endian `uint16` `sprite_count`
- **Full-Body Sprites:** `sprite_count` records, each:
  - `uint16 width`, `uint16 height` (in `scale` pixels, max `256×256`)
  - `ceil(width / 2) * height` bytes of 4bpp row-major pixel data (low nibble = even pixel)
- **Frame Bindings:** `uint32 binding_count`, then `binding_count` records sorted strictly ascending by `oam_rom_offset`:
  - `uint32 oam_rom_offset` (must be `0x280000..0x31ffff`, even)
  - `uint16 sprite_id` (index into the sprite list)
  - `int16 offset_x`, `int16 offset_y` (in `scale` pixels relative to Samus's anchor)
  - `uint8 flags` (bit 0 = horizontal flip, bit 1 = vertical flip)
  - `uint8 replace_tile_end` (`1..128`; the full-body renderer blanks/replaces this many body tiles)
- **Tile & Palette Records:** the remaining bytes are `MFS2`-format records (tile and palette overrides) used for Morph Ball, Screw Attack, Arm Cannon, palettes, and fallback. `MFS3` renders Samus's body without GBA tile-grid cropping while keeping the real GBA Arm Cannon OAM layer intact.

### `MFS4` (`MFS3` with per-pose bindings and arm-cannon hiding)
Identical to `MFS3` (header magic `"MFS4"`) except each frame binding is 20 bytes:
  - `uint32 oam_rom_offset` (as `MFS3`)
  - `uint32 body_gfx_rom_offset`, `uint32 legs_gfx_rom_offset`: the ROM offsets the game streams Samus's body and legs tiles from for this frame (`gSamusGraphicsInfo` +0x04 and +0x14). Each is `0` (match any) or `0x280000..0x31ffff`. Many animations share one OAM layout but use different art, so these tell those poses apart.
  - `uint16 sprite_id`, `int16 offset_x`, `int16 offset_y`, `uint8 flags`, `uint8 replace_tile_end` (as `MFS3`)

Bindings are sorted strictly ascending by the tuple `(oam, body, legs, armed)`, where `armed` is flags bit 4. Lookup tries `(oam, body, legs)`, then `(oam, body, 0)`, then `(oam, 0, 0)`; while missiles are armed (`gSamusData.weaponHighlighted` bit 0) each step prefers the armed binding over the plain one. `MFS4` flag bits:

- bit 2 (`4`): hide the arm cannon layer (OBJ tiles 64–79 and 96–111) while that frame is shown, for art that draws its own cannon.
- bit 3 (`8`): while missiles are armed, show the game's arm cannon (its open missile tip) over the art even if bit 2 is set. A fallback for frames with no armed art.
- bit 4 (`16`): armed variant. The binding is used instead of the plain binding with the same key while missiles are armed. It must follow that key's plain binding, if one exists.

Bits 5–7 must be zero. A pack holds at most 1024 sprites. `frames.json` bindings take optional `"body"`, `"legs"` (hex strings), `"hide_arm_cannon": true`, `"armed_cannon": true` and `"armed": true`; `samus_sheets.py` writes `MFS4` only when a binding uses them, `MFS3` otherwise.

## SA-X enemy (`sax.mfs`)
By default the SA-X enemy keeps its own vanilla sprite, whatever `samus.mfs` holds: a custom Samus pack never shows on the SA-X. The Sprites page (**Sprite for: SA-X**) offers two ways to change it:

- **Cartridge Samus look** (`config.ini` `[MetroidFusion]` `sax_cartridge_look = 1`) draws it as the cartridge Samus in the SA-X suit colours (bank `0x28dddc`): each SA-X frame is replaced by the matching base-game Samus frame (body, legs and arm cannon, read from the ROM).
- `sax.mfs` beside the EXE:

  - **Colours:** with the cartridge Samus look on (or a full-body pack installed), saving colours on the page writes the SA-X suit bank record (`0x28dddc`) into `sax.mfs`, applied to the Samus-style frames and faded with the game's own SA-X palette. The vanilla SA-X sprite keeps its own colours.
  - **Art:** **Install pack...** takes a full-body `MFS3`/`MFS4` pack, which is drawn whether or not the cartridge Samus look is on. Tile-only `MFS1`/`MFS2` packs are refused for the SA-X. Removing `sax.mfs` brings back the vanilla SA-X (or the cartridge Samus look, if it's on).

How a full-body SA-X pack's art is found:

- Each SA-X frame is looked up first as a binding keyed by the SA-X's own OAM frame (`oam`) and graphics (`body` = the frame's `pGraphics + 2`, `legs` = `0`), so a pack can draw SA-X frames directly.
- Otherwise the frame goes through a built-in pose map (`src/mf_sax_frames.inc`, generated from the decompilation) to the closest Samus frame (running, standing, aiming, spin jump and so on) and its arm cannon frame, and that frame's Samus binding is used. A mapped Samus binding is used only if it hides the arm cannon (flag bit 2) or is a morph-ball frame, because the SA-X's own cannon is hidden while the art is drawn. Otherwise the cartridge Samus frame shows.
- The SA-X poses with no Samus equivalent (the Restricted Lab cutscene, being covered by Metroids, transforming) keep the SA-X's own sprite.

## Validation Rules (Enforced by Both C++ Loader and Online Lobby Server)
- Maximum pack size: **4 MiB** (`4,194,304` bytes).
- File must end cleanly on a record boundary (non-empty packs with at least one record are required by local skin loading and the online lobby server).
- Keys must be **strictly ascending** (unique and sorted ascending by unsigned 32-bit `key`).
- **Graphics keys:** `offset = key`, `0x2b505a <= offset <= 0x2e4650 - 32`, even offset (`(offset - 0x2b505a) % 2 == 0`).
- **Palette keys:** `offset = key & 0x7fffffff`, `0x28dd7c <= offset <= 0x28f93c - 32`, 32-byte aligned (`(offset - 0x28dd7c) % 32 == 0`), bit 15 clear on all 16 words.
- **1× Fallback:** For `MFS2` packs with `scale > 1`, the engine automatically downsamples tiles to `8×8` (majority-vote with half-coverage opacity) so the native PPU framebuffer, frame dumps, pause/focus overlays, and fallback renderers always display the custom skin cleanly.

## Tooling
```bash
# Generate a 2x (16x16 per tile) editable sprite sheet and palettes.txt
python3 tools/samus/samus_sheets.py template work/ --scale 2

# Compile edited sheet + palettes (auto-detects scale 1..4 from BMP dimensions)
python3 tools/samus/samus_sheets.py compile work/samus.bmp --palettes work/palettes.txt -o samus.mfs

# Or author at 2x/3x/4x and downsample directly into a native 1x MFS1 pack
python3 tools/samus/samus_sheets.py compile work/samus.bmp --palettes work/palettes.txt --downscale-1x -o samus.mfs

# Compile a full-body MFS3/MFS4 pack from a frames.json manifest
python3 tools/samus/samus_sheets.py compile work/samus.bmp --palettes work/palettes.txt --frames work/frames.json -o samus.mfs
```

## Launcher workflow
Open **Controller Settings → Custom Sprites** (the button sits under
**Custom Music**).

- **Browse pack...** installs any `MFS1`/`MFS2`/`MFS3`/`MFS4` file as `samus.mfs`
  beside the EXE. The previous pack is kept as `samus.mfs.bak`.
- **Atlas from ROM...** decodes the cartridge tiles into a 2x `samus.bmp`,
  writes `palettes.txt` with the Fusion, Varia, Gravity and SA-X banks
  prefilled, and writes `tiles.txt` with the tile-range guide. Edit the tiles
  you want to change, then **Build samus.mfs**.
- **Create blank atlas...** does the same with a magenta sheet for artists who
  prefer to start from scratch.
- **Build samus.mfs** accepts a BMP, PNG or JPEG tile atlas at 1x–4x plus an optional
  `palettes.txt`. Magenta pixels/tiles keep the cartridge art; other pixels
  must be grayscale palette indices (`n * 17`, `n = 0..15`). Index 0 is
  transparent, so a partially painted tile can use magenta for transparent
  pixels.
- **Remove pack** restores the cartridge sprites and keeps a backup.
- **Save preview sheet** renders the page's preview poses (in the colours
  shown) side by side to `samus_preview.bmp` / `sax_preview.bmp` next to the
  EXE.
- **Import reference sheets...** builds an `MFS4` pack from a
  `samus_sprites` folder (`Samus_Fusion_Unique.png` +
  `samus_fusion_index.csv`). Frames are bound to cartridge OAM frames via
  `tools/samus/reference_bindings.tsv`, generated offline by
  `tools/samus/import_reference_frames.py` (render each cartridge frame
  from the ROM and match it against the reference crops). The reference
  art includes the arm cannon, so imported bindings hide the game's
  cannon layer; frames the matcher cannot align confidently keep the
  cartridge art. Palette banks for every suit are copied from the ROM.
- **Sprite for** switches the page between Samus (`samus.mfs`) and the SA-X
  enemy (`sax.mfs`, see above).

To author a full-body PNG sheet by hand instead, write a `frames.json`
manifest that binds each frame to a Samus OAM offset and compile it with
the `--frames` command above; the launcher can then install the resulting
`MFS3`/`MFS4` pack.
