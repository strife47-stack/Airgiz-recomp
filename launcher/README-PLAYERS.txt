Ehrgeiz: God Bless the Ring - native PC recompilation
=====================================================

This download contains NO game code or data. You need your own copy of the
game: a disc image of the USA PlayStation release (SLUS-00809), as .bin/.cue.

With RecompLauncher
  Pick your disc image when the launcher asks. Setup recompiles the game from
  your disc (a few seconds) and then it starts. Saves and settings are kept in
  the launcher's data folder.

Without the launcher
  1. Drag your .bin (or .cue) file onto airgiz-setup.exe. It builds game.dll
     in this folder from your disc.
  2. Put the .bin file in this folder and double-click airgiz.exe
     (or drag the .bin onto airgiz.exe).

In game: F1 (or the gamepad's Guide/Home button) opens the settings:
resolution, widescreen, 120 fps, texture filtering, fast loading, controls...
Tab (hold) = fast-forward, F12 = screenshot, F11 = fullscreen,
F3 = performance readout in the console window (for bug reports).

What's inside
  airgiz.exe          the game's runtime (PlayStation hardware rebuilt as PC code)
  airgiz-setup.exe    recompiles your disc into game.dll
  tcc\, libtcc.dll    TinyCC, the small C compiler setup uses (LGPL, see tcc\COPYING-TinyCC.txt)
  sdk\                headers setup compiles against
  SDL2.dll            window, sound and gamepads (zlib license)
