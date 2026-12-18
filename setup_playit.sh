#!/usr/bin/env bash
# Helper to install the official playit.gg agent locally into this folder for 1-click Internet hosting!
set -euo pipefail
cd "$(dirname "$0")"

echo "Downloading official playit.gg Linux x86_64 agent into ./playit ..."
curl -fsSL -o playit "https://github.com/playit-cloud/playit-agent/releases/latest/download/playit-linux-amd64"
chmod +x playit
echo "Done! Now launch RIFTFRAG '99 -> SERVERS -> click [1-CLICK PLAYIT.GG TUNNEL] (or run ./host_24_7_server.sh --playit)!"
echo "First time only: open the claim URL shown in-game/terminal and create a UDP tunnel pointing to 127.0.0.1:27960."
