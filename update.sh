#!/usr/bin/env bash
# Safe Auto-Updater for RIFTFRAG '99 — pulls latest git updates, rebuilds, and PRESERVES YOUR SAVES!
set -euo pipefail
cd "$(dirname "$0")"

echo "=== RIFTFRAG '99 SAFE UPDATER ==="
# Back up save files in /tmp just in case
[[ -f riftfrag_profile.cfg ]] && cp riftfrag_profile.cfg /tmp/riftfrag_profile.cfg.bak
[[ -f riftfrag_servers.cfg ]] && cp riftfrag_servers.cfg /tmp/riftfrag_servers.cfg.bak

git pull --ff-only origin main
make -j"$(nproc)"

# Restore save files if anything touched them
[[ -f /tmp/riftfrag_profile.cfg.bak ]] && mv -f /tmp/riftfrag_profile.cfg.bak riftfrag_profile.cfg
[[ -f /tmp/riftfrag_servers.cfg.bak ]] && mv -f /tmp/riftfrag_servers.cfg.bak riftfrag_servers.cfg

echo "=== UPDATE COMPLETE! Your XP, Level, Cosmetics & Servers were preserved! ==="
