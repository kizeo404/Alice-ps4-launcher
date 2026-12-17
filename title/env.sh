#!/usr/bin/env bash
# Alice PS4 workspace. Everything lives on the 1 TB HDD; no SSD temp/cache.
set -euo pipefail

export ALICE_HDD="${ALICE_HDD:-/media/kizeo/1 TERA}"
export ALICE_ROOT="${ALICE_ROOT:-$ALICE_HDD/alice}"

# Keep all temp, cache, build and test artifacts on the HDD.
export TMPDIR="$ALICE_ROOT/tmp"
export TEMP="$ALICE_ROOT/tmp"
export TMP="$ALICE_ROOT/tmp"
export XDG_CACHE_HOME="$ALICE_ROOT/cache"
export XDG_DATA_HOME="$ALICE_ROOT/cache"
export ORBIS_WORK="$ALICE_ROOT/cache/orbis-ports"
mkdir -p "$TMPDIR" "$XDG_CACHE_HOME" "$ORBIS_WORK" "$ALICE_ROOT/build" "$ALICE_ROOT/out"

# PS4 SDK / PkgTool.Core
export ORBIS_SDK="$ALICE_ROOT/repos/upstream/orbis-win/sdk/orbis-sdk-v1"
export PKGTOOL="$ORBIS_SDK/sdk/bin/linux/PkgTool.Core"
export PS4_PKGTOOL_OPENSSL_LIB="$ALICE_ROOT/runtime/openssl11/lib"
export LD_LIBRARY_PATH="${PS4_PKGTOOL_OPENSSL_LIB}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export DYLD_LIBRARY_PATH="${PS4_PKGTOOL_OPENSSL_LIB}${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

# PS4 homebrew toolchain / kit
export PS4_KIT="$ALICE_ROOT/repos/ps4-kit"
export OPENORBIS="$ALICE_ROOT/repos/upstream/OpenOrbis-PS4-Toolchain"
export ORBIS_WIN="$ALICE_ROOT/repos/upstream/orbis-win"
export ORBIS_PORTING_KIT="$ALICE_ROOT/repos/upstream/orbis-porting-kit"
export ORBIS_COMPAT="$ALICE_ROOT/repos/upstream/orbis-compat"

# JkFlow / Jk4Speed
export JKFLOW="$ALICE_ROOT/repos/JkFlow"
export JK4SPEED="$ALICE_ROOT/repos/Jk4Speed"
export JKPRO="$ALICE_ROOT/repos/JkPro"
export JKFLOW_BUILD_ROOT="$ALICE_ROOT/build/JkFlow"
# No-space access path into the HDD: orbis-win's prospero-clang passes one big
# unquoted $CFLAGS to clang, so every path in the PS4 title build must be free
# of spaces. Symlink only -- the bytes still land on the HDD.
export ALICE_NOSPACE="${ALICE_NOSPACE:-$HOME/alice-hdd}"
export ALICE_TITLE_BUILD="$ALICE_NOSPACE/build/alice-title"
export NATIVE298_PACKAGE277="$ALICE_TITLE_BUILD/native298-package277"
export POSTLINK_PATH_MAP="${POSTLINK_PATH_MAP:-$ALICE_ROOT/templates/postlink-path-map.txt}"

# Alice project
export ALICE_PS4_PROJECT="$ALICE_ROOT/projects/alice-ps4"
export ALICE_PKG_STAGE="$ALICE_PS4_PROJECT/pkg-stage"
# Title ID must be 4 letters + 5 digits (native287-stage-pkg.sh enforces
# ^[A-Z]{4}[0-9]{5}$). ALICE0001 (5L+4D) made the content ID invalid and the
# console rejected the pkg with CE-32957-6 (INVALID_CONTENTID).
export ALICE_TITLE_ID="ALIC00001"
export ALICE_TITLE="Alice: Madness Returns"
export ALICE_CONTENT_ID="IV0000-ALIC00001_00-ALIC000010000000"
export ALICE_OUT="$ALICE_ROOT/out"

# Own legally obtained PC copy goes here; game assets are NOT prepared by this workspace.
export ALICE_GAME_PC="$ALICE_ROOT/Alice Madness Returns FULL GAME PC"
export ALICE_GAME_PS4="/data/Alice"   # on console, PS4 path, not host SSD
