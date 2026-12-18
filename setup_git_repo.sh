#!/usr/bin/env bash
# Creates a public GitHub repo for RIFTFRAG '99 and pushes it (so in-game Git Updates & Windows CI EXE builds work!)
set -euo pipefail
cd "$(dirname "$0")"

REPO_NAME="${1:-riftfrag99}"

if ! gh auth status >/dev/null 2>&1; then
  echo "You're not logged into GitHub CLI yet. Running: gh auth login"
  gh auth login
fi

if git remote get-url origin >/dev/null 2>&1; then
  echo "Remote 'origin' already configured. Pushing main..."
  git push -u origin main
else
  echo "Creating public GitHub repository '$REPO_NAME' and pushing..."
  gh repo create "$REPO_NAME" --public --source=. --remote=origin --push
fi

echo "=== DONE! Your public repo is live! ==="
echo "  - In-game [UPDATE] / ./update.sh now checks & pulls updates while preserving riftfrag_profile.cfg!"
echo "  - Run 'git tag v4.0 && git push --tags' to auto-build Linux + Windows .exe release zips in GitHub Actions!"
