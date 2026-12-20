#!/usr/bin/env python3
"""Debug helper: wrap one recompiled function so its Nth call saves CPU/RAM
before and after to /tmp/snap_*.bin, then exits. Compare with:

  tools/mipsref.py /tmp/snap_in_cpu.bin /tmp/snap_in_ram.bin \
      /tmp/snap_in_scratch.bin /tmp/snap_out_ram.bin <ADDR> /tmp/snap_out_cpu.bin

Usage: snapshot_patch.py <gen dir> <MODULE> <ADDR hex> [call number]
Re-run `make recomp` afterwards to undo.
"""
import glob
import re
import sys

gen, mod, addr = sys.argv[1], sys.argv[2], sys.argv[3].upper()
nth = int(sys.argv[4]) if len(sys.argv) > 4 else 1
name = f"{mod}_{addr}"
for path in glob.glob(f"{gen}/{mod}/{mod}_*.c"):
    s = open(path).read()
    plain = re.search(rf"^void {name}\(CPU \*c\) \{{$", s, re.M)
    wrapper = re.search(rf"^void {name}\(CPU \*c\) \{{ (.*) \}}$", s, re.M)
    if not plain and not wrapper:
        continue
    if plain:
        s = s.replace(plain.group(0), f"static void {name}_snapinner(CPU *c) {{", 1)
        inner = f"{name}_snapinner(c);"
    else:
        inner = wrapper.group(1)
        s = s.replace(wrapper.group(0), f"/* {name} wrapped for snapshot */", 1)
    s += f"""
#include <stdio.h>
#include <stdlib.h>
static void snap_save(const char *p, const void *d, size_t n) {{ FILE *f = fopen(p, "wb"); fwrite(d, 1, n, f); fclose(f); }}
void {name}(CPU *c) {{
    static int calls;
    if (++calls != {nth}) {{ {inner} return; }}
    snap_save("/tmp/snap_in_ram.bin", psx_ram, sizeof psx_ram);
    snap_save("/tmp/snap_in_cpu.bin", c, sizeof *c);
    snap_save("/tmp/snap_in_scratch.bin", psx_scratch, sizeof psx_scratch);
    {{ extern int psx_jtrace; psx_jtrace = getenv("AIRGIZ_JTRACE") != NULL; }}
    {inner}
    {{ extern int psx_jtrace; psx_jtrace = 0; }}
    snap_save("/tmp/snap_out_ram.bin", psx_ram, sizeof psx_ram);
    snap_save("/tmp/snap_out_cpu.bin", c, sizeof *c);
    fprintf(stderr, "[snap] {name} call {nth} saved\\n");
    exit(0);
}}
"""
    open(path, "w").write(s)
    print(f"patched {path}")
    break
else:
    sys.exit(f"{name} not found")
