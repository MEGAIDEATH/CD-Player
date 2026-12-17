#!/usr/bin/env bash
# UHD Player - host copies of the patched DVD libraries for tests and previews
# (the same sources and overrides as the PS5 build).
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
src="$root/.deps/media/src"
out="$root/build/host-media"
mkdir -p "$out/work"
[[ -f $(ls "$src"/libdvdcss-*.tar.bz2 2>/dev/null | head -1) ]] || {
    echo "Run tools/setup-media-dependencies.sh first (it fetches the sources)" >&2; exit 2; }
cd "$out/work"
for spec in "libdvdcss:libdvdcss-*.tar.bz2" "libdvdread:libdvdread_*.orig.tar.bz2" "libdvdnav:libdvdnav_*.orig.tar.bz2"; do
    name=${spec%%:*}
    rm -rf "$name" && mkdir "$name"
    tar -xf $(ls "$src"/${spec#*:} | grep -v '\.asc$' | head -1) -C "$name" --strip-components=1
done
cp -R "$root/tools/media-overrides/libdvdcss/." libdvdcss/
export CFLAGS="-O2 -fPIC" PKG_CONFIG_PATH="$out/lib/pkgconfig"
(cd libdvdcss && ./configure --prefix="$out" --enable-static --disable-shared --disable-doc >/dev/null && make -j"$(nproc)" >/dev/null && make install >/dev/null)
(cd libdvdread && ./configure --prefix="$out" --enable-static --disable-shared --with-libdvdcss \
    CPPFLAGS="-I$out/include" LDFLAGS="-L$out/lib" >/dev/null && make -j"$(nproc)" >/dev/null && make install >/dev/null)
(cd libdvdnav && ./configure --prefix="$out" --enable-static --disable-shared >/dev/null && make -j"$(nproc)" >/dev/null && make install >/dev/null)
echo "host DVD libraries in $out/lib"
