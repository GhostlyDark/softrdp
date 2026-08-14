# SoftRDP

Software renderer for the Nintendo 64 Reality Display Processor.

## Overview

SoftRDP renders the RDP pixel pipeline in software with high accuracy. The core
is written from scratch in portable C17, threaded and optimized for modern CPUs,
and presents through OpenGL.

It builds as a plugin for Project64 and for Mupen64Plus.

## 2x internal resolution

SoftRDP can render at twice the resolution on each axis, so every pixel the
console would draw becomes a small block of four. The whole renderer works at
that higher resolution rather than stretching a finished picture, so edges come
out with real extra detail instead of a smoother version of the same steps.

Games still see what they expect. The image the console itself would have drawn
is kept exactly, with the extra detail carried alongside it, so a game that
reads the screen back gets the picture it was written for.

Turning it on is about four times as much work for the CPU, which makes
threading matter more.

## Requirements

- Windows or Linux
- OpenGL 3.3
- CPU with AVX2 support

## Building

`make` builds the Mupen64Plus plugin with the host compiler. On Windows it also
builds the Project64 plugin, which is a 32-bit DLL by definition and needs a
32-bit MinGW toolchain (`i686-w64-mingw32-gcc`).

```
make mupen64plus   # build/mupen64plus-video-softrdp.dll, build/linux/...so
make pj64          # build32/softrdp-pj64.dll (Windows only)
make               # everything available on this host
```

## Installation

**Project64** — copy `softrdp-pj64.dll` into the emulator's `Plugin/GFX`
directory and select it under Options.

**Mupen64Plus** — copy `mupen64plus-video-softrdp.dll` (or `.so`) next to the
other video plugins and select it in your frontend.

## Configuration

There are two settings, the same in both plugins.

`Threaded` spreads the work across all of your CPU cores. It is on by default.
Set it to 0 to render on a single core.

`Scale` sets the internal resolution. It is 1 by default, which is what the
console drew. Set it to 2 for twice the resolution on each axis, as described
above. Anything outside that range is quietly brought back into it.

Both settings are read when a game is loaded, so a change takes effect the next
time you load one.

**Project64** reads `softrdp.ini` next to the plugin DLL. The file is written
with its defaults the first time the plugin runs:

```ini
[SoftRDP]
Threaded=1
Scale=1
```

**Mupen64Plus** reads the `[Video-SoftRDP]` section of `mupen64plus.cfg`. Window
size and fullscreen come from the emulator's own `Video-General` section, as
with any Mupen64Plus video plugin.

## Acknowledgements

Built on the understanding of the RDP established by paraLLEl-RDP and by the
angrylion RDP reference plugin: Angrylion, Ville Linde, MooglyGuy and others,
and ata4 for angrylion-rdp-plus.

## License

MIT. Contains material derived from paraLLEl-RDP by Themaister; see
`THIRD_PARTY_NOTICES.md`.
