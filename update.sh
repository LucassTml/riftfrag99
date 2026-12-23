#!/usr/bin/env bash
# Safe updater for RIFTFRAG '99. Works for BOTH install types and PRESERVES YOUR SAVES:
#   - git clone      -> git pull + make
#   - release zip    -> downloads the latest GitHub Release (Linux zip) and replaces the game files
set -euo pipefail
cd "$(dirname "$0")"
# Release zips carry a REPO file, so a fork updates from its own releases
REPO="$(cat REPO 2>/dev/null || echo LucassTml/riftfrag99)"

echo "=== RIFTFRAG '99 SAFE UPDATER ==="

# Optional machine-readable progress for the in-game UPDATE button: RF_STATUS=<file>
st() { [[ -n "${RF_STATUS:-}" ]] && printf '%s\n' "$1" > "$RF_STATUS" || true; }
trap 'st "ERROR|UPDATE FAILED (SEE riftfrag_update.log)"' ERR
st "WORKING|CHECKING GITHUB FOR UPDATES..."

if [[ -d .git ]]; then
    echo "Git install detected: pulling and rebuilding..."
    st "WORKING|PULLING AND REBUILDING..."
    git pull --ff-only origin main
    make -j"$(nproc)"
    st "READY|$(git describe --tags --always 2>/dev/null || echo latest)"
    echo "=== UPDATE COMPLETE! Saves (riftfrag_*.cfg) were not touched. ==="
    exit 0
fi

command -v curl >/dev/null || { echo "ERROR: curl is required (sudo pacman -S curl / apt install curl)"; exit 1; }

echo "Checking GitHub for the latest release..."
JSON="$(curl -fsSL -H 'User-Agent: riftfrag-updater' "https://api.github.com/repos/$REPO/releases/latest")"
TAG="$(printf '%s' "$JSON" | grep -oE '"tag_name": *"[^"]+"' | head -1 | cut -d'"' -f4)"
URL="$(printf '%s' "$JSON" | grep -oE '"browser_download_url": *"[^"]+"' | grep -i 'linux' | head -1 | cut -d'"' -f4)"
CUR="$(cat VERSION 2>/dev/null || echo unknown)"

[[ -n "$TAG" && -n "$URL" ]] || { echo "ERROR: could not find a Linux download in the latest release."; exit 1; }
echo "Installed: $CUR   Latest: $TAG"
if [[ "$CUR" == "$TAG" ]]; then
    echo "=== ALREADY UP TO DATE ($TAG) ==="
    st "DONE|UP TO DATE ($TAG) - SAVES PROTECTED"
    exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
echo "Downloading $TAG ..."
st "WORKING|DOWNLOADING $TAG..."
curl -fsSL -o "$TMP/u.zip" "$URL"
if command -v unzip >/dev/null; then
    unzip -q "$TMP/u.zip" -d "$TMP/x"
else
    python3 -m zipfile -e "$TMP/u.zip" "$TMP/x"
fi
SRC="$(find "$TMP/x" -mindepth 1 -maxdepth 1 -type d | head -1)"
[[ -f "$SRC/riftfrag" ]] || { echo "ERROR: download did not contain the game binary."; exit 1; }

st "WORKING|INSTALLING UPDATE..."
echo "Installing (saves riftfrag_*.cfg are kept)..."
# Replace the binary via rename so it works even if the game is running.
cp "$SRC/riftfrag" ./riftfrag.new && chmod +x ./riftfrag.new && mv -f ./riftfrag.new ./riftfrag
(cd "$SRC" && find . -type f ! -name riftfrag ! -name update.sh ! -name 'riftfrag_*.cfg' -print0) | while IFS= read -r -d '' f; do
    mkdir -p "$(dirname "$f")"
    cp -f "$SRC/$f" "$f"
done
# Replace this script last, by rename, so the running copy is never modified in place.
if [[ -f "$SRC/update.sh" ]]; then cp "$SRC/update.sh" ./update.sh.new && mv -f ./update.sh.new ./update.sh; fi
chmod +x ./*.sh 2>/dev/null || true
echo "$TAG" > VERSION
st "READY|$TAG"

echo "=== UPDATED TO $TAG! Restart the game to play it. Your XP, Level, Cosmetics & Servers were preserved. ==="
exit 0
