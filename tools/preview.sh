#!/usr/bin/env bash
# UHD Player - host preview: renders the real interface off-screen to PNGs.
# Needs: tools/setup-host.sh, the host media packages (see docs/BUILDING.md),
# tools/setup-host-media.sh and a DVD image (tests/make-test-dvd.sh).
set -euo pipefail
source "$(dirname "$0")/host-env.sh"
cd "$root"
source tools/ninja-build.sh
media="$root/build/host-media"
ninja_begin "$root/build/preview.ninja"
objects=()
flags=(-std=c++20 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -DGL_GLEXT_PROTOTYPES=1
       -Isrc -I"$media/include" -I"$sysroot/usr/include")
while IFS= read -r -d '' source; do
    object="build/preview-obj/${source//\//_}.o"
    mkdir -p "$(dirname "$object")"
    ninja_inputs=("$source")
    ninja_edge CXX "$object" clang++-18 "${flags[@]}" -MD -MF "$object.d" -c "$source" -o "$object"
    objects+=("$object")
done < <(find src host -name '*.cpp' ! -path 'src/platform/*' ! -path 'src/runtime/*' ! -name main.cpp -print0)
ninja_inputs=("${objects[@]}")
ninja_edge LINK build/uhdplayer-preview clang++-18 "${objects[@]}" -Wl,--gc-sections \
    "$media/lib/libdvdnav.a" "$media/lib/libdvdread.a" "$media/lib/libdvdcss.a" \
    $(pkg-config --libs libavformat libavcodec libavfilter libswresample libswscale libavutil libbluray libass libarchive libcurl) \
    -L"$sysroot/usr/lib/x86_64-linux-gnu" -lEGL -l:libGL.so.1 -lpthread -lm -o build/uhdplayer-preview
ninja_run > build/preview-build.log 2>&1 || { grep -E "error|undefined" build/preview-build.log | head -40; exit 1; }
vendor="$sysroot/usr/share/glvnd/egl_vendor.d/50_mesa.json"
extra=()
[[ -f $vendor ]] && extra=(__EGL_VENDOR_LIBRARY_FILENAMES="$vendor" LIBGL_DRIVERS_PATH="$sysroot/usr/lib/x86_64-linux-gnu/dri")
env EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe "${extra[@]}" build/uhdplayer-preview "$@"
