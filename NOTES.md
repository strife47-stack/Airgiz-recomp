# Developer notes / handoff

## Open bug: intro movies (STR) corrupt after ~3 frames
- Movies are skipped by default (hook on TOP00 0x80021D88, setting `movies`).
- Drive delivers every sector at a fixed 150/s cadence; the player decodes each
  frame only after its last sector arrived (checked by timeline).
- But the unpacker (DecDCTvlc, TOP00 0x800435B8, verified correct against
  tools/mipsref.py) reads frame data that has already been overwritten by
  later sectors (e.g. frame 3's slot holds sector 278156 = frame 4 data).
- So the libcd stream ring-buffer bookkeeping (StGetNext/StFreeRing, CD data
  callback choosing DMA destinations) goes out of step with the drive model.
  Next step: watch writes to the ring's status/pointer variables and compare
  the callback's chosen destination with the frame the player holds.

## Useful tools
- tools/snapshot_patch.py + tools/mipsref.py: diff a recompiled function
  against the reference interpreter from a saved snapshot.
- Env: AIRGIZ_SCREENSHOTS, AIRGIZ_INPUT, AIRGIZ_WAV, AIRGIZ_JTRACE,
  AIRGIZ_WATCH, AIRGIZ_SIODBG, AIRGIZ_XADBG, AIRGIZ_MDECDBG, AIRGIZ_IRQDBG.
- `--headless --stats --fast` for quick runs; `--menushot` renders the menu.

## Not done (by request): widescreen, 60fps
