#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/host-env.sh"
cd "$root"
bash tools/prepare-build.sh
make app > build/ps5-build.log 2>&1
python3 tools/package-uhdplayer.py
