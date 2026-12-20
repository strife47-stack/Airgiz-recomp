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
| 1 | Recompiler (`tools/psxrecomp.py`): all 6 programs → C | ✅ |
| 2 | BIOS (memory, events, files, program loading), interrupts + vsync, timers, DMA, CD-ROM drive, virtual clock paced to 60 Hz | ✅ boot → menu program runs, loads logos from disc |
| 2b | Controller input (SDL) | ⏳ |
| 3 | Graphics: window, PS1 GPU commands → OpenGL, resolution scaling; GTE geometry unit | ⏳ next |
| 4 | Audio + video: SPU, XA music, MDEC/STR cutscenes (intro movie currently stalls) | ⏳ |
| 5 | Settings menu: resolution, window/fullscreen, filtering, frame limit, volume, controls | ⏳ |
| 6 | Game patches: widescreen, 60fps | ⏳ |

## How it works

- `tools/psxrecomp.py` translates each program's MIPS code into C. Real functions
  become C functions; other places execution can arrive at (state-machine
  pointers, setjmp resume points, switch tables) become extra entry points into
  the function that contains them, so loops stay inside one C function.
- `runtime/` replaces the PlayStation: `bios.c` (system calls, interrupt
  delivery, loading the next program), `hw.c` (interrupt controller, DMA,
  timers, virtual clock), `cdrom.c` + `disc.c` (CD drive reading your .bin),
  `gpu.c` (GPU command parsing + VRAM).

## Building

1. Extract the files from your disc image into a folder (7-Zip can open the .bin).
2. `make recomp DISC=<that folder>` then `make -j8`
3. `build/airgiz [--stats] "Ehrgeiz - God Bless the Ring (USA).bin"`

Debug options: `--stats` (once-a-second status), `--trace-bios`, `--trace-hw`,
`--fast` (no 60 Hz pacing), env `AIRGIZ_VRAMDUMP=<dir>` (save VRAM every second).

## Programs on the disc

| File | Module | Role |
|---|---|---|
| SLUS_008.09 | BOOT | boot loader |
| TOP00.EXE | TOP00 | menus |
| EZ00.EXE | EZ00 | main fighting game |
| BATFLG00.EXE / BATPNL00.EXE | BATFLG00 / BATPNL00 | minigames |
| RPG00.EXE | RPG00 | Quest mode |

