# Building the Alice PS4 package

This describes how the launcher PKG (`IV0000-ALIC00001_00-ALIC000010000000.pkg`,
title `ALIC00001`) is built. **No game files are involved**: the package
contains only the launcher runtime. Your game folder goes to `/data/Alice`
on the console separately.

## Inputs you must supply yourself

The build does not download anything. You need, on disk:

| Input | Where it comes from |
|---|---|
| JkFlow 1.00 package tree (Wine runtime, PE DLLs, `sce_module` stubs, `sce_sys` inputs) | https://github.com/Salru13/JkFlow — build or unpack its 1.00 package; the scripts read it from `$ALICE_ROOT/runtime/JkFlow-1.00-gp4/` |
| OpenOrbis toolchain (`prospero-clang` etc.) | The orbis-win toolchain: `launcher/tools/orbis-scripts/` (`fetch-sdk.sh`, `prepare-ps4-toolchain.sh`) |
| `PkgTool.Core` | The PS4 SDK tools (`scripts/env.sh` shows how it is located) |
| OpenSSL 1.1 shim | Only if your PkgTool needs it (see `runtime/openssl11` notes in the scripts) |

## Layout the scripts expect

```
$ALICE_ROOT/                 <- this repo checkout (any path WITHOUT spaces kills the build; use a symlink if needed)
├── launcher/src/prospero/   <- PW_ROOT for the title build
├── launcher/tools/orbis-scripts/
├── scripts/env.sh           <- shared environment (copied from title/env.sh by setup)
├── runtime/JkFlow-1.00-gp4/ <- the JkFlow 1.00 package tree (prebuilt input)
└── title/
    ├── build_title.sh       <- scripts/build-title-alice.sh
    └── pkg/
        ├── build_pkg.sh     <- projects/alice-ps4/scripts/build-alice-pkg.sh
        ├── prepare_pkg_stage.sh
        ├── alice-ps4.gp4
        └── files.tsv
```

## Steps

```bash
# 1) Title artifacts only (eboot.bin + relocated_wine_app.prx).
#    Needs the seed input tree from the pkg stage (see prepare below) so
#    build-app-ps4.sh can compute the N245 seed defines.
bash title/build_title.sh

# 2) Stage the package payload (runtime tree from JkFlow 1.00, the title
#    PRX/eboot, the patched xaudio2_6/7 DLLs, the alice-native seed, sce_sys).
bash title/pkg/prepare_pkg_stage.sh

# 3) Build and validate the PKG.
bash title/pkg/build_pkg.sh
# -> out/IV0000-ALIC00001_00-ALIC000010000000.pkg
```

Notes:

- The seed (`seed245/alice-native/`) is part of the package. Its index is
  hash-pinned into the launcher at build time (`N245_SEED_END`); if you
  change any file inside the seed you must recompute the pins (sizes +
  SHA-256 in `seed.idx`, then the `END` line) or the first-start import
  will refuse the seed. The patched `xaudio2_6.dll`/`xaudio2_7.dll` in the
  runtime are pinned there too — this bit us once (reh34): keep them in sync.
- `sce_sys` inputs (`param.sfo`, `keystone`, icons) come from the JkFlow
  1.00 package at stage time; the skeleton in `pkg/sce_sys-skeleton/` is
  documentation only. The icons themselves (`icon0.png` 512x512,
  `pic0.png`/`pic1.png` 1920x1080) are binaries staged in
  `pkg-stage/sce_sys/` — they are intentionally **not** committed to this
  repository. `build_pkg.sh` fails fast if any of `param.sfo`, `keystone`,
  `icon0.png`, `pic0.png` or `pic1.png` is missing from the stage, so
  supply them from your JkFlow 1.00 tree before packaging.
- One variable per test build: change one thing, rebuild, keep the previous
  PKG as rollback.
- The EXE freeze patch is **not** part of the package build:
  `tools/patch-alice-freeze.py` patches the player's own EXE in their game
  folder. The launcher requires the patched EXE hash only for its
  game-state check display; an unpatched EXE still starts (and freezes).
