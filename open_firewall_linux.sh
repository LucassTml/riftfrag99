#!/usr/bin/env bash
# Opens the RIFTFRAG multiplayer ports (UDP 27960 game, UDP 27961 LAN discovery) in your Linux firewall.
# Needed once on Linux if friends can't join your game or can't see it in the server list.
set -euo pipefail
echo "=== RIFTFRAG: opening UDP 27960-27961 in the firewall (needs sudo) ==="
if command -v firewall-cmd >/dev/null 2>&1 && systemctl is-active --quiet firewalld; then
    sudo firewall-cmd --permanent --add-port=27960-27961/udp
    sudo firewall-cmd --reload
    echo "firewalld: ports opened."
elif command -v ufw >/dev/null 2>&1 && sudo ufw status | grep -q "Status: active"; then
    sudo ufw allow 27960:27961/udp
    echo "ufw: ports opened."
elif command -v nft >/dev/null 2>&1 && sudo nft list ruleset 2>/dev/null | grep -q "hook input"; then
    echo "nftables rules detected. Add this to your input chain:  udp dport 27960-27961 accept"
else
    echo "No active firewall manager detected (firewalld/ufw). Nothing to do."
fi
echo "Done. Restart hosting and try again."
