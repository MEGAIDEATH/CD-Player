# Third-party notices

## UHD Player

UHD Player is a native PS5 application, identified as PPSA74826. It is
distributed under GPL-3.0-or-later (licenses/GPL-3.0.txt).

- Based on CD Player (PPSA98427) by LoZazaMastro/Andrea: its interface design,
  dot-matrix icons and USB drive access, which in turn come from PSSwanStation by
  Press5elect. PSSwanStation's required additional attribution terms are kept in
  licenses/PSSwanStation-ADDITIONAL-TERMS.txt.
- ps5-homebrew-ui and PS5 Native App Boilerplate by BlackBearReloaded provide the
  interface toolkit and the native application foundation (GPL-3.0-or-later).
- ps5-opengl includes Mesa and OpenGNM PSBC; see licenses/PS5-OpenGL and
  licenses/PS5-OpenGL-NOTICES.md.

### Disc playback (built from source by tools/setup-media-dependencies.sh)

| Library | Version | License | Changes for the PS5 |
| --- | --- | --- | --- |
| libbluray | 1.3.4 | LGPL-2.1-or-later | static loader for libaacs/libbdplus (tools/media-overrides) |
| libaacs | 0.11.1 | LGPL-2.1-or-later | drive commands through the app's USB backend; works without a device path |
| libbdplus | 0.2.0 | LGPL-2.1-or-later | build fix only |
| libudfread | 1.1.2 | LGPL-2.1-or-later | none |
| libdvdread | 6.1.3 | GPL-2.0-or-later | none |
| libdvdnav | 6.1.1 | GPL-2.0-or-later | none |
| libdvdcss | 1.4.3 | GPL-2.0-or-later | CSS commands through the app's USB backend (tools/media-overrides) |
| libgcrypt | 1.10.3 | LGPL-2.1-or-later | none (reduced algorithm set) |
| libgpg-error | 1.47 | LGPL-2.1-or-later | none |

Sources come from Ubuntu 24.04's archive and download.videolan.org; the full
texts are in licenses/. Each library is linked statically; its modified source
files are in tools/media-overrides and the build script records every change.
No decryption keys are included: AACS keys (KEYDB.cfg) and BD+ data are
supplied by the user.

### Video, audio and subtitles (PacBrew v0.40.2 prebuilt ports)

FFmpeg 7.0 (built with --enable-gpl --enable-version3: GPL-3.0-or-later),
x264 (GPL-2.0-or-later), libass (ISC), HarfBuzz (MIT), FriBidi
(LGPL-2.1-or-later), FreeType (FreeType License), fontconfig (MIT), Expat (MIT),
libpng (libpng License), bzip2 (BSD-style), libarchive (BSD-2-Clause), libxml2
(MIT), XZ/liblzma (public domain/BSD), GNU libiconv (LGPL-2.1-or-later), curl,
OpenSSL, libpsl, zstd and zlib (licenses in licenses/).

### Fonts

- Doto by Oliver Lalan is the UI typeface; Inter provides fallback glyphs
  (SIL Open Font License 1.1).
- Subtitle fonts: Noto Sans, Noto Sans Arabic, Noto Naskh Arabic and Noto Kufi
  Arabic (SIL OFL 1.1, Google), Amiri by Khaled Hosny (SIL OFL 1.1) and DejaVu
  Sans (Bitstream Vera License and public domain). Their licenses are in
  assets/subtitle-fonts and licenses/.

### Other

- The bundled jailbreak daemon in `daemon/` is the Lapy JB Daemon v1.2 by
  Arksama (Team PHU), built on libhijacker (illusion + LightingMod) and
  ps5-payload-sdk (John Törnblom), redistributed unmodified under the MIT
  licence (`daemon/LICENSE`). The app itself only speaks its etaHEN-compatible
  request protocol and contains none of its code.
- nlohmann/json (MIT) and stb (MIT/public domain) are accompanied by their
  licenses.
- Subtitle search uses the OpenSubtitles.com and SubDL APIs with keys that the
  user provides; no service keys are included.
