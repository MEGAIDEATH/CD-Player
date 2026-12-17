<p align="center"><img src="sce_sys/icon0.png" width="112" alt="UHD Player icon"></p>

# UHD Player

**DVD, Blu-ray and 4K Ultra HD Blu-ray on a PS5 without a disc drive.**

UHD Player is a native PS5 homebrew app that plays video discs from an external
USB optical drive. It is built on [CD Player](https://github.com/MEGAIDEATH/CD-Player)
and keeps its design language: a black room, a dot-matrix interface, one accent
colour and a disc that turns while you choose.

![Disc page](docs/screenshots/home.png)

## Features

- **DVD, Blu-ray and UHD Blu-ray** from a USB drive (the internal drive is never used).
- **Disc menus**: DVD menus with button highlights, and Blu-ray HDMV menus with
  their graphics. Every disc also has the app's own **title list**, with the main
  feature marked. Blu-ray menus written in Java (BD-J) can't run on the PS5; those
  discs open with the title list and say why.
- **Regions**: the app reads which regions each disc allows (from the DVD's VMG,
  or the region checks in a Blu-ray's movie objects) and plays it as an allowed
  region, preferring yours. If the guess is wrong, **set the region for that
  disc** in Settings; it is remembered by disc ID. Title-list playback of a
  Blu-ray skips region checks altogether.
- **Decryption**: CSS (libdvdcss), AACS and AACS 2.0 (libaacs, with your
  KEYDB.cfg) and BD+ (libbdplus) through the drive's own commands.
- **Video**: HEVC 10-bit, H.264, VC-1 and MPEG-2 in software, converted and
  scaled on the GPU (Catmull-Rom). HDR10/HLG is tone-mapped to SDR with the
  BT.2390 curve, BT.2020 → BT.709, with adjustable brightness. Interlaced DVD and
  1080i are deinterlaced (bwdif, full field rate). A Dolby Vision enhancement
  layer is ignored; its HDR10 base layer plays.
- **Audio**: Dolby TrueHD/Atmos, DTS-HD MA, DTS, Dolby Digital (Plus), LPCM and
  MPEG audio, decoded to 7.1 (or stereo) PCM, with audio delay.
- **External subtitles**: SRT, ASS/SSA, WebVTT, MicroDVD and ZIP/RAR archives from
  a USB drive, or found online on **OpenSubtitles.com** and **SubDL**. Rendered by
  libass with HarfBuzz and FriBidi, so **Arabic** is shaped, joined and ordered
  right-to-left, and older Windows-1256 files are detected. Choose the font
  (Noto Sans, Noto Sans/Naskh/Kufi Arabic, Amiri, DejaVu Sans or your own), size,
  colour, outline, shadow, background box and height. Subtitle delay per disc.
- Resume where you stopped, per disc, and the subtitle file you used with it.

| Playback with Arabic subtitles | Audio & subtitles |
| --- | --- |
| ![Player](docs/screenshots/player.png) | ![Panel](docs/screenshots/panel.png) |

| Subtitle style | Online search |
| --- | --- |
| ![Style](docs/screenshots/style.png) | ![Search](docs/screenshots/search.png) |

| Settings | DVD menu (test disc) |
| --- | --- |
| ![Settings](docs/screenshots/settings.png) | ![Menu](docs/screenshots/menu-down.png) |

The screenshots are rendered by the host preview build with the same interface
code and shaders as the PS5 app, playing a generated test DVD.

## Installation

1. Build the app (below) or take `PPSA74826.zip` from a release.
2. Copy the `PPSA74826` folder into `/data/homebrew/`, so that the executable is
   at `/data/homebrew/PPSA74826/eboot.bin`.
3. Have a jailbreak daemon running (see below), then open **UHD Player** from
   Media with the drive empty.

### Jailbreak daemon

UHD Player ships no kernel exploit; it unsandboxes itself at launch through a
resident **etaHEN-protocol** daemon. You need one of these running:

- **etaHEN** — if you already use it, nothing more is needed.
- **Lapy JB Daemon** — bundled in [`daemon/`](daemon/) for consoles without
  etaHEN. Copy `lapy_jb_daemon.elf` and `homebrew.js` to
  `/data/homebrew/lapy_jb/`, launch it once from HBL (or add it to
  `/data/autoload.txt`). Needs kstuff active.

There is no per-app setup: the app finds the daemon by itself. Without one it
still runs, but keeps its library under `/download0` instead of `/data`.

Firmware: the app uses no firmware-specific code, so it runs wherever your
jailbreak, kstuff and daemon run (the current public chain covers 7.00–13.60,
which includes 11.xx–13.xx).

### Keys and services

- **Blu-ray / UHD**: KEYDB.cfg at the root of a USB drive, then *Settings ›
  Import KEYDB.cfg from USB*; or FTP it to `/data/uhdplayer/config/aacs/KEYDB.cfg`.
  UHD discs need LibreDrive-compatible drive firmware and the disc's keys in
  KEYDB.cfg. BD+ discs need `config/bdplus/vm0`.
- **Subtitle services**: free API keys from opensubtitles.com (*API consumers*)
  and subdl.com. Type them in *Settings › Subtitle services*, or import
  `uhdplayer-keys.json` from a USB drive (see README.txt).

## Controls

| Where | Buttons |
| --- | --- |
| Disc page | ✕ play · □ disc menu · △ eject · Options settings |
| Playback | ✕ pause · L1/R1 chapter · L2/R2 −10 s/+30 s · D-pad ←/→ ∓1 min, ↑/↓ ±5 min · L3/R3 subtitle −/+0.1 s · □ disc menu · △ audio, subtitles & screenshot · ○ stop |
| Disc menus | D-pad choose · ✕ select |
| Anywhere | right stick volume · hold Options + ○ quit |

## Build

See [docs/BUILDING.md](docs/BUILDING.md). In short, on Ubuntu 24.04:

```sh
bash tools/setup-host.sh
bash tools/linker-deps.sh
bash tools/setup-media-dependencies.sh   # disc libraries, cross-compiled
bash tools/build-uhdplayer.sh            # dist/PPSA74826.zip
```

## Licence

GPL-3.0-or-later. Third-party components and their licences are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). No decryption keys are included.
