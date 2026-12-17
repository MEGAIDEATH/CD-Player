#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/host-env.sh"
cd "$root"
bash tools/prepare-build.sh
make app > build/ps5-build.log 2>&1
if [[ ! -f build/helper/lapy.elf || ! -f build/helper/lapy-manifest.json ]]; then
    # The optional /data helper is built from a pinned upstream commit; without
    # it the app uses a resident jailbreak service or its /download0 area.
    bash tools/helper-build.sh || echo "warning: Lapy helper not built (see build/helper-build.log); packaging without it" >&2
fi
python3 tools/package-uhdplayer.py
