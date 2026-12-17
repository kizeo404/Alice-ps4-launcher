#!/usr/bin/env bash
# Build a PS4 PKG from an already-built Alice title. All work happens in $ALICE_ROOT on the HDD.
set -euo pipefail

ALICE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd -P)"
# shellcheck source=/dev/null
source "$ALICE_ROOT/scripts/env.sh"

PROJECT="$ALICE_ROOT/projects/alice-ps4"
STAGE="$PROJECT/pkg-stage"
OUT="$ALICE_ROOT/out"
GP4="$PROJECT/alice-ps4.gp4"
FILES="$PROJECT/files.tsv"
ALICE_PKG_GAME="${ALICE_PKG_GAME:-0}"

mkdir -p "$OUT" "$ALICE_ROOT/tmp" "$ALICE_ROOT/cache"

# Required custom title outputs. These are NOT provided by MadnessPatch.
[[ -f "$STAGE/eboot.bin" ]] || { echo "missing $STAGE/eboot.bin" >&2; exit 1; }
[[ -f "$STAGE/sce_module/relocated_wine_app.prx" ]] || { echo "missing $STAGE/sce_module/relocated_wine_app.prx" >&2; exit 1; }
[[ -d "$STAGE/sce_module" ]] || { echo "missing $STAGE/sce_module" >&2; exit 1; }
[[ -d "$STAGE/win" ]] || { echo "missing $STAGE/win" >&2; exit 1; }
[[ -f "$STAGE/sce_sys/param.sfo" ]] || { echo "missing $STAGE/sce_sys/param.sfo" >&2; exit 1; }
[[ -f "$STAGE/sce_sys/keystone" ]] || { echo "missing $STAGE/sce_sys/keystone" >&2; exit 1; }

# sce_sys icons.
for f in icon0.png pic0.png pic1.png; do
  [[ -f "$STAGE/sce_sys/$f" ]] || { echo "missing $STAGE/sce_sys/$f" >&2; exit 1; }
done

# Wine prefix seed.
[[ -d "$STAGE/seed245" ]] || echo "warning: no $STAGE/seed245; JkFlow/Jk4Speed seed may be required" >&2

# Optional: bundle the PC game. Default keeps pkg small; PS4 runtime expects game on console.
if [[ "$ALICE_PKG_GAME" == "1" ]]; then
  [[ -d "${ALICE_GAME_PC:?set ALICE_GAME_PC}" ]] || { echo "missing ALICE_GAME_PC=$ALICE_GAME_PC" >&2; exit 1; }
  mkdir -p "$STAGE/game"
  cp -a "$ALICE_GAME_PC/." "$STAGE/game/"
fi

# MadnessPatch configs + DXVK client go inside the game Win32 folder, not pkg root.
# Copy prebuilt artifacts manually before calling this script.

: > "$FILES"
(
  cd "$STAGE"
  find . -type f -printf '%P\0' | LC_ALL=C sort -z | while IFS= read -r -d '' rel; do
    printf '%s\t%s\n' "$rel" "$STAGE/$rel"
  done
) > "$FILES"

python3 -I "$ALICE_ROOT/scripts/make_gp4.py" "$GP4" "$ALICE_CONTENT_ID" "$FILES"

"$PKGTOOL" pkg_build "$GP4" "$OUT"

# Validate the produced pkg.
pkg="$(find "$OUT" -maxdepth 1 -type f -name '*.pkg' -printf '%T@ %p\n' | sort -nr | head -1 | cut -d' ' -f2-)"
[[ -n "$pkg" ]] || { echo "pkg_build did not produce a .pkg in $OUT" >&2; exit 1; }
"$PKGTOOL" pkg_validate "$pkg"
echo "built and validated: $pkg"
