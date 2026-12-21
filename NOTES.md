# Developer notes / handoff

## Fixed: intro movies (STR) corrupted / stalled
- Cause: libcd's stream code (TOP00 0x80039FB0) turns the CD DMA channel's
  completion interrupt on only for a frame's last sector, with a single BYTE
  read-modify-write of DICR bits 16-23 (0x1F8010F6). hw.c only handled 32-bit
  DICR access, so the bit stayed on, the DMA3 handler (0x8003A158) ran after
  every sector and marked each sector as a complete frame (status 2), and
  StGetNext (0x80039588) handed the player frames after their first sector.
- Fix: byte/halfword access to all DMA registers (hw.c), with DICR flag bits
  acknowledged only where 1 is written.
- Debug: AIRGIZ_STRDBG=1 logs each CD DMA (sector, STR frame/sector, dest);
  AIRGIZ_WATCH=<lo>-<hi> with AIRGIZ_WATCH_MAX=<n> logs RAM writes.

## Useful tools
- tools/snapshot_patch.py + tools/mipsref.py: diff a recompiled function
  against the reference interpreter from a saved snapshot.
- Env: AIRGIZ_SCREENSHOTS, AIRGIZ_INPUT, AIRGIZ_WAV, AIRGIZ_JTRACE,
  AIRGIZ_WATCH, AIRGIZ_SIODBG, AIRGIZ_XADBG, AIRGIZ_MDECDBG, AIRGIZ_IRQDBG.
- `--headless --stats --fast` for quick runs; `--menushot` renders the menu.

## Not done (by request): widescreen, 60fps
