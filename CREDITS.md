# Credits

Alice stands on the work of many people. This page names everyone whose work Alice uses or builds on, with their role and a link where one exists. Licences are in [LICENSES.md](LICENSES.md).

## Alice (this launcher)

| Who | Role | Link |
|---|---|---|
| kizeo404 | Alice launcher for PS4: the title integration, the `alice-native` prefix seed, the UE3 performance tweaks, the checkpoint-freeze EXE patch and its patcher, packaging and testing | https://github.com/kizeo404/Alice-ps4-launcher |

## Runtime

| Who | Role | Link |
|---|---|---|
| XxXJoker13XxX | JkFlow: the Wine PS4 runtime and the native DXVK renderer Alice is built on; blur-name setup and seed importer lineage | https://github.com/Salru13/JkFlow |
| plastikman | orbis-win and the PS4 Wine port the title build scripts come from | https://github.com/plastikman |
| mpereiraesaa | The original Wine console port (prospero-win) the launcher sources derive from | https://github.com/mpereiraesaa/prospero-win |
| The Wine project | Wine | https://www.winehq.org |
| Philip Rebohle, Joshua Ashton and contributors | DXVK | https://github.com/doitsujin/dxvk |
| The Mesa project | Mesa / RADV (the console Vulkan driver) | https://mesa3d.org |

"Native DXVK by XxXJoker13XxX".

## Tools and references

| Who | Role | Link |
|---|---|---|
| Pharaoh2k | ps4debug-NG — the live thread/register snapshots that isolated the checkpoint freeze to the D3D9 occlusion-query poll | https://github.com/Pharaoh2k/ps4debug |
| GoldHEN team | The PS4 homebrew enabler this runs on | https://github.com/GoldHEN/GoldHEN |
| OpenOrbis team | The open PS4 SDK headers/tooling ethos behind the orbis-win toolchain | (see THIRD_PARTY.md) |
| REA / Ghidra contributors | The reverse-engineering work that mapped `FUN_00c79030` and the freeze chain | https://ghidra-sre.org |

## The game (not shipped)

| Who | What |
|---|---|
| Spicy Horse | Alice: Madness Returns (2011) — the game itself. The player supplies their own copy; no EA or Spicy Horse files are in this repository. |
| Electronic Arts | Publisher of Alice: Madness Returns. |

## Special thanks

- Everyone who reported the checkpoint freeze and tested builds on real
  hardware — the freeze fix, the clean first-start seed and the 30 FPS
  default all came out of those sessions.
- The JkPro / JkFlow / Jk4Speed repositories, whose layout, licence texts
  and documentation format this repository follows.
