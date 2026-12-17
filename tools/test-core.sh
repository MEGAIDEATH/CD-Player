#!/usr/bin/env bash
# UHD Player - unit checks, with AddressSanitizer and UndefinedBehaviorSanitizer.
set -euo pipefail
source "$(dirname "$0")/host-env.sh"
cd "$root"
mkdir -p build
clang++-18 -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc \
  tests/core_test.cpp src/disc/device.cpp src/media/regions.cpp src/media/spu.cpp src/subs/subtitles.cpp \
  src/subs/providers.cpp src/net/http.cpp host/net_platform.cpp src/uhd/settings.cpp src/core/save_file.cpp \
  $(pkg-config --libs libass libarchive libavformat libavcodec libavutil libcurl) -o build/core-test
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 build/core-test | tee build/core-test.log
