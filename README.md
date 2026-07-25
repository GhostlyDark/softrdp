# SoftRDP

Software renderer for the Nintendo 64 Reality Display Processor.

## Overview

SoftRDP renders the RDP pixel pipeline in software, at an accuracy close to
paraLLEl-RDP. The core is written in portable C17, threaded and optimized for
modern CPUs, and presents through OpenGL.

Plugin builds are provided for Project64 and Mupen64Plus.

## Requirements

- Windows
- OpenGL 3.3
- CPU with AVX2 support

## Building

The Project64 plugin is a 32-bit DLL and needs a 32-bit MinGW toolchain
(`i686-w64-mingw32-gcc`); the Mupen64Plus plugin is built with the host
compiler.

```
make pj64          # build32/softrdp-pj64.dll
make mupen64plus   # build/mupen64plus-video-softrdp.dll
make               # both
```

## Installation

**Project64** — copy `softrdp-pj64.dll` into the emulator's `Plugin/GFX`
directory and select it under Options.

**Mupen64Plus** — copy `mupen64plus-video-softrdp.dll` next to the other video
plugins and select it in your frontend.

## Acknowledgements

Built on the understanding of the RDP established by paraLLEl-RDP and by the
angrylion RDP reference plugin: Angrylion, Ville Linde, MooglyGuy and others,
and ata4 for angrylion-rdp-plus.

## License

MIT. Contains code derived from paraLLEl-RDP by Themaister; see
`THIRD_PARTY_NOTICES.md`.
