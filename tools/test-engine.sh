#!/usr/bin/env bash
# UHD Player - integration check: a generated DVD with menus through the real
# reader, libdvdcss/libdvdread/libdvdnav (built as for the PS5), the engine and libass.
set -euo pipefail
source "$(dirname "$0")/host-env.sh"
cd "$root"
media="$root/build/host-media"
[[ -f $media/lib/libdvdnav.a ]] || bash tools/setup-host-media.sh
[[ -f build/test-media/test-dvd.iso ]] || bash tests/make-test-dvd.sh build/test-media
mkdir -p build/hosttest
clang++-18 -std=c++20 -O1 -g -Wall -Wextra -I"$media/include" -Isrc tests/engine_host_test.cpp \
  src/disc/device.cpp src/disc/reader.cpp src/media/*.cpp src/subs/subtitles.cpp src/core/save_file.cpp host/drive_image.cpp \
  "$media/lib/libdvdnav.a" "$media/lib/libdvdread.a" "$media/lib/libdvdcss.a" \
  $(pkg-config --libs libavformat libavcodec libavfilter libswresample libswscale libavutil libbluray libass libarchive) \
  -lpthread -o build/hosttest/engine_test
build/hosttest/engine_test build/test-media/test-dvd.iso build/hosttest 2>&1 | grep -v "^libdvd" | tee build/engine-test.log
grep -q "ALL PASSED" build/engine-test.log
