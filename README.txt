UHD Player - PPSA74826
======================

A native PS5 player for DVD, Blu-ray and 4K Ultra HD Blu-ray discs from an
external USB optical drive. It appears in the Media section of the home screen.

INSTALLATION
Copy the PPSA74826 folder into /data/homebrew so that eboot.bin is at
/data/homebrew/PPSA74826/eboot.bin. Start the console with the drive empty,
then insert a disc.

DECRYPTION
DVDs: nothing to install (libdvdcss).
Blu-ray and UHD: put KEYDB.cfg at the root of a USB drive and choose
Settings > Import KEYDB.cfg from USB, or copy it by FTP to
  /data/uhdplayer/config/aacs/KEYDB.cfg
(/download0/uhdplayer/config/aacs/KEYDB.cfg when the app runs without /data
access). UHD discs need a drive with LibreDrive-compatible firmware and keys
for the disc in KEYDB.cfg. BD+ discs also need the vm0 folder in
.../config/bdplus/vm0.

SUBTITLES
Triangle during playback opens Audio & subtitles: disc tracks, files from a
USB drive (SRT, ASS, SSA, VTT, SUB, or a ZIP), and online search on
OpenSubtitles.com and SubDL. Both services need a free API key: enter it in
Settings > Subtitle services, or put uhdplayer-keys.json at the root of a USB
drive and choose Import keys from USB:
  {"opensubtitles_api_key": "...", "opensubtitles_username": "...",
   "opensubtitles_password": "...", "subdl_api_key": "..."}
Your own .ttf/.otf fonts can go in /data/uhdplayer/fonts.

CONTROLS
Disc page: Cross play, Square disc menu, Triangle eject, Options settings.
Playback: Cross pause, L1/R1 chapter, L2/R2 -10 s/+30 s, D-pad left/right
-1/+1 min, up/down +5/-5 min, Square disc menu, Triangle audio & subtitles,
Options settings, Circle stop. Right stick: volume.
Disc menus: D-pad and Cross. Hold Options and press Circle to quit.

REGIONS
The app reads which regions a disc allows and plays it as one of them; your
preferred regions are in Settings. If a disc still refuses, change the region
for that disc in Settings > This disc > Region; the choice is remembered.
Blu-ray titles chosen from the title list play without region checks.

LIMITS
Blu-ray menus written in Java (BD-J) cannot run on the PS5; those discs open
with the title list. HDR10 is tone-mapped to SDR. Dolby TrueHD/Atmos, DTS-HD
and others are decoded to 7.1 PCM.

Logs: /data/uhdplayer/session.log. Licenses: THIRD_PARTY_NOTICES.md, licenses/.
