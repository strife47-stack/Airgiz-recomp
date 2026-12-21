<p align="center">
  <img src="assets/banner.png" alt="Airgiz: recompiled for PC" width="100%">
</p>

<p align="center">
  <b>A native PC port of <i>Ehrgeiz: God Bless the Ring</i> (PlayStation, USA, SLUS-00809), built by static recompilation.</b><br>
  The game's MIPS code is translated to C, and a runtime rebuilds the PlayStation hardware on top of SDL2 and OpenGL.
</p>

<p align="center">
  <a href="https://github.com/strife47-stack/Airgiz-recomp/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/strife47-stack/Airgiz-recomp?style=flat-square&color=ff5a1f&label=release"></a>
  <img alt="Platform" src="https://img.shields.io/badge/platform-Windows%20x64-1d2747?style=flat-square">
  <img alt="No game files" src="https://img.shields.io/badge/game%20files-not%20included-d1172e?style=flat-square">
</p>

<p align="center">
  <a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
</p>

> **This repo and its releases contain no game code or data.** You need your own copy of the game.
> Setup recompiles *your* disc image on *your* PC, and that output must never be committed or shared.

## Features

| | |
|---|---|
| 🖥️ **Resolution** | 1x (original) to 4x, drawn on your graphics card (OpenGL 3.3), with a CPU fallback |
| ↔️ **True widescreen** | 16:9 with a wider 3D view instead of a stretched picture |
| 🎞️ **120 fps** | experimental: blended in-between frames, while the game itself keeps its 60 fps speed |
| ✨ **Texture filtering** | optional bilinear smoothing for 3D textures; menus and text stay sharp |
| ⚡ **Fast loading** | data reads at 16x disc speed; music and movies still stream in real time |
| 🎮 **Controls** | keyboard and any SDL gamepad, 2 players, remappable in game |
| 🔊 **Audio** | full sound chip rebuild: 24 voices, envelopes, streamed music, reverb, separate music volume |
| 💾 **Memory card** | saves to a regular file (`memcard1.mcd`) |
| ⏩ **Extras** | skip the startup logos, fast-forward (hold Tab), screenshots (F12), pause in the background, VSync |

Press **F1** (or the gamepad's Guide/Home button) in game for the settings menu.

## Getting started

**With [RecompLauncher](https://recomplauncher.com):** pick your disc image when asked. Setup recompiles it in a few seconds and the game starts.

**By hand:**
1. Download the zip from [Releases](https://github.com/strife47-stack/Airgiz-recomp/releases/latest) and unzip it.
2. Put your `.bin` and `.cue` in the same folder and double-click `airgiz-setup.exe`.
   It builds `game.dll` from your disc.
3. Double-click `airgiz.exe`.

Your disc should match the known good dump: `Ehrgeiz - God Bless the Ring (USA).bin`, 697,565,568 bytes, CRC32 `25031F7D`.

### Controls

| PlayStation | Keyboard |
|---|---|
| D-pad | Arrow keys |
| ✕ ○ □ △ | Z X A S |
| L1 R1 / L2 R2 | Q W / E R |
| Start / Select | Enter / Backspace |
| Settings · Fullscreen · Fast-forward · Screenshot · Performance readout | F1 · F11 · Tab (hold) · F12 · F3 |

## Status

| Part | State |
|---|---|
| Boot, menus, Arcade, VS, Practice, Battle Quest, mini games | ✅ playable |
| Graphics (GPU and CPU renderers, GTE, up to 4x, widescreen, filtering) | ✅ |
| Sound (voices, streamed music, reverb) | ✅ |
| Memory card saves | ✅ |
| 120 fps interpolation | 🧪 experimental (drops to 60 fps in very busy scenes instead of slowing down) |
| Intro and attract movies | ✅ (can be skipped in the settings) |

## How it works

- **Recompiler**, `tools/psxrecomp.c` (C) / `tools/psxrecomp.py` (Python, byte-identical output): translates each of the game's six programs from MIPS to C. Functions become C functions; other places execution can arrive at (state-machine pointers, setjmp resume points, switch tables) become extra entry points, so loops stay inside one C function. Load delay slots are handled exactly.
- **Runtime**, `runtime/`: rebuilds the PlayStation.
  - `bios.c`: system calls, interrupts, controllers and loading the next program
  - `hw.c`: DMA, timers and the virtual clock
  - `cdrom.c` + `disc.c`: reads your `.bin`
  - `gpu.c` + `gl.c`: GPU, software and OpenGL
  - `gte.c`: geometry coprocessor
  - `spu.c`: sound
  - `mdec.c`: movies
  - `platform.c`: window, input and settings menu
- **Renderer**: every draw is rendered at native 1x on the CPU, so the PlayStation's video memory stays exact for effects that read it back. At higher resolutions, the same draws are replayed on the GPU. There, the PlayStation's video memory is a 16-bit integer texture, and palettes, texture windows, blend modes and mask bits run in the shader.
- **Launcher builds**: releases ship `airgiz.exe`, `airgiz-setup.exe` and the small [TinyCC](https://bellard.org/tcc/) compiler. Setup reads the player's disc, recompiles it, and compiles the result into `game.dll`, which `airgiz.exe` loads at start (`recomplauncher.json`).
- **Hooks**: `tools/hooks.txt` lets runtime code take over game functions (the movie player, the error screen).
- **Interpreter**: `runtime/interp.c` is a fallback MIPS interpreter for code the game loads into RAM at run time (practice mode uses one).

## Building from source

1. Extract the files from your disc image into a folder (7-Zip can open the `.bin`).
2. `make recomp DISC=<that folder>`, then `make -j8`.
3. `build/airgiz "Ehrgeiz - God Bless the Ring (USA).bin"`

Needs SDL2 (`libsdl2-dev` on Linux, MinGW + SDL2 for Windows: `make windows SDL_WIN=...`).
Launcher release: `make release-windows SDL_WIN=... TCC_SRC=<tinycc tree after make cross-x86_64-win32> TCC_WIN=<tinycc tree built for Windows>`.

<details>
<summary>Debug options</summary>

`--headless`, `--stats` (once-a-second status), `--trace-bios`, `--trace-hw`, `--fast` (no 60 Hz pacing), `--scale=N`, `--data-dir=DIR`, `--game=game.dll`.
Environment: `AIRGIZ_SCREENSHOTS=<dir>` (+ `AIRGIZ_SCREENSHOT_EVERY=<frames>`), `AIRGIZ_INPUT="600:start,610:-"` (scripted buttons), `AIRGIZ_VRAMDUMP=<dir>`, `AIRGIZ_WATCH=<hexlo>-<hexhi>` (log writes to a RAM range), `AIRGIZ_WAV=<file.wav>` (record audio), `AIRGIZ_SPUONLY=voices|xa`, `AIRGIZ_NOGL=1`, `AIRGIZ_FASTLOAD=1`, `AIRGIZ_INTERPDBG=1`.
`tools/mipsref.py` is a reference MIPS interpreter used to check the recompiler, and `tools/snapshot_patch.py` saves the snapshots it replays.
</details>

### Programs on the disc

| File | Module | Role |
|---|---|---|
| SLUS_008.09 | BOOT | boot loader |
| TOP00.EXE | TOP00 | menus |
| EZ00.EXE | EZ00 | main fighting game |
| BATFLG00.EXE / BATPNL00.EXE | BATFLG00 / BATPNL00 | mini games |
| RPG00.EXE | RPG00 | Battle Quest |

## Credits and legal

Airgiz recomp is an unofficial fan project. It isn't affiliated with or endorsed by Square Enix or DreamFactory. *Ehrgeiz* and *God Bless the Ring* are trademarks of their respective owners. No game code, data or artwork is included: the logo and icons here are original work.

Bundled in releases: [SDL2](https://libsdl.org) (zlib license) and [TinyCC](https://bellard.org/tcc/) (LGPL 2.1, license in `tcc/COPYING-TinyCC.txt`).
