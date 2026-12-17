#!/usr/bin/env bash
# Copy runtime pieces from a custom JkFlow/Jk4Speed-style title build into pkg-stage.
set -euo pipefail

ALICE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd -P)"
PROJECT="$ALICE_ROOT/projects/alice-ps4"
STAGE="$PROJECT/pkg-stage"
TITLE_BUILD="${1:?usage: prepare-pkg-stage.sh /path/to/custom-title-build}"

mkdir -p "$STAGE/sce_module" "$STAGE/sce_sys" "$STAGE/win"

[[ -f "$TITLE_BUILD/eboot.bin" ]] || { echo "missing $TITLE_BUILD/eboot.bin" >&2; exit 1; }
[[ -d "$TITLE_BUILD/sce_module" ]] || { echo "missing $TITLE_BUILD/sce_module" >&2; exit 1; }
[[ -d "$TITLE_BUILD/win" ]] || { echo "missing $TITLE_BUILD/win" >&2; exit 1; }

cp "$TITLE_BUILD/eboot.bin" "$STAGE/eboot.bin"
cp -a "$TITLE_BUILD/sce_module/." "$STAGE/sce_module/"
cp -a "$TITLE_BUILD/win/." "$STAGE/win/"

if [[ -d "$TITLE_BUILD/seed245" ]]; then
  mkdir -p "$STAGE/seed245"
  cp -a "$TITLE_BUILD/seed245/." "$STAGE/seed245/"
fi

if [[ -d "$TITLE_BUILD/alice-files" ]]; then
  mkdir -p "$STAGE/alice-files"
  cp -a "$TITLE_BUILD/alice-files/." "$STAGE/alice-files/"
fi

# Keep Alice's param.sfo generated for title id ALIC00001; only copy keystone if missing.
[[ -f "$STAGE/sce_sys/keystone" ]] || cp "$TITLE_BUILD/sce_sys/keystone" "$STAGE/sce_sys/keystone"

echo "prepared $STAGE"
