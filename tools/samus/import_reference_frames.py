#!/usr/bin/env python3
"""Generate OAM frame bindings for the clean reference sprite sheets.

The sheets in `samus_sprites/` (Omegakyogre's reference assembly, cleaned
into per-frame crops with `samus_fusion_index.csv`) carry sheet coordinates
but no ROM offsets, so the launcher cannot turn them into a sprite pack on
its own. This tool bridges the gap on a development machine:

1. It renders every Samus body frame from the cartridge ROM (top/bottom
   graphics from tools/samus/layout.tsv + the OAM lists and animation
   tables of the metroidret/mf decomp's samus_graphics.c), compositing the
   body tiles through their OAM entries in VRAM 2D mapping. The arm cannon
   is a separate layer in game and is not rendered, matching how MFS3/MFS4
   full-body sprites are drawn under it.
2. It matches each rendered frame against the reference crops by shape and
   palette index, and records the placement that aligns the frame inside
   the reference crop.
3. It writes `reference_bindings.tsv`: one row per matched frame with the
   frame's OAM ROM offset, body/legs graphics pointers (the layout offsets
   the runtime keeps in gSamusGraphicsInfo), the reference frame id, and
   the sprite offset relative to Samus's anchor.

The launcher's "Import reference sheets" action consumes that table plus
the sheet PNG/CSV from a samus_sprites folder to build an MFS4 pack.
Frames that match poorly (shinespark poses with rotation/effects, frames
the reference assembly crops differently) are dropped by the index-match
threshold; in game they simply keep the cartridge art.

Requires: pillow, numpy (pip install pillow numpy).
"""
import argparse
import csv
import re
import struct
from collections import defaultdict
from pathlib import Path

import numpy as np
from PIL import Image

PALETTE_KEY = 0x80000000

# Reference swatch colours (Fusion suit order) mapped to ROM palette
# indices of the default Fusion bank (0x28dd7c). Index 0 entries are the
# transparent substitute and are never matched on colour.
SWATCH = [
    (156, 156, 156), (0, 0, 0), (248, 248, 0), (168, 168, 0), (72, 248, 160),
    (0, 160, 224), (56, 80, 168), (64, 24, 128), (248, 248, 248),
    (144, 200, 176), (64, 120, 96), (48, 40, 80), (232, 40, 0),
    (176, 32, 0), (112, 24, 0), (0, 248, 112),
]
SW_TO_ROM = [0, 1, 7, 12, 2, 3, 4, 5, 6, 13, 14, 15, 9, 8, 10, 11]

DIMS = {
    "OAM_DIMS_8x8": (8, 8), "OAM_DIMS_16x16": (16, 16),
    "OAM_DIMS_32x32": (32, 32), "OAM_DIMS_64x64": (64, 64),
    "OAM_DIMS_16x8": (16, 8), "OAM_DIMS_32x8": (32, 8),
    "OAM_DIMS_32x16": (32, 16), "OAM_DIMS_64x32": (64, 32),
    "OAM_DIMS_8x16": (8, 16), "OAM_DIMS_8x32": (8, 32),
    "OAM_DIMS_16x32": (16, 32), "OAM_DIMS_32x64": (32, 64),
}
FLIP = {"OAM_NO_FLIP": 0, "OAM_X_FLIP": 1, "OAM_Y_FLIP": 2, "OAM_XY_FLIP": 3}
SHAPES = {"8x8": 0, "16x16": 0, "32x32": 0, "64x64": 0, "16x8": 1,
          "32x8": 1, "32x16": 1, "64x32": 1, "8x16": 2, "8x32": 2,
          "16x32": 2, "32x64": 2}
SIZES = {"8x8": 0, "16x16": 1, "32x32": 2, "64x64": 3, "16x8": 0,
         "32x8": 1, "32x16": 2, "64x32": 3, "8x16": 0, "8x32": 1,
         "16x32": 2, "32x64": 3}


def num(text):
    try:
        return int(text.strip(), 0)
    except ValueError:
        return 0


def parse_decomp(text, rom):
    """Graphics assets, OAM lists (with ROM offsets) and animation frames."""
    layout = {}
    for line in Path(__file__).with_name("layout.tsv").read_text().splitlines():
        kind, addr, count, name = line.split("\t")
        if kind == "graphics":
            layout[name] = (int(addr, 16), int(count))

    gfx = {}
    gfx_pat = re.compile(
        r'static const u8 (sSamusGfx_\w+)\[SAMUS_GFX_SIZE\((\d+), (\d+)\)\]'
        r' = \{\s*(\d+), (\d+),\s*_INCBIN_U8\("([^"]+)"\)\s*\};', re.S)
    for m in gfx_pat.finditer(text):
        name, s1, s2, _h1, _h2, path = m.groups()
        key = path.split("data/samus/graphics/", 1)[-1][:-4]
        ln = key.replace("/", "_") + "_gfx"
        if ln not in layout:
            continue
        off, count = layout[ln]
        gfx[name] = (off, count, int(s1), int(s2))

    oam = {}
    oam_pat = re.compile(
        r'static const u16 (sSamusOam_\w+)\[OAM_DATA_SIZE\((\d+)\)\]'
        r' = \{(.*?)\n\};', re.S)
    for m in oam_pat.finditer(text):
        name, count, body = m.groups()
        raw = bytearray(struct.pack("<H", int(count)))
        entries = []
        for e in re.finditer(r'OAM_ENTRY(_MODE)?\(([^)]*)\)', body):
            args = [a.strip() for a in e.group(2).split(",")]
            x, y, dims, flip, tile, palette, priority = args[:7]
            mode = num(args[7]) if len(args) > 7 else 0
            entries.append(dict(x=num(x), y=num(y), w=DIMS[dims][0],
                                h=DIMS[dims][1], flip=FLIP[flip],
                                tile=num(tile)))
            shape_size = dims.replace("OAM_DIMS_", "")
            w0 = (SHAPES[shape_size] << 14) | (mode << 10) | (num(y) & 0xFF)
            w1 = (SIZES[shape_size] << 14) | (FLIP[flip] << 12) | (num(x) & 0x1FF)
            w2 = ((num(palette) & 0xF) << 12) | ((num(priority) & 3) << 10) \
                | (num(tile) & 0x3FF)
            raw += struct.pack("<HHH", w0, w1, w2)
        oam[name] = (entries, rom.find(bytes(raw)))

    anim = {}
    anim_pat = re.compile(
        r'const struct SamusAnimData (sSamusAnim_\w+)\[(\d+)\] = \{(.*?)\n\};',
        re.S)
    for m in anim_pat.finditer(text):
        name, _length, body = m.groups()
        if "SAMUS_ANIM_TERMINATOR" in body:
            body = body.split("SAMUS_ANIM_TERMINATOR")[0]
        frames = []
        for fm in re.finditer(r'\{([^{}]*)\}', body, re.S):
            fields = fm.group(1)

            def field(key, fields=fields):
                mm = re.search(r'\.' + key + r'\s*=\s*([^,\s]+)', fields)
                return mm.group(1) if mm else None

            top, bottom, oam_name = field("pTopGfx"), field("pBottomGfx"), \
                field("pOam")
            if top or bottom or oam_name:
                frames.append(dict(top=top, bottom=bottom, oam=oam_name))
        anim[name] = frames
    return gfx, oam, anim


def render_body(gfx, oam, rom, top_name, bot_name, oam_name):
    top_off, _tc, ts1, _ts2 = gfx[top_name]
    bot_off, _bc, bs1, _bs2 = gfx[bot_name]
    entries, oam_off = oam[oam_name]
    if oam_off < 0 or not entries:
        return None
    minx = min(e["x"] for e in entries)
    miny = min(e["y"] for e in entries)
    maxx = max(e["x"] + e["w"] for e in entries)
    maxy = max(e["y"] + e["h"] for e in entries)
    canvas = np.zeros((maxy - miny, maxx - minx), dtype=np.uint8)

    def tile_idx(off, t, x, y):
        b = rom[off + t * 32 + y * 4 + x // 2]
        return (b >> 4) if (x & 1) else (b & 0xF)

    for e in entries:
        ex, ey, w, h, flip, tile = e["x"], e["y"], e["w"], e["h"], \
            e["flip"], e["tile"]
        tw, th = w // 8, h // 8
        for cy in range(th):
            for cx in range(tw):
                sx = (tw - 1 - cx) if (flip & 1) else cx
                sy = (th - 1 - cy) if (flip & 2) else cy
                slot = tile + sy * 32 + sx  # VRAM 2D mapping
                if slot < 20:
                    base, t = top_off, slot
                elif slot < 32:
                    base, t = bot_off, slot - 20
                elif slot < 52:
                    base, t = top_off, slot - 32 + ts1
                elif slot < 64:
                    base, t = bot_off, slot - 52 + bs1
                else:
                    continue  # arm cannon layer (tiles 64+)
                for py in range(8):
                    for px in range(8):
                        idx = tile_idx(base, t, px, py)
                        if not idx:
                            continue
                        dx = ex - minx + cx * 8 + (px if not (flip & 1) else 7 - px)
                        dy = ey - miny + cy * 8 + (py if not (flip & 2) else 7 - py)
                        canvas[dy, dx] = idx
    ys, xs = np.nonzero(canvas)
    if len(xs) == 0:
        return None
    bx0, by0 = int(xs.min()), int(ys.min())
    return dict(grid=canvas[by0:int(ys.max()) + 1, bx0:int(xs.max()) + 1],
                oam_off=oam_off, body_off=top_off, legs_off=bot_off,
                extent=(minx, miny), trim=(bx0, by0))


def load_reference(sheet_dir):
    rows = list(csv.DictReader(open(sheet_dir / "samus_fusion_index.csv")))
    img = Image.open(sheet_dir / "Samus_Fusion_Unique.png").convert("RGBA")
    sw = np.array(SWATCH[1:], dtype=int)
    refs = []
    for f in rows:
        x, y, w, h = (int(f[k]) for k in
                      ("sheet_x", "sheet_y", "width", "height"))
        crop = np.array(img.crop((x, y, x + w, y + h)))
        alpha = crop[:, :, 3]
        colors = crop[:, :, :3].astype(int)
        grid = np.zeros((h, w), dtype=np.uint8)
        for i, c in enumerate(SWATCH):
            if i == 0:
                continue
            m = (alpha > 0) & (colors[:, :, 0] == c[0]) & \
                (colors[:, :, 1] == c[1]) & (colors[:, :, 2] == c[2])
            grid[m] = SW_TO_ROM[i]
        leftover = (alpha > 0) & (grid == 0)
        if leftover.any():
            pts = colors[leftover]
            dist = ((pts[:, None, :] - sw[None, :, :]) ** 2).sum(axis=2)
            grid[leftover] = np.array(SW_TO_ROM[1:], dtype=np.uint8)[
                dist.argmin(axis=1)]
        refs.append(dict(id=int(f["id"]), grid=grid, w=w, h=h,
                         opaque=int((grid != 0).sum())))
    return refs


def best_match(body_grid, ref):
    bh, bw = body_grid.shape
    rh, rw = ref["grid"].shape
    if bh > rh or bw > rw:
        return None
    body_mask = body_grid != 0
    body_n = int(body_mask.sum())
    if not body_n:
        return None
    best = (-1e9, 0, 0, 0.0)
    for dy in range(rh - bh + 1):
        for dx in range(rw - bw + 1):
            sub = ref["grid"][dy:dy + bh, dx:dx + bw]
            idx_frac = float(((sub == body_grid) & body_mask).sum()) / body_n
            body_in_ref = int(((sub != 0) & body_mask).sum())
            unexplained = max(0, ref["opaque"] - body_in_ref) / max(ref["opaque"], 1)
            score = idx_frac * 2.0 - unexplained
            if score > best[0]:
                best = (score, dx, dy, idx_frac)
    return best


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src", type=Path, required=True,
                        help="decomp samus_graphics.c")
    parser.add_argument("--rom", type=Path, required=True,
                        help="retail USA ROM (layout offsets are USA)")
    parser.add_argument("--sheet-dir", type=Path, required=True,
                        help="samus_sprites folder (PNG + CSV)")
    parser.add_argument("-o", "--output", type=Path,
                        default=Path(__file__).with_name("reference_bindings.tsv"))
    parser.add_argument("--min-idx", type=float, default=0.35,
                        help="minimum palette-index match fraction to keep")
    args = parser.parse_args()

    rom = args.rom.read_bytes()
    gfx, oam, anim = parse_decomp(
        args.src.read_text(encoding="utf-8", errors="replace"), rom)
    combos = {}
    for frames in anim.values():
        for fr in frames:
            if not fr["top"] or not fr["bottom"] or not fr["oam"]:
                continue
            if fr["top"] in gfx and fr["bottom"] in gfx and fr["oam"] in oam:
                combos.setdefault((fr["oam"], fr["top"], fr["bottom"]), None)
    renders = {}
    for oam_name, top_name, bot_name in combos:
        r = render_body(gfx, oam, rom, top_name, bot_name, oam_name)
        if r:
            renders[(oam_name, top_name, bot_name)] = r
    refs = load_reference(args.sheet_dir)
    by_h = defaultdict(list)
    for ref in refs:
        by_h[ref["h"]].append(ref)

    kept = []
    for r in renders.values():
        bh, bw = r["grid"].shape
        best = None
        for rh in range(max(1, bh - 2), bh + 17):
            for ref in by_h.get(rh, []):
                if ref["w"] < bw or ref["w"] - bw > 44:
                    continue
                m = best_match(r["grid"], ref)
                if m and (best is None or m[0] > best[0][0]):
                    best = (m, ref)
        if not best:
            continue
        (score, dx, dy, idx_frac), ref = best
        if idx_frac < args.min_idx:
            continue
        ex0, ey0 = r["extent"]
        bx0, by0 = r["trim"]
        kept.append((r["oam_off"], r["body_off"], r["legs_off"], ref["id"],
                     ex0 + bx0 - dx, ey0 + by0 - dy, score, idx_frac))
    kept.sort()
    with open(args.output, "w", newline="") as f:
        f.write("# Reference-frame bindings generated by import_reference_frames.py\n")
        f.write("# oam\tbody\tlegs\tref_id\toffset_x\toffset_y\tscore\tidx_frac\n")
        for row in kept:
            f.write("%d\t%d\t%d\t%d\t%d\t%d\t%.3f\t%.3f\n" % row)
    print(f"combos={len(combos)} rendered={len(renders)} kept={len(kept)} "
          f"-> {args.output}")


if __name__ == "__main__":
    main()
