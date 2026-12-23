<div align="center">

# RIFTFRAG '99

**A fast, loud arena shooter that looks like a lost PS2 disc.**<br>
Slide, wall-ride and rocket your way through neon arenas, against bots or your friends.

### [⬇ Download for Windows or Linux](https://github.com/LucassTml/riftfrag99/releases/latest)

![Scoring First Blood with the Volt-Rail in Capture the Flag](docs/screenshots/ctf.jpg)

</div>

> **This is a fork of [riftfrag99](https://github.com/LucassTml/riftfrag99)** with fairer and sturdier multiplayer, progress that counts when you join a friend, a dedicated server for every mode, and automated tests. It speaks the same network protocol, so it can play together with the original v7.0. The download link above is the original; to get this version, [build it](#build-and-test).

## What it's like

You spawn with an SMG and a dash. Everything else, from the rocket launcher to the katana, is somewhere on the map, and so is everyone who wants it. Matches are short, movement is quick, and an announcer yells when you do something cool.

- **Move:** bunnyhop, power-slide, wall-ride, wall-jump and dash. Find a grapple hook or jet double-jump to go further.
- **Fight:** 12 weapons, including a railgun, a bouncing grenade lobber, a BFG and a katana that deflects projectiles.
- **Play your way:** 11 arenas (two of them huge) and 9 modes, including Free-For-All, Team Deathmatch, Capture the Flag, Gun Game, Last Man Standing and Headshots Only.
- **Change the rules:** low gravity, one-hit railguns, hyper speed or life-steal. Hosts can also set a time limit, a weapon set, a player limit and a password, and turn regen or power-ups off.
- **Play solo or online:** bots with 7 skill levels, or up to 8 players.
- **Show off:** level up and earn kills to unlock armor, gun skins, kill effects and victory poses.
- **Make it look your way:** graphics presets plus color looks, toon outlines, scanlines, film grain and retro pixels in Options > Effects.

| | |
|:---:|:---:|
| ![Plasma fight on Skyline Citadel](docs/screenshots/skyline.jpg) | ![Rift Katana in the Obsidian Temple](docs/screenshots/katana.jpg) |
| ![Lava pit in the Shattered Foundry](docs/screenshots/foundry.jpg) | ![Flak fight in the Neon Dockyard](docs/screenshots/dockyard.jpg) |

## Install

1. Get the zip for your system from the [latest release](https://github.com/LucassTml/riftfrag99/releases/latest) and unzip it.
2. **Windows:** double-click `PLAY.bat`. **Linux:** install SDL2, then run `./play.sh`.

Later, press **UPDATE** in the main menu to get new versions. Your progress is kept.

## Controls

| Key | Action | Key | Action |
|---|---|---|---|
| `WASD` | Move | `Left click` | Fire |
| `Space` | Jump / wall-ride | `Right click` | Zoom |
| `Ctrl` | Slide | `1`–`0`, `Z`, `X`, wheel | Switch weapon |
| `Shift` | Dash | `Q` | Last weapon |
| `E` | Use ability | `Tab` | Scoreboard |
| `T` | Chat | `V` | Taunt |

Most keys can be changed in **Options > Controls**.

## Play with friends

Open **SERVERS** in the main menu and host a game.

- **Same network:** your game shows up in their server list.
- **Over the internet, with a code:**
  1. The host clicks **HOST NOW**, then **COPY CODE**, and sends the code to friends.
  2. Each friend copies it and clicks **PASTE & JOIN**. Their reply code is copied automatically; they send it back and wait.
  3. The host copies the reply and clicks **PASTE REPLY** (during a match: copy it, then type `/friend` in chat).

  This connects the two games directly, with no port forwarding. Some routers and providers block it; use Tailscale or a tunnel then. The code contains your IP address, so only send it to friends.
- **Over the internet, through a relay:** use the built-in [playit.gg](https://playit.gg) tunnel and send them the invite link, with no port forwarding. The first time, run `setup_playit` from the game folder, start the tunnel in-game, then open the link it gives you and add a UDP tunnel to `127.0.0.1:27960`.

After a match everyone votes for the next map (or plays the same one again) and stays together.

To use a password, the host sets it under **MORE OPTIONS** in the lobby, and friends type it in the **PASSWORD** box on the server screen before joining.

Playing on a friend's server counts for your level, skins and match history too.

Everyone needs the same game version. If friends can't connect, the host should run `allow_firewall_windows.bat` or `open_firewall_linux.sh`.

![Customizing your fighter in the Armory](docs/screenshots/armory.jpg)

## Run a server

`./riftfrag --dedicated` hosts without a window and rotates the maps. `--help` with it lists every option:

```bash
./riftfrag --dedicated --mode tdm --bots 4 --difficulty 4 --name "FRIDAY NIGHT"
```

`host_24_7_server.sh` restarts it if it ever stops, and `riftfrag-server.service` runs it with systemd.

## Build and test

Linux: install SDL2 and OpenGL headers (`libsdl2-dev libgl1-mesa-dev`), then `make`. Windows: `build_windows.bat` with MSYS2.

`make -j4 check` runs the tests, which need no window or SDL: join codes and saves, multiplayer over loopback (including cheating and broken peers), and bot matches in every mode on every map.
