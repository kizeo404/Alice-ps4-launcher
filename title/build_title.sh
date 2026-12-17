#!/usr/bin/env bash
# Title-only build for Alice: Madness Returns on PS4.
# Drives native298-package277's build-relocatable-wine-ps4.sh with PKG=0, so it
# produces only the two title artifacts:
#   reloc-build/eboot.bin                     (low-address handoff stub)
#   reloc-build/prx/relocated_wine_app.prx    (high-address Wine title PRX)
# No Wine tree, no NLS/font/PE staging: the runtime comes prebuilt from the
# JkFlow 1.00 pkg at pkg stage time. The seed *input tree* is copied out of
# that stage (14 MB) only so build-app-ps4.sh can compute the N245 defines:
# the seed importer has to know which prefix it may materialize.
#
# Everything runs through $ALICE_NOSPACE (symlink, no spaces): orbis-win's
# prospero-clang hands one unquoted $CFLAGS string to clang.
set -euo pipefail

ALICE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
# shellcheck source=/dev/null
source "$ALICE_ROOT/scripts/env.sh"

: "${ALICE_NOSPACE:=$HOME/alice-hdd}"
[[ -d $ALICE_NOSPACE ]] || { echo "missing no-space link $ALICE_NOSPACE" >&2; exit 1; }

A="$ALICE_NOSPACE/build/alice-title"
TREETITLE="$A/native298-package277"
TOOLS="$A/native248-build-wine/tools"

[[ -x $TREETITLE/orbis/scripts/build-relocatable-wine-ps4.sh ]] || {
  echo "missing title tree $TREETITLE (run scripts/setup-alice-title.sh first)" >&2; exit 1; }
[[ -x $TOOLS/clang ]] || { echo "missing tool links in $TOOLS" >&2; exit 1; }

# --- module stubs the reloc script requires (libc.prx + libSceFios2.prx) ----
# Seeded from the prebuilt JkFlow 1.00 package; native245-out is the path the
# upstream example uses for them.
STUBS="$A/native245-out/pkg-stage/sce_module"
JK_STUBS="$ALICE_ROOT/runtime/JkFlow-1.00-gp4/sce_module"
mkdir -p "$STUBS"
for m in libc.prx libSceFios2.prx; do
  [[ -f $JK_STUBS/$m ]] || { echo "missing stub $JK_STUBS/$m" >&2; exit 1; }
  cmp -s "$JK_STUBS/$m" "$STUBS/$m" || cp -f "$JK_STUBS/$m" "$STUBS/$m"
done

# --- build environment (mirrors wine/build/title/build-launcher-base.sh.example,
#     minus launcher/seed/Wine-tree inputs this title-only path does not use) --
export PATH="$TOOLS:$PATH"
export MESA_BUILD="$A/orbis-win/mesa-build"
export PW_PS4_ROOT="$A/orbis-win"
export TITLE_ID=ALIC00001 TITLE="Alice: Madness Returns"
export PW_BUILD_ID=ALIC-01.00 PKG_VERSION=01.00
export PW_ROOT="$TREETITLE/prospero"
export PW_APP_OBJ="$TREETITLE/app-obj"
export PW_BUILD_ROOT="$TREETITLE/reloc-build"
export PW_MODULE_STUBS_DIR="$STUBS"
export PW_EBOOT_NO_RELRO=1 PW_SPLIT_RUNTIME=0 \
       PW_WINE64_WAIT_WATCHDOG=0 PW_WINE64_SERVER_DIRECT_OFF=0 PW_WINE64_HEAP_FLEXIBLE=0
# No-space temp: env.sh's TMPDIR points into the spaced path.
export TMPDIR="$TREETITLE/tmp" TEMP="$TREETITLE/tmp" TMP="$TREETITLE/tmp"
unset PW_SHARED_LIBC PW_MESA_ZINK_DIR \
      PS4_NTDLL32_DLL PS4_KERNELBASE32_DLL PS4_IPHLPAPI32_DLL || true

# --- seed input tree (N245) ------------------------------------------------
# native245_seed.c imports the prebuilt alice-native prefix from the pkg's
# own seed245/ directory at run time. build-app-ps4.sh only needs the tree's
# index to derive N245_SEED_END (last 64 bytes of seed.idx) and compile the
# importer with the slug hash it must accept. Copy, not symlink: the build
# reads the files and a link into the pkg stage would make one build mutate
# the other's inputs.
SEED_SRC="$ALICE_ROOT/projects/alice-ps4/pkg-stage/seed245"
SEED_DIR="$ALICE_ROOT/build/alice-seed"
[[ -f $SEED_SRC/alice-native/seed.idx ]] || {
  echo "missing seed $SEED_SRC/alice-native/seed.idx (run build-alice-pkg.sh first)" >&2; exit 1; }
mkdir -p "$SEED_DIR"
if [[ ! -f $SEED_DIR/seed245/alice-native/seed.idx ]] ||
   ! cmp -s "$SEED_SRC/alice-native/seed.idx" "$SEED_DIR/seed245/alice-native/seed.idx"; then
  rm -rf "$SEED_DIR/seed245"
  cp -a "$SEED_SRC" "$SEED_DIR/seed245"
fi
: > "$SEED_DIR/runtime-pins.sha256"   # empty: build-app skips pin verification
export N245_SEED_DIR="$SEED_DIR"
export N245_SEED_END="$(tail -c 65 "$SEED_DIR/seed245/alice-native/seed.idx" | head -c 64)"
echo "== seed input: $N245_SEED_DIR end=$N245_SEED_END"

mkdir -p "$TMPDIR" "$PW_APP_OBJ" "$PW_BUILD_ROOT"

echo "== title build: $TITLE (TITLE_ID=$TITLE_ID PW_BUILD_ID=$PW_BUILD_ID)"
bash "$TREETITLE/orbis/scripts/build-relocatable-wine-ps4.sh"

echo
echo "== outputs"
ls -l "$PW_BUILD_ROOT/eboot.bin" "$PW_BUILD_ROOT/prx/relocated_wine_app.prx"
sha256sum "$PW_BUILD_ROOT/eboot.bin" "$PW_BUILD_ROOT/prx/relocated_wine_app.prx"
