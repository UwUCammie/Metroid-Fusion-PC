#!/usr/bin/env bash
# Cross-build the Windows x64 release from Linux with MinGW-w64 + SDL2.
# Requires the private toolchain described in packaging/BUILD_WINDOWS.md.
#
# Usage:
#   ./tools/build_windows.sh [--fast] [--no-zip] [--reconfigure]
#
# Options:
#   --fast        Fast Wine iteration: disable LTO (-DMF_ENABLE_LTO=OFF) and
#                 skip 7z -mx=9 archiving / dist/package copy.
#   --no-zip      Skip 7z -mx=9 archiving and dist/package copy (keeps LTO).
#   --reconfigure Force CMake reconfigure even when build.ninja already exists
#                 (also enabled by MF_RECONFIGURE=1).
set -Eeuo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLCHAIN_ROOT="${TOOLCHAIN_ROOT:-/tmp/opencode/toolchain/root/usr}"
SDL2_ROOT="${SDL2_ROOT:-/tmp/opencode/toolchain/SDL2-2.32.10/x86_64-w64-mingw32}"
BUILD="$ROOT/build/windows-rom"
DIST="$ROOT/dist/windows"

FAST_MODE=0
NO_ZIP=0
RECONFIGURE="${MF_RECONFIGURE:-0}"
for arg in "$@"; do
    case "$arg" in
        --fast)
            FAST_MODE=1
            NO_ZIP=1
            ;;
        --no-zip)
            NO_ZIP=1
            ;;
        --reconfigure)
            RECONFIGURE=1
            ;;
        -h|--help)
            sed -n '2,13p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *)
            echo "unknown option: $arg (use --fast, --no-zip, or --reconfigure)" >&2
            exit 2
            ;;
    esac
done

[[ -x "$TOOLCHAIN_ROOT/bin/x86_64-w64-mingw32-g++" ]] || {
    echo "missing MinGW toolchain at $TOOLCHAIN_ROOT" >&2
    echo "see packaging/BUILD_WINDOWS.md" >&2
    exit 1
}
[[ -f "$SDL2_ROOT/lib/libSDL2.dll.a" ]] || {
    echo "missing SDL2 MinGW development package at $SDL2_ROOT" >&2
    exit 1
}

if [[ "$FAST_MODE" == 1 ]]; then
    ENABLE_LTO="OFF"
else
    ENABLE_LTO="${MF_ENABLE_LTO:-ON}"
fi

CONFIG_STAMP="$BUILD/.mf_configure_mode"
DESIRED_CONFIG="LTO=${ENABLE_LTO}|SDL2=${SDL2_ROOT}|TOOLCHAIN=${TOOLCHAIN_ROOT}"
NEED_CONFIGURE=0
if [[ "$RECONFIGURE" == 1 || ! -f "$BUILD/build.ninja" || ! -f "$CONFIG_STAMP" ]]; then
    NEED_CONFIGURE=1
elif [[ "$(<"$CONFIG_STAMP")" != "$DESIRED_CONFIG" ]]; then
    NEED_CONFIGURE=1
fi

if [[ "$NEED_CONFIGURE" == 1 ]]; then
    cmake -S "$ROOT" -B "$BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/tools/toolchain-mingw64.cmake" \
        -DGBARECOMP_MINGW_PREFIX_UNIX="$SDL2_ROOT" \
        -DCMAKE_EXE_LINKER_FLAGS="-static-libgcc -static-libstdc++ -static" \
        -DMF_DEV_TOOLS=OFF \
        -DMF_ENABLE_LTO="$ENABLE_LTO" \
        -DGBARECOMP_COMPILER_CACHE=AUTO
    printf '%s\n' "$DESIRED_CONFIG" > "$CONFIG_STAMP"
fi

cmake --build "$BUILD" --target MetroidFusionRecomp --parallel "${MF_BUILD_JOBS:-$(nproc)}"

# Older builds staged the removed custom cover art; never ship it again.
# (brand_mark.tga is intentionally ours now: the CMake POST_BUILD step copies
# the game's X-parasite mark over recomp-ui's generic one.)
rm -f "$BUILD/assets/img/boxart.tga" "$DIST/assets/img/boxart.tga"

sync_file() {
    local src="$1" dst="$2"
    mkdir -p "$(dirname "$dst")"
    if [[ ! -f "$dst" ]] || ! cmp -s "$src" "$dst"; then
        cp -p "$src" "$dst"
    fi
}

sync_dir() {
    local src="$1" dst="$2"
    mkdir -p "$dst"
    if command -v rsync >/dev/null 2>&1; then
        rsync -a --delete "$src/" "$dst/"
    else
        cp -au "$src/." "$dst/"
    fi
}

# Update $DIST incrementally instead of wiping the entire staging directory.
mkdir -p "$DIST/bios" "$DIST/saves" "$DIST/replays" "$DIST/tools/samus"
sync_file "$BUILD/MetroidFusionRecomp.exe" "$DIST/MetroidFusionPC.exe"
sync_file "$SDL2_ROOT/bin/SDL2.dll" "$DIST/SDL2.dll"
sync_dir "$BUILD/assets" "$DIST/assets"
sync_file "$ROOT/game.toml" "$DIST/game.toml"
sync_file "$ROOT/bios/open_gba_bios.bin" "$DIST/bios/open_gba_bios.bin"
sync_file "$ROOT/packaging/README-WINDOWS.md" "$DIST/README.txt"
sync_file "$ROOT/CHANGELOG.md" "$DIST/CHANGELOG.md"
sync_file "$ROOT/THIRD_PARTY_NOTICES.md" "$DIST/THIRD_PARTY_NOTICES.md"
sync_file "$ROOT/packaging/LICENSE" "$DIST/LICENSE"
sync_file "$ROOT/packaging/licenses/SDL2-ZLIB.txt" "$DIST/SDL2-LICENSE.txt"
sync_file "$ROOT/packaging/licenses/BIOS-SOURCE.md" "$DIST/BIOS-SOURCE.md"
sync_dir "$ROOT/packaging/licenses" "$DIST/licenses"
for f in samus_sheets.py layout.tsv import_reference_frames.py reference_bindings.tsv; do
    sync_file "$ROOT/tools/samus/$f" "$DIST/tools/samus/$f"
done

if [[ "$NO_ZIP" == 0 ]]; then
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
else
    echo
    echo "staged (fast/no-zip): $DIST"
fi
"$TOOLCHAIN_ROOT/bin/x86_64-w64-mingw32-objdump" -p "$DIST/MetroidFusionPC.exe" | grep "DLL Name" | sort -u
