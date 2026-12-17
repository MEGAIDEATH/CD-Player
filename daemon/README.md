# Jailbreak daemon for UHD Player

UHD Player carries no kernel exploit. It unsandboxes itself at launch by
asking a resident jailbreak daemon, over the **etaHEN jailbreak-on-demand
protocol**: the app writes its PID to `/download0/etahen_jailbreak` inside its
own sandbox, the daemon bumps the process credentials and escapes the sandbox,
then deletes the request.

You need **one** such daemon running on the console. Either works:

- **etaHEN** — if you already run it, UHD Player needs nothing extra here.
- **Lapy JB Daemon** — bundled in this folder for consoles without etaHEN.

## Using the bundled Lapy JB Daemon

`lapy_jb_daemon.elf` is the upstream v1.2 build (multi-firmware 3.00–12.00 via
`ps5-payload-sdk` + kstuff). Requirements: a jailbroken PS5 with **kstuff**
active and a Homebrew Launcher (HBL) or `autoload.txt`.

1. Copy `lapy_jb_daemon.elf` and `homebrew.js` into `/data/homebrew/lapy_jb/`
   on the console.
2. Open HBL, launch **"lapy Jb daemon"** — a "Lapy JB Daemon active"
   notification appears. (Or add its path to `/data/autoload.txt` to start it
   at every boot.)
3. Launch UHD Player. It self-unsandboxes and uses `/data` for its library,
   settings and cache. With no daemon it still runs, but keeps its data under
   `/download0` instead.

If the very first launch fails on a timing race, relaunch UHD Player once.

## Credits and licence

The daemon and its `offsets_v940` multi-firmware module are by **Arksama
(Team PHU)**, built on **libhijacker** (illusion + LightingMod) and
**ps5-payload-sdk** (John Törnblom). Distributed unmodified under the MIT
licence in `LICENSE`. Full upstream notes are in `UPSTREAM-README.txt`.

To build from source, place `libhijacker` (headers + `libhijacker.a`) under
`extern/libhijacker/`, set `PS5_PAYLOAD_SDK`, and run `make` (see
`UPSTREAM-README.txt`).
