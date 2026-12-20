# rdesktop-sdl

[![Ubuntu packages](https://github.com/gzivdo/rdesktop-sdl/actions/workflows/ubuntu.yml/badge.svg?branch=sdl3-linux)](https://github.com/gzivdo/rdesktop-sdl/actions/workflows/ubuntu.yml)

A Linux RDP client for Windows desktops. This fork keeps the [rdesktop](https://github.com/rdesktop/rdesktop) protocol implementation and adds an SDL3 frontend for native Wayland and X11. The original Xlib client remains buildable.

[Что улучшилось и как измеряли](doc/changes.ru.md) · [Руководство на русском](doc/SDL3.md)

## Install on Ubuntu

Download the **amd64 .deb** for your Ubuntu release (**24.04**, **26.04** or **26.10**) from [GitHub Releases](https://github.com/gzivdo/rdesktop-sdl/releases/latest). Run these commands in the directory containing just the matching package. Replace USER and HOST with your Windows login and server.

```sh
sudo apt install ./rdesktop-sdl_*.deb
rdesktop-sdl -g 1600x900 -u USER -p - HOST
```

The password is read from the terminal. Add `-r sound:local:pipewire` for audio. To select a display backend explicitly, prefix the command with `SDL_VIDEO_DRIVER=wayland` or `SDL_VIDEO_DRIVER=x11`.

Packages install a stripped `/usr/bin/rdesktop-sdl` and private keymaps under `/usr/share/rdesktop-sdl/`. They can coexist with the Ubuntu `rdesktop` package. The 24.04 build links SDL3 statically. The 26.04 and 26.10 builds use the distribution's SDL3 library.

## What changed

- **Display.** One remote pixel maps to one output pixel, including at fractional desktop scales. Window resizing requests a matching Windows resolution through RDPEDISP. Use `-W` with `-g` for a separate viewport and a fixed remote size.
- **Rendering.** SDL reuses a texture and uploads changed areas. The decoder copies runs of pixels, converts BGR24 with SSSE3 when available and avoids extra copies of MPPC updates.
- **Responsiveness.** The client handles input between drawing batches and while waiting for the rest of a TLS record. This helps when applications refresh many small cells. LAN is advertised by default, with `-o lan=0` to opt out.
- **Keyboard.** Fixed an SDL-specific regression in Num Lock synchronization on connect and focus changes. The client releases stuck modifiers and requests keyboard capture for shortcuts such as Win+R where the compositor allows it. Ctrl+Alt+G toggles capture and `-K` disables it.
- **Desktop integration.** Bidirectional Unicode text clipboard, native PipeWire playback and normal desktop idle blanking. Ctrl+Alt+Enter toggles fullscreen.
- **Diagnostics.** `RDESKTOP_STATS=1` reports frame and input timings. `RDESKTOP_TEXT_LATENCY=1` tracks visible changes near the last click. See the [measurements and limitations](doc/changes.ru.md#замеры).

## Build

On Ubuntu with SDL 3.2 or newer in the archive, install the [build dependencies](doc/SDL3.md#сборка-из-git) and run the following in a checkout.

```sh
./bootstrap
OSTYPE=linux-gnu ./configure --disable-smartcard --with-sound=pipewire
make rdesktop-sdl check-sdl check-latency
```

For a .deb, install the dependencies listed in the [workflow](.github/workflows/ubuntu.yml) for the target Ubuntu release and run `./packaging/build-deb.sh`. The script builds a fresh copy of the tracked files and writes the package to `dist/`. The classic client uses `make rdesktop` and `make install`.

### Releases

Pushing a new tag matching `v*` runs all three package builds. Once all three pass, the workflow publishes the tested packages and `SHA256SUMS` to GitHub Releases. Branch builds and manual runs keep their packages in [Actions](https://github.com/gzivdo/rdesktop-sdl/actions/workflows/ubuntu.yml).

## Scope and security

The SDL frontend supports bitmap updates, drawing orders and plain text clipboard transfer. File and image clipboard transfer, SeamlessRDP and RDPGFX/H.264 are outside its current scope.

### CVEs fixed in this fork

[v1.9.0-sdl.3](https://github.com/gzivdo/rdesktop-sdl/releases/tag/v1.9.0-sdl.3) is the first release of this fork with fixes for three out-of-bounds reads that could crash the client when processing malformed graphics updates.

| CVE | Affected code |
|---|---|
| [CVE-2026-112277](https://security-tracker.debian.org/tracker/CVE-2026-112277) | Decoding colour planes in compressed 32-bit bitmaps |
| [CVE-2026-112278](https://security-tracker.debian.org/tracker/CVE-2026-112278) | Reading uncompressed bitmap cache entries |
| [CVE-2026-112279](https://security-tracker.debian.org/tracker/CVE-2026-112279) | Reading revision 2 bitmap cache entries |

The [upstream project](doc/README.upstream.md) is unmaintained and warns of unresolved security reports. See [security fixes and remaining limitations](doc/security.md) for details. Use trusted servers and verify certificate changes. Automatic certificate acceptance is off by default. See [COPYING](COPYING) for the license.
