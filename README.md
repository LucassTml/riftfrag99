# RIFTFRAG '99 — V4 (PS2 Online Arena & CTF Edition)

A blazing-fast native C++20 / SDL2 / OpenGL 3.3 Core **PS2-era Online Arena FPS** with:
- **Capture The Flag (`RED vs BLUE`)** + **2 Dedicated CTF Maps** (*Twin Bastions*, *Reactor Rift*) + **5 Classic Huge Arenas** (7 maps total!)
- **12 Weapons**: Spawn with `[1]` Vulcan Pulse SMG, `[Z]` Desert Eagle (2x headshots) and `[X]` Rift Katana; hunt `[2]` Shotgun through `[0]` BFG across every map!
- **Headshots** (HEADSHOT marker + medal), **Quick Melee** on mouse side button, **Arena Tour** mode (all 5 main maps, points add up), **7 bot difficulties**, **in-game chat** (T) with joking bots, **rebindable controls**, volume sliders, zoom sensitivity, 5 music tracks, more cosmetics (18 colors, 9 visors, 7 auras).
- **Weapon Combos & Parkour Tech**: Shoot flying rockets/grenades/BFG with Railgun/Ion Lance for **`CORE NUKE!`**, shatter Aegis Shields with Ion Lance refraction, chain **`SPACE` Wall-Kicks**, **`CTRL` Power-Slides**, **`SHIFT` Phase Dash**, and hold **`RMB`** for smooth precision Zoom!
- **24 Spoken English PS2 Arena Narrator & CPU Personality Voice Lines** (`assets/voices/*.wav`) + **Dynamic Overdrive Momentum Music**!
- **XP, Leveling, Unlockable Cosmetics & Profile Stats Graph**: 6 Chassis, 6 Visors, 12 Colors, 4 Auras + live Match Performance Graph!
- **100% Mouse-Clickable Menus**, **FOV & Max-FPS (Uncapped) Options**, **Ping & FPS Indicators**, and **Mutator Descriptions**!
- **Effortless Online Multiplayer + 1-Click `playit.gg` + 24/7 Headless Dedicated Server** (`--dedicated`)!
- **Safe Git Auto-Updater** (`./update.sh` & in-game `UPDATE` button — never overwrites your `riftfrag_profile.cfg` save!).

## Controls (rebind in Options > Controls)
| Action | Default |
|---|---|
| Move / Jump / Slide / Dash | WASD / Space / Left Ctrl / Left Shift |
| Fire / Zoom | Mouse 1 / Mouse 2 |
| Quick melee | Mouse side buttons (4 or 5) |
| Weapons | 1-0, Z = Desert Eagle, X = Rift Katana, wheel = cycle, Q = last |
| Ability / Taunt / Chat | E / V / T |

## Quick Play (Linux)
```bash
./play.sh
```

## Multiplayer: which method to use

| Situation | Method | Setup |
|---|---|---|
| Same Wi-Fi / router (Linux + Windows mix works) | **SERVERS list** auto-discovers LAN games, or type the host's LAN IP (shown in the host status bar, e.g. `192.168.0.33:27960`) | Windows: run `allow_firewall_windows.bat` once (or click *Allow* on the firewall prompt, tick **Private**). |
| Same Wi-Fi but the list is empty (router "AP/client isolation", guest Wi-Fi) | Direct IP join | Disable client isolation, or use Tailscale below |
| Internet, easiest, no router access | **Tailscale** (free VPN): both install it, host shares its `100.x.x.x` IP, friend joins `100.x.x.x:27960` | Works like LAN |
| Internet, no install other than playit | **playit.gg** tunnel (`setup_playit.bat` / `./setup_playit.sh`, then SERVERS -> 1-CLICK PLAYIT.GG) | Create a UDP tunnel to `127.0.0.1:27960` |
| Internet, you control the router | Forward **UDP 27960** to the host PC; friend joins `your.public.ip:27960` | Router setting |

**Linux firewall:** if friends can't join or can't see your game, run `./open_firewall_linux.sh` once (opens UDP 27960-27961 in firewalld/ufw).

**Smooth hosting on Linux laptops:** Wi-Fi power saving adds lag spikes when a Linux laptop hosts. Turn it off while playing: `sudo iw dev wlan0 set power_save off` (replace `wlan0` with your Wi-Fi device from `ip link`). Plug the laptop in so the CPU isn't throttled.

**Flow:** SERVERS -> HOST NOW opens the **Host Lobby** (pick map, mode, bots, see the join IP and who joined) -> START MATCH. Friends click your game in SERVERS (or type the IP) and wait in the lobby.

Ports: game `UDP 27960`, LAN discovery `UDP 27961`. Host and clients must run the same version.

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
