# Alice — player guide

Play your own PC copy of **Alice: Madness Returns** on a PS4 with GoldHEN.

## Before you start

- A PS4 with GoldHEN.
- Your own copy of the PC game. Alice contains no game files.
- ~9.8 GB free on the console (launcher + game), plus room for saves.

## Install

1. Patch your game EXE once (fixes the checkpoint freeze):

   ```bash
   python3 tools/patch-alice-freeze.py path/to/AliceMadnessReturns.exe
   ```

   Or drag the EXE onto `patch-alice-freeze.py`. A backup
   (`AliceMadnessReturns.exe.freeze-backup`) is saved next to it.
2. Install the launcher PKG with your homebrew PKG installer.
3. Copy your whole game folder to `/data/Alice`, so the EXE is at
   `/data/Alice/Game/Alice2/Binaries/Win32/AliceMadnessReturns.exe`.
   Nothing else needs copying.
4. Open Alice, pick a language, press PLAY.

## Frame rate

- **30 FPS (default): fixed and stable.** Recommended.
- **60 FPS: on a slim the game reaches 40–50 FPS at best and feels erratic.**
  The counter may still show 59 — it counts presents to the screen, not
  engine frames. The setting is in the launcher options.
- Small hitches when a new area first loads are normal (shader compilation
  and texture streaming); they calm down once the area is cached.

## Controls and creating a profile

- First start with no saved profile shows the game's "Create new profile"
  screen ("ESCRIBE TU NOMBRE"). To write your name:
  1. Press **TRIANGLE** once — the PS4 system keyboard opens over the game.
  2. Type with **O (circle)**: each press writes/confirms the letter.
  3. Press **X (cross)** to leave the keyboard.
  4. Choose **CREAR** on the game screen to save the profile.
  (A two-finger touchpad click also opens the keyboard, any time.)
- Outside that screen TRIANGLE is the game's button, untouched.

## Your data

- Saves: `/data/prospero-win/prefixes/alice-native/drive_c/users/Alice/Documents/My Games/Alice Madness Returns/AliceGame/CheckPoint/`
- Settings the launcher forces (graphics tweaks, FPS cap) are re-applied on
  every start; your in-game choices for language/FPS are kept.
- Deleting `/data/prospero-win` deletes your saves. Back them up first.

## Help and problems

- **Freeze at a checkpoint?** Your EXE is unpatched — re-run the patcher.
- **Crash on first start (CE-348780)?** Check `/data/prospero-win/logs/`
  for `seed245 status=`. If it is not `imported`/`present`, delete
  `prefixes/alice-native` (back up saves first) and start again.
- Attach the newest session log when asking for help.

## Support

GitHub Issues on this repository, with your PS4 model and the newest log.
