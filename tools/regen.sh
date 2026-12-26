#!/usr/bin/env bash
# Regenerate the cartridge and BIOS translation units from the local ROM.
# Usage: tools/regen.sh [--force] [path-to-gba_recompile] [path-to-rom] [path-to-open-bios]
set -Eeuo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

FORCE="${MF_FORCE_REGEN:-0}"
if [[ "${1:-}" == "--force" ]]; then
    FORCE=1
    shift
fi

TOOL="${1:-$ROOT/build/generator/gba_recompile}"
ROM="${2:-$ROOT/Metroid Fusion (USA).gba}"
BIOS="${3:-$ROOT/bios/open_gba_bios.bin}"
[[ -x "$TOOL" ]] || { echo "missing generator: $TOOL" >&2; exit 1; }
[[ -f "$ROM" ]] || { echo "missing ROM: $ROM" >&2; exit 1; }
[[ -f "$BIOS" ]] || { echo "missing open BIOS: $BIOS" >&2; exit 1; }

CART_OUT="$ROOT/generated/cart"
BIOS_OUT="$ROOT/generated/bios"
mkdir -p "$CART_OUT" "$BIOS_OUT" "$ROOT/logs"

hash_inputs() {
    sha256sum "$@" | sha256sum | awk '{print $1}'
}

CART_STAMP="$CART_OUT/.regen.sha256"
BIOS_STAMP="$BIOS_OUT/.regen.sha256"
CART_DIGEST="$(hash_inputs \
    "$TOOL" \
    "$ROM" \
    "$ROOT/game.toml" \
    "$ROOT/symbols/AMTE_symbols.toml" \
    "$ROOT/symbols/imported_symbols.tsv" \
    "$ROOT/symbols/imported_data_symbols.tsv")"
BIOS_DIGEST="$(hash_inputs \
    "$TOOL" \
    "$BIOS" \
    "$ROOT/bios/gba_bios_open_min.toml")"

dir_has_generated_files() {
    local dir="$1"
    find "$dir" -maxdepth 1 -type f ! -name '.*' -print -quit | grep -q .
}

NEED_CART=1
NEED_BIOS=1
if [[ "$FORCE" != 1 ]]; then
    if [[ -f "$CART_STAMP" && "$(<"$CART_STAMP")" == "$CART_DIGEST" ]] && dir_has_generated_files "$CART_OUT"; then
        NEED_CART=0
    fi
    if [[ -f "$BIOS_STAMP" && "$(<"$BIOS_STAMP")" == "$BIOS_DIGEST" ]] && dir_has_generated_files "$BIOS_OUT"; then
        NEED_BIOS=0
    fi
fi

if [[ "$NEED_CART" == 0 && "$NEED_BIOS" == 0 ]]; then
    echo "generated cart and BIOS are up to date (use --force or MF_FORCE_REGEN=1 to rebuild)"
    exit 0
fi

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/mf-regen.XXXXXX")"
trap 'rm -rf -- "$TMP_DIR"' EXIT

# Copy only changed files so unchanged generated shards preserve their mtimes
# and avoid cascading Ninja/C++ rebuilds.
sync_if_different() {
    local src_dir="$1" dst_dir="$2"
    local copied=0 unchanged=0 removed=0
    mkdir -p "$dst_dir"
    while IFS= read -r -d '' src_file; do
        local rel="${src_file#"$src_dir/"}"
        local dst_file="$dst_dir/$rel"
        mkdir -p "$(dirname "$dst_file")"
        if [[ -f "$dst_file" ]] && cmp -s "$src_file" "$dst_file"; then
            unchanged=$((unchanged + 1))
        else
            cp "$src_file" "$dst_file"
            copied=$((copied + 1))
        fi
    done < <(find "$src_dir" -type f -print0)
    while IFS= read -r -d '' dst_file; do
        local rel="${dst_file#"$dst_dir/"}"
        [[ "$rel" == .regen.sha256 ]] && continue
        if [[ ! -f "$src_dir/$rel" ]]; then
            rm -f "$dst_file"
            removed=$((removed + 1))
        fi
    done < <(find "$dst_dir" -type f -print0)
    echo "  synced $(basename "$dst_dir"): $copied updated, $unchanged unchanged, $removed removed"
}

cart_pid=""
bios_pid=""
if [[ "$NEED_CART" == 1 ]]; then
    mkdir -p "$TMP_DIR/cart"
    (
        "$TOOL" --rom "$ROM" --config "$ROOT/game.toml" \
            --config "$ROOT/symbols/AMTE_symbols.toml" \
            --symbols "$ROOT/symbols/imported_symbols.tsv" \
            --data-symbols "$ROOT/symbols/imported_data_symbols.tsv" \
            --out "$TMP_DIR/cart" --max-functions 65536
        sync_if_different "$TMP_DIR/cart" "$CART_OUT"
        printf '%s\n' "$CART_DIGEST" > "$CART_STAMP"
    ) &
    cart_pid=$!
fi

if [[ "$NEED_BIOS" == 1 ]]; then
    mkdir -p "$TMP_DIR/bios"
    (
        "$TOOL" --bios "$BIOS" --config "$ROOT/bios/gba_bios_open_min.toml" \
            --out "$TMP_DIR/bios"
        sync_if_different "$TMP_DIR/bios" "$BIOS_OUT"
        printf '%s\n' "$BIOS_DIGEST" > "$BIOS_STAMP"
    ) &
    bios_pid=$!
fi

status=0
if [[ -n "$cart_pid" ]]; then
    wait "$cart_pid" || status=$?
fi
if [[ -n "$bios_pid" ]]; then
    wait "$bios_pid" || status=$?
fi
[[ "$status" == 0 ]] || exit "$status"

echo "regenerated cart and BIOS"
