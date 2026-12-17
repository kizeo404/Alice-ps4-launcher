# Alice

Play your own PC copy of **Alice: Madness Returns** on a PS4 with GoldHEN: a self-contained launcher PKG plus your game folder in `/data/Alice`, nothing else to install.

![platform](https://img.shields.io/badge/platform-PS4%20(GoldHEN)-0070d1)
![license](https://img.shields.io/badge/launcher-LGPL--2.1--or--later-blue)

Alice is a PS4 homebrew app with its own launcher, the Wine runtime for the console from [JkFlow](https://github.com/Salru13/JkFlow) and a native DXVK renderer. You bring the game; Alice ships **no game files and no Electronic Arts files**. Player guide: [README-player.md](README-player.md).

## Where everything goes

```
/data/Alice/                              <- your own PC copy of the game (see below)
/data/prospero-win/                        <- made by the launcher at first start
├── prefixes/alice-native/                 <- the Wine prefix (saves live inside it)
├── profiles/alice-native.profile
└── logs/                                  <- session logs, deep.log, DXVK log
```

1. **Install the launcher PKG** (`IV0000-ALIC00001_00-ALIC000010000000.pkg`) with your homebrew PKG installer.
2. **Copy your whole game folder** to `/data/Alice`, so that
   `/data/Alice/Game/Alice2/Binaries/Win32/AliceMadnessReturns.exe` exists.
   No other folders, DLLs or markers are needed: the first start imports the
   built-in prefix seed, creates the profile and applies the performance
   tweaks by itself.
3. **Patch your EXE once** with [tools/patch-alice-freeze.py](tools/patch-alice-freeze.py)
   (drag the `.exe` onto the script) — this removes the checkpoint freeze.
   See [The checkpoint freeze](#the-checkpoint-freeze-and-its-patch).
4. **Open Alice and press PLAY.** Existing saves from a previous setup are
   kept untouched: they live in the prefix under
   `drive_c/users/Alice/Documents/My Games/Alice Madness Returns/`.

## Requirements

| What | Details |
|---|---|
| PS4 with GoldHEN | Tested on the slim model (5.xx + GoldHEN). Other models untested. |
| Your own copy of Alice: Madness Returns (PC) | Not included. Any standard PC install works. |
| File transfer | FTP (GoldHEN, port 2121) or USB + file-manager app |
| Disk space | ~550 MB for the launcher PKG installed, ~9.2 GB for the game folder, prefix and caches on top |
| Internet | Only to download the PKG and this repo. The game runs fully offline. |

## Download

No release PKG is attached yet. Build one yourself — see [Building](#building).
When a release is published, the notes will give its SHA-256.

## Getting started

1. Patch your EXE with `tools/patch-alice-freeze.py` (optional but strongly
   recommended; without it the game freezes for 1–2 minutes at checkpoints).
2. Install the launcher PKG.
3. Copy your game folder to `/data/Alice`.
4. Open Alice, pick your language, press PLAY. The option to cap at
   30 or 60 FPS lives in the launcher options screen (30 by default).

## The launcher

There is intentionally no start page: the game is expected pre-copied under
`/data/Alice`. The launcher logs the game state, imports the prefix seed on
first start, forces the UE3 performance tweaks (see below) into the engine
INI on every boot, and starts the game directly.

| Screen / option | What it does |
|---|---|
| Language picker | English (INT), Japanese, German, Spanish, French, Italian — passed to the engine as `-LANGUAGE=<code>`. |
| FPS limit | 30 (default) or 60, stored in `/data/prospero-win/alice-fps-limit.txt`. Only limits presents; it never generates frames. |
| FPS counter | Toggle for the on-screen counter. Note: it counts presents to the screen, not engine frames (see FAQ). |
| Maintenance marker | `/data/prospero-win/alice-maintenance` (create it by hand if present) switches the launcher into maintenance mode instead of booting the game. |

## Performance

Tested on a **PS4 slim**:

- **30 FPS cap: stable, fixed 30.** This is the recommended setting on slim
  (and on the original PS4).
- **60 FPS cap: the engine tops out at 40–50 FPS at best, forced**, and the
  frame rate becomes erratic. The on-screen counter can still read ~59
  because it counts presents to the display: at a 60 Hz vsync a slow engine
  frame is presented twice. Do not trust the counter in heavy areas.
- **New areas hitch.** The first visit to a zone compiles shaders and streams
  textures, which shows up as brief stutters (tens of ms) until the cache is
  warm. This build's DXVK state cache is off, so first visits recompile.
- The launcher forces these UE3 settings on every boot (similar in spirit to
  the OptiUnrealEngine tool's "balanced" tier): dynamic shadows off, shadow
  resolution 256, environment/decal shadows off, mesh/particle LOD bias +2,
  high-quality bloom off, `DepthOfField=False`, `MotionBlur=False`, texture
  groups capped at 512 with LOD bias 1, texture pool 512 MB, no background
  level streaming, mouse smoothing limits left to the engine.
- Frame generation is **not** used and is out of scope.
- CPU: the title runs on up to 7 cores (mask `0x7f`, the "seventh core"
  grant). In practice UE3 serialises its heavy work on two threads
  (main + render), so ~2.5–3 cores are busy and the rest stay free. More
  affinity does not help; the bottleneck is engine parallelism and, on the
  slim, raw CPU/GPU throughput.

## The checkpoint freeze and its patch

**Symptom.** The game pictures freezes for 1–2 minutes at checkpoints and
autosaves, then usually recovers on its own. (Loading screens of ~3 s are a
different, normal thing: shader compilation on first visits.)

**Cause.** At a checkpoint the render thread polls a Direct3D 9 occlusion
query in `FUN_00c79030` (`D3D9Query::GetData`) while the main thread waits
in `FUN_00c8d4f0`. On this runtime (custom DXVK on the PS4 driver) the query
result never arrives, so the poll never exits cleanly and the screen looks
dead. Audio was exonerated: the freeze recurs with the audio driver emptied,
and capture with ps4debug always found the audio thread parked and healthy
while the render thread sat in the query poll.

**Fix.** Two bytes in the game's EXE. In `FUN_00c79030` at VA `0xc790d5`:

```
original: 74 c0   (je back into the GetData polling loop)
patched:  90 90   (NOP NOP — fall through, report "not ready")
```

After about two tries the query returns "not ready" and the engine moves on
instead of waiting 0.5 s — in practice the freeze disappears entirely.
Stubbing the whole query (always "ready") breaks loading at 99%, and the
shared `0.5` double constant must never be touched (383 references).

Run the patcher — drag your EXE onto it, or:

```bash
python3 tools/patch-alice-freeze.py path/to/AliceMadnessReturns.exe
```

It writes a `<exe>.freeze-backup` next to your EXE first, refuses unknown
builds, and is safe to run twice. Reference hashes (SHA-256):

| Build | Hash |
|---|---|
| Patched (reference) | `d77771c9a235772b38f11a84488b7885fdaeb60b7ef07b9d6156aaae77b9c195` |
| Pristine PC EXE | `45431c081a0dc6d21514a1c927cb5fb96bc25fb51d3b907edcf7ef4f92f3435b` |

If the freeze ever came back: do not close the game. Capture it live with
ps4debug (`ps4debug/client.py snap <ip>`) and check whether the render
thread is still in the D3D9 query poll; if it is, your EXE lost the patch.

## Save games

Saves and checkpoints live inside the Wine prefix:

```
/data/prospero-win/prefixes/alice-native/drive_c/users/Alice/Documents/My Games/Alice Madness Returns/AliceGame/CheckPoint/
```

`PC_ProfileList.sav` (8 bytes = empty list) means "no profile yet": the
launcher then shows the game's profile screen, captures TRIANGLE to open
the system keyboard (two-finger touchpad click also works, any time), and
types the accepted name into the game.

### How to create your profile name

1. On the "Crear perfil nuevo" screen ("ESCRIBE TU NOMBRE"), press
   **TRIANGLE** once. The PS4 system keyboard opens over the game.
2. Type your profile name with **O (circle)** — each press writes/confirms
   the current letter or key on the on-screen keyboard.
3. Press **X (cross)** to leave/close the keyboard when you are done.
4. Back on the game screen, the typed name stays in the field; choose
   **CREAR** to save the profile.

Notes: TRIANGLE is captured by the launcher **only** on this screen (while
no profile exists) — everywhere else it is the game's button, untouched.
A two-finger touchpad click also opens the system keyboard at any time.
To rename later, delete the profile files under the CheckPoint folder
above and create a new one the same way (back them up first).

## FAQ

### Where does my game go?

Your whole PC folder goes to `/data/Alice`, so the EXE ends up at
`/data/Alice/Game/Alice2/Binaries/Win32/AliceMadnessReturns.exe`.
Case matters. Nothing else needs to be copied by hand.

### 30 FPS or 60 FPS?

30. On a slim the engine never reaches 60 (40–50 at best, erratic), and the
counter may still show ~59 because it counts presents, not engine frames.
At 30 it is stable and fixed. The 60 option remains available in the
launcher options.

### The counter says 59 but the game feels slower

That is expected: the counter counts presents to the 60 Hz display. At
present interval 1 a ~25 ms engine frame is presented twice. Judge by
feel and by the `PW_PERF` worst-frame numbers in the session log, not by
the headline number.

### Why does it hitch when a new area loads?

Shader compilation (this build has no persistent DXVK state cache) plus
texture streaming on first visit. It settles once the area is cached.
Larger texture pool (512 MB, forced by the launcher) reduces repeats.

### The game froze at a checkpoint

Your EXE is almost certainly unpatched. Run
`python3 tools/patch-alice-freeze.py <your EXE>` and copy the patched EXE
back. See [The checkpoint freeze](#the-checkpoint-freeze-and-its-patch).

### Where are my saves?

In the prefix path above. Deleting `/data/prospero-win` deletes them; the
launcher rebuilds everything else from the PKG on next start.

### Logs and the support bundle

Session logs are in `/data/prospero-win/logs/` (`session-*.log`,
`deep.log`, `AliceMadnessReturns_d3d9.log`). Attach the newest session log
when reporting a problem.

### The game didn't start / CE-348780

Usually an incomplete first-start import (interrupted while copying the
prefix seed) or a missing file in `/data/Alice`. Check the session log's
`seed245 status=` line: it must say `imported` or `present`. If the import
failed, delete `/data/prospero-win/prefixes/alice-native` (and
`.alice-native.n245-staging` if present) and start again — saves are inside
the prefix, so back them up first if you have any.

### Official build or unofficial build?

There is no signed "official" build for this launcher. Verify any PKG you
download by the SHA-256 in the release notes. Only install PKGs you built
yourself or from a source you trust.

## Support

Open a GitHub Issue with: your PS4 model, what you pressed, and the newest
`session-*.log` from `/data/prospero-win/logs/`. If the game froze, say so
before closing it — a live ps4debug snapshot is gold.

## Repository layout

| Path | What |
|---|---|
| `launcher/src/prospero/` | The launcher sources (modified prospero-win): `native/wine64_main.c` (Alice additions: language/fps screens, seed import, UE3 tweak forcing, input handling), `src/`, `include/`. |
| `launcher/src/orbis-src/` | The PS4-side platform sources the title links (pad, audio, OSK, network). |
| `launcher/tools/orbis-scripts/` | The upstream orbis-win build scripts (`build-app-ps4.sh`, `build-relocatable-wine-ps4.sh`, …) the title is built with. |
| `title/` | How the PS4 title is built on the JkFlow 1.00 runtime, and how the package is made (`build_title.sh`, `pkg/build_pkg.sh`, `pkg/prepare_pkg_stage.sh`, `alice-ps4.gp4`, `files.tsv`). |
| `tools/patch-alice-freeze.py` | The EXE freeze patcher (see above). |
| `README-player.md` | The player guide. |
| `LICENSE`, `LICENSES.md`, `THIRD_PARTY.md`, `SOURCES.txt`, `CREDITS.md`, `LICENSES/` | Licences, sources and credits. |

## Building

You need the JkFlow 1.00 package as the prebuilt runtime input (its Wine
tree, module stubs and `sce_sys` inputs are staged, never copied by hand
into this repo), the OpenOrbis toolchain used by orbis-win, and
`PkgTool.Core` for the final PKG. Full steps: [title/README.md](title/README.md).

```bash
bash title/build_title.sh     # eboot.bin + relocated_wine_app.prx
bash title/pkg/build_pkg.sh   # IV0000-ALIC00001_00-ALIC000010000000.pkg
```

WARNING: the build scripts assume the developer's directory layout
(`$ALICE_ROOT`, a no-spaces symlink for the toolchain) exactly like the
upstream orbis-win scripts do. Read `title/README.md` before running them.

## Licence

- The Alice launcher additions, the title scripts and the freeze patcher in
  this repository are LGPL-2.1-or-later ([LICENSE](LICENSE),
  [LICENSES/LGPL-2.1.txt](LICENSES/LGPL-2.1.txt)).
- `launcher/src/prospero/` and `launcher/tools/orbis-scripts/` are modified
  copies of prospero-win / orbis-win and keep their upstream terms; see
  [THIRD_PARTY.md](THIRD_PARTY.md) and [SOURCES.txt](SOURCES.txt).
- The Wine PS4 runtime is JkFlow's and keeps Wine's LGPL-2.1-or-later.
- Native DXVK is free to use with the credit line **"Native DXVK by XxXJoker13XxX"**.
- What ships in the package and under which licence: [LICENSES.md](LICENSES.md),
  [THIRD_PARTY.md](THIRD_PARTY.md).

## Credits

- [kizeo404](https://github.com/kizeo404) — Alice launcher for PS4: title
  integration, `alice-native` seed, UE3 performance tweaks, checkpoint-freeze
  EXE patch and packaging.
- [XxXJoker13XxX](https://github.com/Salru13) — [JkFlow](https://github.com/Salru13/JkFlow):
  the Wine PS4 runtime and native DXVK renderer; also
  [JkPro](https://github.com/Salru13/JkPro) and
  [Jk4Speed](https://github.com/Salru13/Jk4Speed), whose repository format
  this one follows.
- [plastikman](https://github.com/plastikman) —
  [orbis-win](https://github.com/plastikman/orbis-win): the PS4 Wine port and
  title build scripts.
- [mpereiraesaa](https://github.com/mpereiraesaa) —
  [prospero-win](https://github.com/mpereiraesaa/prospero-win): the original
  Wine console port the launcher sources derive from.
- [The Wine project](https://www.winehq.org) — Wine.
- [DXVK](https://github.com/doitsujin/dxvk) — Philip Rebohle, Joshua Ashton
  and contributors.
- [Mesa](https://mesa3d.org) — Mesa / RADV.
- [Pharaoh2k](https://github.com/Pharaoh2k/ps4debug) — ps4debug-NG, which
  captured the freeze live and isolated it to the D3D9 query poll.
- [GoldHEN](https://github.com/GoldHEN/GoldHEN) — the PS4 homebrew enabler.
- [Ghidra](https://ghidra-sre.org) — the reverse-engineering workbench used
  to map the freeze chain.

   The player supplies their own copy; no game files are included.

Full details: [CREDITS.md](CREDITS.md).

## Disclaimer

Alice: Madness Returns is a trademark of Electronic Arts; this is an
unofficial homebrew launcher, not affiliated with Electronic Arts, Spicy
Horse or Sony. You need your own legally obtained copy of the game; this
repository contains no game files. Homebrew use is at your own risk —
back up your saves before deleting anything under `/data/prospero-win`.
