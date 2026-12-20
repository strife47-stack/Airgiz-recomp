# Airgiz-recomp

A native PC port of **Ehrgeiz: God Bless the Ring** (PlayStation, USA, SLUS-00809),
built by static recompilation: the game's MIPS code is translated to C
automatically, and a runtime replaces the PlayStation hardware.

**This repo contains no game code or data.** You supply your own disc image;
the C translated from it is generated on your PC into `gen/` and must never be
committed or shared.

## Status

| Phase | What | State |
|---|---|---|
| 1 | Recompiler (`tools/psxrecomp.py`): all 6 programs → C, incl. load-delay-slot semantics | ✅ |
| 2 | BIOS, interrupts + vsync, timers, DMA, CD-ROM, virtual clock paced to 60 Hz | ✅ |
| 3 | Software GPU renderer (native res), GTE, SDL2 window, keyboard + gamepad (BIOS pads and the SIO port) | ✅ menus and 3D fights run; fight → game over → menu loop works |
| 3 | MDEC movie decoder | ⚠️ decodes, but intro movies stall (stream timing bug); movies are skipped by default (`--movies` to try them) |
| 4 | Audio: SPU (24 ADPCM voices, ADSR), XA music from CD, SDL output | ✅ (no reverb, noise or pitch modulation yet) |
| 5 | Settings menu: resolution scaling, window/fullscreen, filtering, frame limit, volume, controls | ⏳ |
| 6 | Game patches: widescreen, 60fps | ⏳ |

## Controls

Keyboard: arrows = D-pad, Z = ✕, X = ○, A = □, S = △, Q/W = L1/R1, E/R = L2/R2,
Enter = Start, Backspace = Select, F11 / Alt+Enter = fullscreen, Esc = quit.
Any SDL-supported gamepad works too.

## Renderer

Every draw is rendered at native 1x on the CPU, so the PS1's video memory stays exact for effects that read it back. When the resolution is above 1x, the same draws are queued and replayed at high resolution on the GPU (`runtime/gl.c`, OpenGL 3.3 core). The PS1 video memory is a 16-bit integer texture, and CLUT lookup, texture windows, blend modes and mask bits run in the shader. Only changed rows are re-uploaded. If OpenGL 3.3 is missing (or `AIRGIZ_NOGL=1` is set), it falls back to the multithreaded CPU high-res renderer.

## RecompLauncher

[Get it on RecompLauncher](https://recomplauncher.com)

Releases contain no game code. `recomplauncher.json` (in `launcher/`, shipped at the top of every release zip) runs `airgiz-setup.exe` as the setup step: it reads the player's own disc image, recompiles it with the C port of the recompiler (`tools/psxrecomp.c`, byte-identical output to `psxrecomp.py`) and compiles the result with the bundled TinyCC into `game.dll`, which `airgiz.exe` loads at start. Saves and settings go to the launcher's data folder (`--data-dir`).

Build the release: `make release-windows SDL_WIN=... TCC_SRC=<tinycc tree with make cross-x86_64-win32> TCC_WIN=<tinycc tree built for Windows>`.

## How it works

- `tools/psxrecomp.py` translates each program's MIPS code into C. Real functions
  become C functions; other places execution can arrive at (state-machine
  pointers, setjmp resume points, switch tables) become extra entry points into
  the function that contains them, so loops stay inside one C function.
- `runtime/` replaces the PlayStation: `bios.c` (system calls, interrupt
  delivery, controllers, loading the next program), `hw.c` (interrupt
  controller, DMA, timers, virtual clock), `cdrom.c` + `disc.c` (CD drive
  reading your .bin), `gpu.c` (GPU commands + software rasterizer), `gte.c`
  (geometry coprocessor), `mdec.c` (movie decoder), `platform.c` (window,
  input, headless screenshots).
- `tools/mipsref.py` is a reference MIPS interpreter used to check the
  recompiler: it re-runs a function from a saved snapshot and diffs memory.
  `tools/snapshot_patch.py` wraps a recompiled function to save that snapshot.
- `runtime/interp.c` is a fallback interpreter for code that isn't in the
  program files: overlays the game loads into RAM at run time (practice
  mode uses one) and anything the recompiler missed.
- `tools/hooks.txt` lets runtime code take over game functions (e.g. the
  movie player, for the skip-movies setting).

## Building

1. Extract the files from your disc image into a folder (7-Zip can open the .bin).
2. `make recomp DISC=<that folder>` then `make -j8`
3. `build/airgiz [--stats] "Ehrgeiz - God Bless the Ring (USA).bin"`

Needs SDL2 (`libsdl2-dev` on Linux; on Windows build with MSYS2/MinGW + SDL2).
Without SDL: `make NO_SDL=1` (headless only).

Debug options: `--headless`, `--stats` (once-a-second status), `--trace-bios`,
`--trace-hw`, `--fast` (no 60 Hz pacing). Env: `AIRGIZ_SCREENSHOTS=<dir>`
(+ `AIRGIZ_SCREENSHOT_EVERY=<frames>`), `AIRGIZ_INPUT="600:start,610:-"`
(scripted buttons), `AIRGIZ_VRAMDUMP=<dir>`, `AIRGIZ_WATCH=<hexlo>-<hexhi>`
(log writes to a RAM range), `AIRGIZ_MDECDBG=1`, `AIRGIZ_WAV=<file.wav>` (record audio), `AIRGIZ_SPUONLY=voices|xa`.

## Programs on the disc

| File | Module | Role |
|---|---|---|
| SLUS_008.09 | BOOT | boot loader |
| TOP00.EXE | TOP00 | menus |
| EZ00.EXE | EZ00 | main fighting game |
| BATFLG00.EXE / BATPNL00.EXE | BATFLG00 / BATPNL00 | minigames |
| RPG00.EXE | RPG00 | Quest mode |

