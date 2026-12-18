#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
if [[ ! -x ./riftfrag ]]; then
  echo "Building RIFTFRAG '99..."
  make -j"$(nproc)"
fi
exec ./riftfrag "$@"
