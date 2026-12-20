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
| 1 | Recompiler (`tools/psxrecomp.py`): all 6 programs → C | ✅ ~484k instructions translated, all compile |
| 1 | Boot program runs natively | ✅ runs until it waits on the GPU |
| 2 | Runtime: BIOS calls, interrupts/VSync, timers, CD-ROM from disc image, controller (SDL) | ⏳ next |
| 3 | Graphics: PS1 GPU commands → OpenGL, resolution scaling; GTE geometry unit | ⏳ |
| 4 | Audio: SPU, XA music, STR cutscenes | ⏳ |
| 5 | Settings menu: resolution, window/fullscreen, filtering, frame limit, volume, controls | ⏳ |
| 6 | Game patches: widescreen, 60fps | ⏳ |

## Programs on the disc

| File | Module | Role |
|---|---|---|
| SLUS_008.09 | BOOT | boot loader |
| TOP00.EXE | TOP00 | menus |
| EZ00.EXE | EZ00 | main fighting game |
| BATFLG00.EXE / BATPNL00.EXE | BATFLG00 / BATPNL00 | minigames |
| RPG00.EXE | RPG00 | Quest mode |

## Building (phase 1)

1. Extract the files from your disc image into a folder.
2. `./build_phase1.sh <that folder>`
3. `build/boot_test <that folder>/SLUS_008.09`
