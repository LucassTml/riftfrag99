# RIFTFRAG '99 — V6.0 (PS2 Online Arena & CTF Edition)

A blazing-fast native C++20 / SDL2 / OpenGL 3.3 Core **PS2-era Online Arena FPS** built for Linux and Windows (fully static zero-DLL Windows `.exe`!).

## Highlights in V6.0
- **Fixed 120 Hz Physics Simulation**: Identical stairs, bunnyhopping, wall-riding, and movement at 30 FPS or 500 FPS.
- **120 Hz Client-Side Movement Prediction & Quiet Reconciliation**: Instant local-feeling online movement with zero rubber-banding.
- **Version Check on Join**: Instant clear mismatch message instead of silent timeouts.
- **Server Admin Slash Commands** (in chat when hosting or offline): `/help`, `/kick <name>`, `/map <0-8|name>`, `/mode <ffa|tdm|ctf|ictf|gg|lms|tour|1vbots>`, `/bots <0-5>`, `/mutator <0-5>`, `/fraglimit <n>`, `/restart`, `/say <msg>`.
- **8 Game Modes**: *Free-For-All*, *1 vs Bots*, *Capture The Flag*, *Arena Tour*, **Team Deathmatch**, **Instagib CTF**, **Gun Game (all 12 weapons)**, and **Last Man Standing**.
- **9 Arenas**: *Shattered Foundry*, *Skyline Citadel*, *Cryo-Reactor Lab*, *Obsidian Temple*, *Neon Dockyard*, *Twin Bastions [CTF]*, *Reactor Rift [CTF]*, **The Crucible [1v1 Duel]**, and **Solar Canyon [Outdoor]**.
- **12 Rebalanced Weapons + Unlockable Gun Skins**: Start with `[1]` Vulcan Pulse SMG; pick up all other 11 weapons across the map — including the remodeled & buffed **.50 AE Desert Eagle** (52 body / 114 instant headshot + custom booming SFX + slide blowback) and **Cyber Rift Katana** (85 cleave + forward lunge + projectile parry + combo slashes). Earn kills per gun to unlock **Carbon Stealth (5)**, **Cyber Neon (15)**, **Solid Gold (30)**, and **Void Prism (50)** skins!
- **Wall-Riding, Wall-Jumping, Grapple Hook & Jet Double-Jump**: Fluid wall-running with smooth tilt + explosive wall-jumps, plus map-pickup **Grapple Hook** and **Jet Double-Jump** actives!
- **Live `TAB` Scoreboard, Spectator Mode (`F7`), Badges, Kill Effects, 3D Victory Poses & Crosshair Editor**: Hold `TAB` for full live scoreboard with Profile Badges, customize Crosshair live in `Options > Crosshair`, pick Kill Effects & 3D Victory Poses showcased live on Match Results, and default **1280×720 HD** (plus Native & expanded Video graphics options).
- **Spoken English Narrator & CPU Personalities**, **Headshots shown ONLY on lethal headshot kills**, **Multiplayer Lobby**, **1-Click `playit.gg` Hosting**, **24/7 Headless Dedicated Server (`--dedicated`)**, and **In-Game Auto-Updater** (preserves `riftfrag_*.cfg` saves!).

## Quick Play
- **Linux**: `./play.sh` (or `./riftfrag`)
- **Windows**: Unzip and double-click `PLAY.bat` or `riftfrag.exe` (zero external DLLs needed!)
