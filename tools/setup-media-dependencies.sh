#!/usr/bin/env bash
# UHD Player - cross-compiles the disc libraries for the PS5 payload SDK.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Sources are taken from Ubuntu 24.04's source archive (apt-get source) into
# .deps/media/src, or from MEDIA_SOURCES if set. libdvdcss is taken from
# .deps/media/src/libdvdcss-*.tar.bz2 when present (download.videolan.org).
# Output: .deps/media/root/{include,lib} static archives built with prospero-clang.

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
sdk="$root/.deps/native/ps5-payload-sdk"
media="$root/.deps/media"
src="${MEDIA_SOURCES:-$media/src}"
work="$media/work"
prefix="$media/root"
pacbrew="$root/.deps/pacbrew/v0.40.2/sysroot/user/homebrew"
jobs=${BUILD_JOBS:-$(nproc)}
mkdir -p "$src" "$work" "$prefix"

export PS5_PAYLOAD_SDK="$sdk"
export CC="$sdk/bin/prospero-clang" CXX="$sdk/bin/prospero-clang++"
export AR="$sdk/bin/prospero-ar" RANLIB="$sdk/bin/prospero-ranlib" NM="$sdk/bin/prospero-nm"
export STRIP="$sdk/bin/prospero-strip"
export CFLAGS="-O2 -fPIC -ffunction-sections -fdata-sections -I$prefix/include -I$pacbrew/include"
export CPPFLAGS="-I$prefix/include -I$pacbrew/include"
export LDFLAGS="-L$prefix/lib -L$pacbrew/lib"
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig:$pacbrew/lib/pkgconfig"
export PKG_CONFIG_PATH=""
export PKG_CONFIG_SYSROOT_DIR=""
host=x86_64-unknown-freebsd12

fetch() {
    local pkg=$1
    if ! ls "$src"/"$pkg"_*.orig.tar.* >/dev/null 2>&1; then
        (cd "$src" && apt-get source --download-only "$pkg" >/dev/null)
    fi
}

unpack() { # name glob
    local dir="$work/$1"
    rm -rf "$dir"
    mkdir -p "$dir"
    tar -xf $(ls "$src"/$2 | grep -v '\.asc$' | head -1) -C "$dir" --strip-components=1
    echo "$dir"
}

configure_make() { # dir extra-args...
    local dir=$1
    shift
    (cd "$dir" && ./configure --host="$host" --prefix="$prefix" --enable-static --disable-shared \
        --disable-dependency-tracking "$@" >configure.log 2>&1 || { tail -40 config.log; exit 1; }
     if [[ -n ${TARGET:-} ]]; then
         make -j"$jobs" "$TARGET" >make.log 2>&1 || { grep -E "error|undefined" make.log | head -40; exit 1; }
         make install-libLTLIBRARIES install-pkgincludeHEADERS install-pkgconfigDATA >install.log 2>&1 \
             || make install-data install-libLTLIBRARIES >>install.log 2>&1 || { tail -20 install.log; exit 1; }
     else
         make -j"$jobs" >make.log 2>&1 || { grep -E "error|undefined" make.log | head -40; exit 1; }
         make install >install.log 2>&1
     fi)
}

overlay() { # library dir: copy PS5 replacement sources over upstream files
    cp -R "$root/tools/media-overrides/$1/." "$2/"
}

have() { [[ -f $prefix/lib/$1 && -z ${REBUILD:-} ]]; }

step() { printf '==> [media] %s\n' "$*" >&2; }

for p in libgpg-error libgcrypt20 libudfread libaacs libbdplus libbluray libdvdread libdvdnav; do fetch "$p"; done

if ! have libgpg-error.a; then
    step "libgpg-error"
    d=$(unpack libgpg-error 'libgpg-error_*.orig.tar.bz2')
    cp "$d/src/syscfg/lock-obj-pub.x86_64-unknown-kfreebsd-gnu.h" "$d/src/syscfg/lock-obj-pub.$host.h"
    configure_make "$d" --disable-nls --disable-doc --disable-tests --disable-languages \
        --enable-install-gpg-error-config
fi

if ! have libgcrypt.a; then
    step "libgcrypt"
    d=$(unpack libgcrypt 'libgcrypt20_*.orig.tar.bz2')
    configure_make "$d" --disable-doc --disable-asm --disable-jent-support --disable-padlock-support \
        --with-libgpg-error-prefix="$prefix" \
        --enable-ciphers=aes --enable-pubkey-ciphers=ecc --enable-digests=sha1,sha256,blake2
fi

if ! have libudfread.a; then
    step "libudfread"
    d=$(unpack libudfread 'libudfread_*.orig.tar.gz')
    (cd "$d" && [[ -x configure ]] || autoreconf -fi >/dev/null 2>&1)
    configure_make "$d"
fi

if ! have libaacs.a; then
    step "libaacs"
    d=$(unpack libaacs 'libaacs_*.orig.tar.bz2')
    overlay libaacs "$d"
    # Discs opened through libbluray's stream callbacks have no device path;
    # the PS5 backend ignores it, so let mmc_open() reach the drive anyway.
    perl -0pi -e 's/MMC \*mmc_open\(const char \*path\)\n\{\n    MMC \*mmc;\n\n    if \(!path\) \{\n        return NULL;\n    \}\n/MMC *mmc_open(const char *path)\n{\n    MMC *mmc;\n/' "$d/src/libaacs/mmc.c"
    grep -q 'if (!path) {' "$d/src/libaacs/mmc.c" && { echo "libaacs mmc_open patch did not apply" >&2; exit 1; }
    TARGET=libaacs.la configure_make "$d" --with-libgcrypt-prefix="$prefix" --with-gpg-error-prefix="$prefix"
fi

if ! have libbdplus.a; then
    step "libbdplus"
    d=$(unpack libbdplus 'libbdplus_*.orig.tar.bz2')
    overlay libbdplus "$d"
    CFLAGS="$CFLAGS -include $d/ps5_compat.h" TARGET=libbdplus.la configure_make "$d" --with-libgcrypt-prefix="$prefix" --with-gpg-error-prefix="$prefix"
fi

if ! have libbluray.a; then
    step "libbluray"
    d=$(unpack libbluray 'libbluray_*.orig.tar.bz2')
    overlay libbluray "$d"
    LIBXML2_CFLAGS="-I$pacbrew/include/libxml2" LIBXML2_LIBS="-L$pacbrew/lib -lxml2 -liconv -lm" \
        TARGET=libbluray.la configure_make "$d" --disable-bdjava-jar --disable-examples --without-freetype --without-fontconfig \
        --with-libxml2 --disable-doxygen-doc
fi

if have libdvdcss.a; then
    css=--with-libdvdcss
elif ls "$src"/libdvdcss-*.tar.bz2 >/dev/null 2>&1; then
    step "libdvdcss"
    d=$(unpack libdvdcss 'libdvdcss-*.tar.bz2')
    overlay libdvdcss "$d"
    configure_make "$d" --disable-doc
    css=--with-libdvdcss
else
    step "libdvdcss source not present; using the built-in CSS module"
    css=--without-libdvdcss
fi

if ! have libdvdread.a; then
    step "libdvdread"
    d=$(unpack libdvdread 'libdvdread_*.orig.tar.bz2')
    configure_make "$d" $css --disable-apidoc
fi

if ! have libdvdnav.a; then
    step "libdvdnav"
    d=$(unpack libdvdnav 'libdvdnav_*.orig.tar.bz2')
    configure_make "$d" --disable-apidoc
fi

# Static archives keep each library's private helpers (str_dup, crypto_init,
# gc_free...) global, and several libraries share those names. Merge each
# library into one object and keep only its public API global, as a shared
# library's export list would.
seal() { # archive pattern...
    local archive=$1 tmp
    shift
    local keep=()
    for pattern in "$@"; do keep+=(--keep-global-symbol="$pattern"); done
    tmp=$(mktemp -d "$work/.seal.XXXXXX")
    "$sdk/bin/ld.lld" -r --whole-archive "$archive" -o "$tmp/sealed.o"
    "$sdk/bin/llvm-objcopy" --wildcard "${keep[@]}" "$tmp/sealed.o"
    rm -f "$archive"
    "$AR" rcs "$archive" "$tmp/sealed.o"
    rm -rf "$tmp"
}
sealed() { [[ -f $prefix/lib/.$1.sealed && ! $prefix/lib/$1.a -nt $prefix/lib/.$1.sealed ]]; }
declare -A exports=(
    [libbluray]="bd_*" [libaacs]="aacs_*" [libbdplus]="bdplus_*" [libudfread]="udfread_*"
    [libdvdnav]="dvdnav_*" [libdvdread]="DVD* ifo* nav* UDF* dvdread_*" [libdvdcss]="dvdcss_*"
)
for lib in "${!exports[@]}"; do
    if ! sealed "$lib"; then
        read -r -a patterns <<< "${exports[$lib]}"
        seal "$prefix/lib/$lib.a" "${patterns[@]}"
        touch "$prefix/lib/.$lib.sealed"
    fi
done

step "done: $prefix"
ls "$prefix/lib"/*.a
