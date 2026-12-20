/* psxrecomp as a library (C port of psxrecomp.py) */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { const char *mod; uint32_t addr; const char *fn; } PsxHook;

/* Recompile one PS-X EXE into C files in outdir (which must exist).
 * Returns the number of files written, 0 on failure. */
int psxrecomp_module(const uint8_t *data, size_t len, const char *mod, const char *outdir,
                     const PsxHook *hooks, int nhooks, char *summary, size_t summary_n);
