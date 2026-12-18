# RIFTFRAG '99 — V4 (PS2 Online Arena & CTF Edition)

A blazing-fast native C++20 / SDL2 / OpenGL 3.3 Core **PS2-era Online Arena FPS** with:
- **Capture The Flag (`RED vs BLUE`)** + **2 Dedicated CTF Maps** (*Twin Bastions*, *Reactor Rift*) + **5 Classic Huge Arenas** (7 maps total!)
- **10 Weapons**: Start with `[1]` Vulcan Pulse SMG; hunt `[2]` Scatter-Ripper Shotgun through `[0]` Singularity BFG across every map!
- **Weapon Combos & Parkour Tech**: Shoot flying rockets/grenades/BFG with Railgun/Ion Lance for **`CORE NUKE!`**, shatter Aegis Shields with Ion Lance refraction, chain **`SPACE` Wall-Kicks**, **`CTRL` Power-Slides**, **`SHIFT` Phase Dash**, and hold **`RMB`** for smooth precision Zoom!
- **24 Spoken English PS2 Arena Narrator & CPU Personality Voice Lines** (`assets/voices/*.wav`) + **Dynamic Overdrive Momentum Music**!
- **XP, Leveling, Unlockable Cosmetics & Profile Stats Graph**: 6 Chassis, 6 Visors, 12 Colors, 4 Auras + live Match Performance Graph!
- **100% Mouse-Clickable Menus**, **FOV & Max-FPS (Uncapped) Options**, **Ping & FPS Indicators**, and **Mutator Descriptions**!
- **Effortless Online Multiplayer + 1-Click `playit.gg` + 24/7 Headless Dedicated Server** (`--dedicated`)!
- **Safe Git Auto-Updater** (`./update.sh` & in-game `UPDATE` button — never overwrites your `riftfrag_profile.cfg` save!).

## Quick Play (Linux)
```bash
./play.sh
```

## Easy Internet Play with Friends Far Away (`playit.gg`)
1. Run `./setup_playit.sh` once (downloads the official `playit` agent into this folder).
2. Open **RIFTFRAG '99 → SERVERS** and click **`[1-CLICK PLAYIT.GG TUNNEL]`** (first time: click the claim link and create a UDP tunnel to `127.0.0.1:27960`).
3. Click **`[HOST NOW]`**, then click **`[COPY INVITE LINK]`** and send the `riftfrag://...` link to your friend!
4. Your friend opens **SERVERS** and clicks **`[PASTE & JOIN]`** — instant connection!

## Host a 24/7 Home Server
Run headlessly on your home Linux server (no GPU/monitor needed!):
```bash
./host_24_7_server.sh --port 27960 --bots 3 --fraglimit 15 --name "MY 24/7 ARENA" --playit
```
Or install the included systemd service (`riftfrag-server.service`) so it boots automatically 24/7!

## Publish to Public GitHub & Auto-Build Windows `.exe`
```bash
./setup_git_repo.sh riftfrag99
git tag v4.0 && git push --tags
```
GitHub Actions (`.github/workflows/build-release.yml`) will automatically build and upload both `riftfrag-v4-linux-x86_64.zip` and `riftfrag-v4-windows-x64.zip` (with compiled `riftfrag.exe` + `SDL2.dll` + `assets/voices/`). Or build on Windows directly via `build_windows.bat`.
