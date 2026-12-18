#!/usr/bin/env bash
# ============================================================================
# RIFTFRAG '99 — 24/7 Headless Home Server Launcher (with optional Playit.gg)
# Usage:
#   ./host_24_7_server.sh                  # Hosts FFA/CTF rotation on UDP 27960
#   ./host_24_7_server.sh --playit         # Also launches playit.gg public tunnel!
#   ./host_24_7_server.sh --mode ctf --bots 4 --name "MY 24/7 CTF"
# ============================================================================
set -euo pipefail
cd "$(dirname "$0")"

if [[ ! -x ./riftfrag ]]; then
  echo "Building RIFTFRAG '99..."
  make -j"$(nproc)"
fi

echo "Starting RIFTFRAG '99 24/7 Dedicated Server (auto-restarts on crash)..."
while true; do
  ./riftfrag --dedicated "$@" || true
  echo "[24/7 SERVER] Process exited — restarting in 3 seconds (Ctrl+C to stop)..."
  sleep 3
done
