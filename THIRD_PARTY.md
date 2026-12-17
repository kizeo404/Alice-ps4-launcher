# Third-party components

Alice runs Alice: Madness Returns (PC) on the PS4 through the components below. Full licence texts are in `LICENSES/`. Where to get the source for each component, with our changes, is listed in `SOURCES.txt`.

The Alice additions in this repository are LGPL-2.1-or-later (Copyright 2026 kizeo404 and contributors). Our native DXVK (`dxvknative.prx` and the `d3d9` DLLs, from the JkFlow runtime) is free to use with credit ("Native DXVK by XxXJoker13XxX"). Both are described in `LICENSE`.

The game itself is not part of Alice. The player supplies their own copy. Alice contains no files from Electronic Arts or Spicy Horse.

| Component | What it does here | Licence | Text |
|---|---|---|---|
| Alice launcher additions (ours) | The title integration: language/FPS screens, seed import, UE3 tweaks, input handling, packaging scripts, EXE freeze patcher | LGPL-2.1-or-later | `LICENSES/LGPL-2.1.txt` |
| prospero-win launcher sources | The base launcher this builds on (modified copy in `launcher/src/prospero/`) | upstream terms, see SOURCES.txt | `LICENSES/prospero-win-NOTICE.txt` (upstream NOTICE, where present) |
| orbis-win build scripts | Title/PKG build drivers (`launcher/tools/orbis-scripts/`) | upstream terms, see SOURCES.txt | upstream LICENSE in SOURCES.txt |
| Wine PS4 runtime of JkFlow 1.00 | Runs the game's Windows code (`sce_module/*.prx`, `win/`) | LGPL-2.1-or-later | `LICENSES/Wine-LICENSE.txt`, `LICENSES/Wine-AUTHORS.txt`, `LICENSES/Wine-NOTICES.md`, `LICENSES/Wine-bundled-libraries.txt` |
| Mesa / RADV | The Vulkan driver for the console's GPU (`libvulkan.prx`) | MIT | `LICENSES/Mesa-MIT.txt`, `LICENSES/Mesa-other-licenses.txt` |
| DXVK 1.10.3, the base of Native DXVK | Turns Direct3D 9 into Vulkan | zlib/libpng | `LICENSES/DXVK-zlib.txt`, `LICENSES/DXVK-bundled-notices.txt` |
| Native DXVK (JkFlow's) | The console renderer path Alice uses | Free to use with credit | `LICENSES/JkFlow-Native-DXVK.txt` |
| FreeType | Font rendering (upstream builds) | FreeType License | `LICENSES/FreeType-FTL.txt`, `LICENSES/FreeType-notices.txt` |
| LLVM runtime | Runtime support | Apache-2.0 with LLVM exception | `LICENSES/LLVM-Apache-2.0-with-LLVM-exception.txt`, `LICENSES/Apache-2.0.txt` |
| musl libc, orbis-compat | C runtime | MIT | `LICENSES/musl-MIT.txt`, `LICENSES/orbis-compat-MIT.txt` |
| mingw-w64 runtime | In the PE DLLs | ZPL-2.1 and others | `LICENSES/mingw-w64-runtime.txt` |
| puff (zlib contrib) | DEFLATE | Zlib | `LICENSES/zlib-puff.txt` |
| Nunito | Font (upstream builds) | SIL OFL 1.1 | `LICENSES/Nunito-OFL-1.1.txt` |

## Thanks

To every project above — and to the players who froze, reported, unfroze
and tested on real hardware until the checkpoint freeze was cornered.
