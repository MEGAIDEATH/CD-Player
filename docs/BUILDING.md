# Build and validation

Build on Ubuntu 24.04 (or WSL). The release is a native PS5 app.

## Host setup

Install Git, Make, Python 3, curl, unzip, tar, pkg-config, perl, flex, bison
and a C/C++ toolchain, then:

```sh
bash tools/setup-host.sh        # Clang 18 and GL packages under build/host-sysroot
bash tools/linker-deps.sh       # PS5 payload SDK, zlib, ps5-opengl, PacBrew ports
```

The ps5-opengl SDK is pinned by SHA-256. Its original GitHub repository is gone;
if the download fails, place `ps5-opengl-sdk-1.0.2.tar.gz` from a mirror (for
example darkxex/ps5-opengl's v1.0.2 release) in `.deps/ps5-opengl/`. The
checksum is verified either way.

## Disc libraries

```sh
bash tools/setup-media-dependencies.sh
```

This takes libbluray, libaacs, libbdplus, libudfread, libdvdread, libdvdnav,
libgcrypt and libgpg-error from Ubuntu's source archive (`apt-get source`, so
`deb-src` must be enabled) and libdvdcss 1.4.3 from download.videolan.org
(put `libdvdcss-1.4.3.tar.bz2` in `.deps/media/src/` if that host is not
reachable). They are cross-compiled with the payload SDK into
`.deps/media/root`. PS5 changes are source files in `tools/media-overrides/`
plus two scripted edits recorded in the script. Each archive is then sealed:
merged into one object with only its public API global, because static
copies of these libraries share private helper names.

FFmpeg, libass, HarfBuzz, FriBidi, FreeType, fontconfig, libarchive and
libxml2 come prebuilt from PacBrew v0.40.2.

## App

```sh
bash tools/build-uhdplayer.sh
```

The folder is `dist/PPSA74826` and the archive `dist/PPSA74826.zip`;
`build/package-validation.json` records the checks. The app carries no kernel
exploit: at launch it unsandboxes itself through a resident etaHEN-protocol
daemon (the bundled [`daemon/`](../daemon/) Lapy JB Daemon, or etaHEN), and
falls back to its `/download0` area if none answers. Nothing extra is built
into the package for that.

## Checks

```sh
make test      # unit checks (ASan/UBSan) and the DVD integration test
make preview   # renders the interface to build/previews/*.png
```

- `tests/core_test.cpp`: Blu-ray region detection from synthetic movie objects,
  region choice, DVD subpicture decoding and button highlights, subtitle
  encodings (UTF-8, Windows-1256, Windows-1252), disc title cleaning, settings
  and per-disc store round trips, and the MMC hooks used by libdvdcss/libaacs.
- `tests/engine_host_test.cpp` with `tests/make-test-dvd.sh`: a generated DVD
  (two titles, chapters, a two-button menu) through the cached reader, the same
  patched libdvdcss/libdvdread/libdvdnav, the playback engine and libass. It checks
  titles, playback and clock, seeking, chapters, pause, the menu, button
  highlight movement and activation, and Arabic rendering. The host libraries
  come from `tools/setup-host-media.sh`.

These checks do not involve a PS5, a USB drive, an encrypted disc, a Blu-ray
structure or the subtitle services' live APIs. Those need testing on the console.
