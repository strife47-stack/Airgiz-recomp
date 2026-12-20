#!/bin/sh
# Phase 1: recompile the six programs from YOUR extracted disc files and build
# the boot test.  Usage: ./build_phase1.sh <folder with SLUS_008.09, *.EXE>
set -e
D="$1"
for m in SLUS_008.09:BOOT TOP00.EXE:TOP00 EZ00.EXE:EZ00 BATFLG00.EXE:BATFLG00 BATPNL00.EXE:BATPNL00 RPG00.EXE:RPG00; do
  python3 tools/psxrecomp.py "$D/${m%%:*}" "${m##*:}" "gen/${m##*:}"
done
mkdir -p build
gcc -O1 -w -Iruntime -Igen/BOOT runtime/*.c gen/BOOT/*.c -o build/boot_test
echo "Built build/boot_test. Run: build/boot_test \"$D/SLUS_008.09\""
