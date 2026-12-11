#!/usr/bin/env bash
# Cross-build the Windows x64 release from Linux with MinGW-w64 + SDL2.
# Requires the private toolchain described in packaging/BUILD_WINDOWS.md.
set -Eeuo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLCHAIN_ROOT="${TOOLCHAIN_ROOT:-/tmp/opencode/toolchain/root/usr}"
SDL2_ROOT="${SDL2_ROOT:-/tmp/opencode/toolchain/SDL2-2.32.10/x86_64-w64-mingw32}"
BUILD="$ROOT/build/windows-rom"
DIST="$ROOT/dist/windows"

[[ -x "$TOOLCHAIN_ROOT/bin/x86_64-w64-mingw32-g++" ]] || {
    echo "missing MinGW toolchain at $TOOLCHAIN_ROOT" >&2
    echo "see packaging/BUILD_WINDOWS.md" >&2
    exit 1
}
[[ -f "$SDL2_ROOT/lib/libSDL2.dll.a" ]] || {
    echo "missing SDL2 MinGW development package at $SDL2_ROOT" >&2
    exit 1
}

cmake -S "$ROOT" -B "$BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/tools/toolchain-mingw64.cmake" \
    -DGBARECOMP_MINGW_PREFIX_UNIX="$SDL2_ROOT" \
    -DCMAKE_EXE_LINKER_FLAGS="-static-libgcc -static-libstdc++ -static" \
    -DMF_DEV_TOOLS=OFF \
    -DGBARECOMP_COMPILER_CACHE=OFF

cmake --build "$BUILD" --target MetroidFusionRecomp --parallel "${MF_BUILD_JOBS:-$(nproc)}"

# Older builds staged the removed custom cover art; never ship it again.
# (brand_mark.tga is intentionally ours now: the CMake POST_BUILD step copies
# the game's X-parasite mark over recomp-ui's generic one.)
rm -f "$BUILD/assets/img/boxart.tga"

rm -rf "$DIST"
mkdir -p "$DIST/bios" "$DIST/saves" "$DIST/replays"
cp "$BUILD/MetroidFusionRecomp.exe" "$DIST/MetroidFusionPC.exe"
cp "$SDL2_ROOT/bin/SDL2.dll" "$DIST/SDL2.dll"
cp -a "$BUILD/assets" "$DIST/assets"
cp "$ROOT/game.toml" "$DIST/game.toml"
cp "$ROOT/bios/open_gba_bios.bin" "$DIST/bios/open_gba_bios.bin"
cp "$ROOT/packaging/README-WINDOWS.md" "$DIST/README.txt"
cp "$ROOT/CHANGELOG.md" "$DIST/CHANGELOG.md"
cp "$ROOT/THIRD_PARTY_NOTICES.md" "$DIST/THIRD_PARTY_NOTICES.md"
cp "$ROOT/packaging/LICENSE" "$DIST/LICENSE"
cp "$ROOT/packaging/licenses/SDL2-ZLIB.txt" "$DIST/SDL2-LICENSE.txt"
cp "$ROOT/packaging/licenses/BIOS-SOURCE.md" "$DIST/BIOS-SOURCE.md"
cp -a "$ROOT/packaging/licenses" "$DIST/licenses"
mkdir -p "$DIST/tools/samus"
cp "$ROOT/tools/samus/"{samus_sheets.py,layout.tsv,import_reference_frames.py,reference_bindings.tsv} "$DIST/tools/samus/"

# Ship a zip with a top-level folder so extracting stays tidy.
rm -rf "$ROOT/dist/package"
mkdir -p "$ROOT/dist/package"
cp -a "$DIST" "$ROOT/dist/package/MetroidFusionPC"
rm -f "$ROOT/dist/MetroidFusionPC-windows-x64.zip"
( cd "$ROOT/dist/package" && 7z a -tzip -mx=9 "$ROOT/dist/MetroidFusionPC-windows-x64.zip" MetroidFusionPC >/dev/null )
rm -rf "$ROOT/dist/package"
( cd "$ROOT/dist" && sha256sum MetroidFusionPC-windows-x64.zip > SHA256SUMS.txt )
echo
echo "staged: $DIST"
echo "zip:    $ROOT/dist/MetroidFusionPC-windows-x64.zip"
cat "$ROOT/dist/SHA256SUMS.txt"
"$TOOLCHAIN_ROOT/bin/x86_64-w64-mingw32-objdump" -p "$DIST/MetroidFusionPC.exe" | grep "DLL Name" | sort -u
