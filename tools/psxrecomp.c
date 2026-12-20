/* psxrecomp - static recompiler for PlayStation (MIPS R3000A) PS-X EXE files.
 *
 * C port of psxrecomp.py with byte-identical output, so the player's setup can
 * recompile their own disc without Python. The output is generated from the
 * player's disc and contains the game's code: never commit or share it.
 *
 * As a program: psxrecomp <input.exe> <module_name> <out_dir>
 * As a library: psxrecomp_module() (used by the launcher setup tool). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "psxrecomp.h"

/* ------------------------------------------------------------ helpers */
typedef struct { char *p; size_t n, cap; } Buf;
static void bputs(Buf *b, const char *s) {
    size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) { b->cap = (b->n + l + 1) * 2 + 4096; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, s, l + 1); b->n += l;
}
static void bprintf(Buf *b, const char *fmt, ...) {
    char tmp[4096]; va_list ap; va_start(ap, fmt); vsnprintf(tmp, sizeof tmp, fmt, ap); va_end(ap); bputs(b, tmp);
}
/* growable list of addresses */
typedef struct { uint32_t *v; int n, cap; } List;
static void lpush(List *l, uint32_t x) { if (l->n == l->cap) { l->cap = l->cap * 2 + 64; l->v = realloc(l->v, sizeof(uint32_t) * (size_t)l->cap); } l->v[l->n++] = x; }
static int cmpu(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }

/* ------------------------------------------------------------ the executable */
static const uint8_t *text; static uint32_t base, endaddr, pc0, gp0, nwords;
static int inside(uint32_t a) { return a >= base && a < endaddr && (a & 3) == 0; }
static uint32_t word(uint32_t a) { const uint8_t *p = text + (a - base); return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t widx(uint32_t a) { return (a - base) >> 2; }

/* instruction fields */
#define OP(i) ((i) >> 26)
#define RS(i) (((i) >> 21) & 31)
#define RT(i) (((i) >> 16) & 31)
#define RD(i) (((i) >> 11) & 31)
#define SA(i) (((i) >> 6) & 31)
#define FN(i) ((i) & 63)
#define IMM(i) ((i) & 0xFFFF)
#define SIMM(i) ((int32_t)(int16_t)((i) & 0xFFFF))
#define TGT(i) (((i) & 0x3FFFFFF) << 2)

static int is_branch(uint32_t i) {
    uint32_t op = OP(i);
    if (op == 0 && (FN(i) == 8 || FN(i) == 9)) return 1;
    if (op == 1 && (RT(i) == 0 || RT(i) == 1 || RT(i) == 16 || RT(i) == 17)) return 1;
    return op >= 2 && op <= 7;
}
static int is_load(uint32_t op) { return op >= 32 && op <= 38; }

/* registers an instruction reads, as a bit mask (r0 excluded) */
static uint32_t reads(uint32_t i) {
    uint32_t op = OP(i), fn = FN(i), r = 0, rs = 1u << RS(i), rt = 1u << RT(i);
    if (op == 0) {
        if (fn == 0 || fn == 2 || fn == 3) r = rt;
        else if (fn == 8 || fn == 9 || fn == 17 || fn == 19) r = rs;
        else if (fn == 12 || fn == 13 || fn == 16 || fn == 18) r = 0;
        else r = rs | rt;
    } else if (op == 1 || op == 6 || op == 7 || (op >= 8 && op <= 14)) r = rs;
    else if (op == 4 || op == 5) r = rs | rt;
    else if (op == 32 || op == 33 || op == 35 || op == 36 || op == 37 || op == 50) r = rs;
    else if (op == 34 || op == 38) r = rs | rt;
    else if (op == 40 || op == 41 || op == 42 || op == 43 || op == 46 || op == 58) r = rs | rt;
    else if (op == 16 && RS(i) == 4) r = rt;
    else if (op == 18 && (RS(i) == 4 || RS(i) == 6)) r = rt;
    return r & ~1u;
}
/* register written (0 = none) */
static int writes(uint32_t i) {
    uint32_t op = OP(i), fn = FN(i);
    if (op == 0) {
        if (fn == 8 || fn == 12 || fn == 13 || fn == 17 || fn == 19 || (fn >= 24 && fn <= 27)) return 0;
        return (int)RD(i);
    }
    if (op == 1) return (RT(i) == 16 || RT(i) == 17) ? 31 : 0;
    if (op == 3) return 31;
    if ((op >= 8 && op <= 15) || is_load(op)) return (int)RT(i);
    if ((op == 16 || op == 18) && (RS(i) == 0 || RS(i) == 2)) return (int)RT(i);
    return 0;
}
static int load_delay_hazard(uint32_t i, uint32_t nxt) {
    if (!is_load(OP(i)) || RT(i) == 0) return 0;
    if ((OP(nxt) == 34 || OP(nxt) == 38) && RT(nxt) == RT(i)) return 0;
    return (reads(nxt) >> RT(i)) & 1;
}
static int looks_like_prologue(uint32_t a) {
    uint32_t i = word(a);
    return OP(i) == 9 && RS(i) == 29 && RT(i) == 29 && SIMM(i) < 0;
}

/* ------------------------------------------------------------ hooks */
typedef struct { const char *mod; uint32_t addr; const char *fn; } Hook;
static const Hook *hooks; static int nhooks;
static const char *find_hook(const char *mod, uint32_t a) {
    for (int k = 0; k < nhooks; k++) if (!strcmp(hooks[k].mod, mod) && hooks[k].addr == a) return hooks[k].fn;
    return NULL;
}

/* ------------------------------------------------------------ codegen state */
static const char *MOD;
static uint8_t *is_func;          /* final name set (functions + entries) for calls */
static int unknown;

/* per-function sets, cleared with a stamp */
static uint32_t *seen_s, *slot_s, *label_s, *after_s, *pend_s, stamp;
#define IN(set, a) ((a) >= base && (a) < endaddr + 12 && set[widx(a)] == stamp)
#define ADD(set, a) do { if ((a) >= base && (a) < endaddr + 12) set[widx(a)] = stamp; } while (0)
static uint8_t *ext_flag;         /* targets outside their function (accumulated) */

/* jump tables found in the current function */
typedef struct { uint32_t at; List t; } Table;
static Table *tables; static int ntables, captables;

static const char *R(int n, char *buf) { if (n == 0) return "0"; sprintf(buf, "c->r[%d]", n); return buf; }

/* C for a non-branch instruction; *bad set if not translatable */
static void simple(uint32_t a, uint32_t i, char *out, int *bad) {
    uint32_t op = OP(i), rs = RS(i), rt = RT(i), rd = RD(i), sa = SA(i), fn = FN(i);
    int simm = SIMM(i); uint32_t imm = IMM(i);
    char x[24], y[24], ea[64];
    *bad = 0; out[0] = 0;
    if (i == 0) return;
    if (rs) sprintf(ea, "(uint32_t)(c->r[%u] + %d)", rs, simm); else sprintf(ea, "(uint32_t)%d", simm);
#define W(n, ...) do { if (n) { int _l = sprintf(out, "c->r[%u] = ", (unsigned)(n)); _l += sprintf(out + _l, __VA_ARGS__); strcpy(out + _l, ";"); } return; } while (0)
    if (op == 0) {
        switch (fn) {
        case 0: W(rd, "%s << %u", R(rt, x), sa);
        case 2: W(rd, "%s >> %u", R(rt, x), sa);
        case 3: W(rd, "(uint32_t)((int32_t)%s >> %u)", R(rt, x), sa);
        case 4: W(rd, "%s << (%s & 31)", R(rt, x), R(rs, y));
        case 6: W(rd, "%s >> (%s & 31)", R(rt, x), R(rs, y));
        case 7: W(rd, "(uint32_t)((int32_t)%s >> (%s & 31))", R(rt, x), R(rs, y));
        case 12: sprintf(out, "psx_syscall(c, 0x%08X);", a); return;
        case 13: sprintf(out, "psx_break(c, 0x%08X);", a); return;
        case 16: W(rd, "c->hi");
        case 17: sprintf(out, "c->hi = %s;", R(rs, x)); return;
        case 18: W(rd, "c->lo");
        case 19: sprintf(out, "c->lo = %s;", R(rs, x)); return;
        case 24: sprintf(out, "psx_mult(c, %s, %s);", R(rs, x), R(rt, y)); return;
        case 25: sprintf(out, "psx_multu(c, %s, %s);", R(rs, x), R(rt, y)); return;
        case 26: sprintf(out, "psx_div(c, %s, %s);", R(rs, x), R(rt, y)); return;
        case 27: sprintf(out, "psx_divu(c, %s, %s);", R(rs, x), R(rt, y)); return;
        case 32: case 33: W(rd, "%s + %s", R(rs, x), R(rt, y));
        case 34: case 35: W(rd, "%s - %s", R(rs, x), R(rt, y));
        case 36: W(rd, "%s & %s", R(rs, x), R(rt, y));
        case 37: W(rd, "%s | %s", R(rs, x), R(rt, y));
        case 38: W(rd, "%s ^ %s", R(rs, x), R(rt, y));
        case 39: W(rd, "~(%s | %s)", R(rs, x), R(rt, y));
        case 42: W(rd, "(int32_t)%s < (int32_t)%s", R(rs, x), R(rt, y));
        case 43: W(rd, "%s < %s", R(rs, x), R(rt, y));
        }
    }
    else if (op == 8 || op == 9) W(rt, "%s + %d", R(rs, x), simm);
    else if (op == 10) W(rt, "(int32_t)%s < %d", R(rs, x), simm);
    else if (op == 11) W(rt, "%s < (uint32_t)%d", R(rs, x), simm);
    else if (op == 12) W(rt, "%s & 0x%X", R(rs, x), imm);
    else if (op == 13) W(rt, "%s | 0x%X", R(rs, x), imm);
    else if (op == 14) W(rt, "%s ^ 0x%X", R(rs, x), imm);
    else if (op == 15) W(rt, "0x%X", imm << 16);
    else if (op == 16) {
        if (rs == 0) W(rt, "psx_mfc0(c, %u)", rd);
        if (rs == 4) { sprintf(out, "psx_mtc0(c, %u, %s);", rd, R(rt, x)); return; }
        if (rs == 16 && fn == 16) { strcpy(out, "psx_rfe(c);"); return; }
    } else if (op == 18) {
        if (rs == 0) W(rt, "gte_mfc2(c, %u)", rd);
        if (rs == 2) W(rt, "gte_cfc2(c, %u)", rd);
        if (rs == 4) { sprintf(out, "gte_mtc2(c, %u, %s);", rd, R(rt, x)); return; }
        if (rs == 6) { sprintf(out, "gte_ctc2(c, %u, %s);", rd, R(rt, x)); return; }
        if (rs & 16) { sprintf(out, "gte_cmd(c, 0x%X);", i & 0x1FFFFFF); return; }
    }
    else if (op == 32) W(rt, "(uint32_t)(int8_t)mem_r8(c, %s)", ea);
    else if (op == 33) W(rt, "(uint32_t)(int16_t)mem_r16(c, %s)", ea);
    else if (op == 34) W(rt, "psx_lwl(c, %s, %s)", ea, R(rt, x));
    else if (op == 35) W(rt, "mem_r32(c, %s)", ea);
    else if (op == 36) W(rt, "mem_r8(c, %s)", ea);
    else if (op == 37) W(rt, "mem_r16(c, %s)", ea);
    else if (op == 38) W(rt, "psx_lwr(c, %s, %s)", ea, R(rt, x));
    else if (op == 40) { sprintf(out, "mem_w8(c, %s, (uint8_t)%s);", ea, R(rt, x)); return; }
    else if (op == 41) { sprintf(out, "mem_w16(c, %s, (uint16_t)%s);", ea, R(rt, x)); return; }
    else if (op == 42) { sprintf(out, "psx_swl(c, %s, %s);", ea, R(rt, x)); return; }
    else if (op == 43) { sprintf(out, "mem_w32(c, %s, %s);", ea, R(rt, x)); return; }
    else if (op == 46) { sprintf(out, "psx_swr(c, %s, %s);", ea, R(rt, x)); return; }
    else if (op == 50) { sprintf(out, "gte_mtc2(c, %u, mem_r32(c, %s));", rt, ea); return; }
    else if (op == 58) { sprintf(out, "mem_w32(c, %s, gte_mfc2(c, %u));", ea, rt); return; }
#undef W
    *bad = 1;
    sprintf(out, "psx_bad(c, 0x%08X, 0x%08X);", a, i);
}
static int known(uint32_t i) { char s[256]; int bad; simple(0, i, s, &bad); return !bad; }
static void simple_c(uint32_t a, uint32_t i, char *out) { int bad; simple(a, i, out, &bad); if (bad) unknown++; }

/* replace the first occurrence of pat in s with rep */
static void replace1(char *s, const char *pat, const char *rep) {
    char *p = strstr(s, pat); if (!p) return;
    char tmp[512]; snprintf(tmp, sizeof tmp, "%s%s", rep, p + strlen(pat)); strcpy(p, tmp);
}

static void call_str(uint32_t t, char *out) {
    if (inside(t) && is_func[widx(t)]) sprintf(out, "%s_%08X(c);", MOD, t);
    else if (t == 0xA0 || t == 0xB0 || t == 0xC0) sprintf(out, "psx_bios_%02x(c);", t);
    else sprintf(out, "psx_call(c, 0x%08X);", t);
}

/* switch jump table for a jr at a */
static int jump_table(uint32_t a, uint32_t start, List *out) {
    uint32_t hi[32]; int has[32] = {0}; int have_base = 0; uint32_t tb = 0; long count = -1;
    uint32_t from = a >= start + 64 ? a - 64 : start;     /* max(start, a - 64) */
    for (uint32_t b = from; b < a; b += 4) {
        uint32_t i = word(b), op = OP(i);
        if (op == 15) { hi[RT(i)] = IMM(i) << 16; has[RT(i)] = 1; }
        else if (op == 9 && has[RS(i)]) { hi[RT(i)] = hi[RS(i)] + (uint32_t)SIMM(i); has[RT(i)] = 1; }
        else if (op == 35 && has[RS(i)]) { tb = hi[RS(i)] + (uint32_t)SIMM(i); have_base = 1; }
        else if (op == 0 && FN(i) == 33) {
            uint32_t xs[2] = {RS(i), RT(i)};
            for (int k = 0; k < 2; k++) if (has[xs[k]]) { hi[RD(i)] = hi[xs[k]]; has[RD(i)] = 1; }
        } else if (op == 11) count = (long)IMM(i);
    }
    if (!have_base || !inside(tb)) return 0;
    out->n = 0;
    for (uint32_t t = tb; inside(t) && (count < 0 || out->n < count); t += 4) {
        uint32_t v = word(t);
        if (!inside(v)) break;
        lpush(out, v);
    }
    return out->n > 0;
}
static Table *find_table(uint32_t a) { for (int k = 0; k < ntables; k++) if (tables[k].at == a) return &tables[k]; return NULL; }

/* walk control flow; returns end; fills label/seen/slot sets and tables */
static uint32_t explore(uint32_t start, uint32_t limit, const uint32_t *ents, int nent) {
    List work = {0}; static List tab;
    stamp++;
    ntables = 0;
    lpush(&work, start);
    for (int k = 0; k < nent; k++) { lpush(&work, ents[k]); ADD(label_s, ents[k]); }
    while (work.n) {
        uint32_t a = work.v[--work.n];
        while (start <= a && a < limit && !IN(seen_s, a)) {
            ADD(seen_s, a);
            uint32_t i = word(a), op = OP(i);
            if (is_branch(i)) {
                ADD(slot_s, a + 4);
                if (op == 4 || op == 5 || op == 6 || op == 7 || op == 1) {
                    uint32_t t = a + 4 + ((uint32_t)SIMM(i) << 2);
                    if (start <= t && t < limit) { ADD(label_s, t); lpush(&work, t); }
                    else if (inside(t)) ext_flag[widx(t)] = 1;
                    a += 8; continue;
                }
                if (op == 2) {
                    uint32_t t = (a & 0xF0000000) | TGT(i);
                    if (start <= t && t < limit) { ADD(label_s, t); lpush(&work, t); }
                    else if (inside(t)) ext_flag[widx(t)] = 1;
                    break;
                }
                if (op == 0 && FN(i) == 8) {
                    if (RS(i) != 31 && jump_table(a, start, &tab)) {
                        if (ntables == captables) { captables = captables * 2 + 16; tables = realloc(tables, sizeof(Table) * (size_t)captables); for (int k = ntables; k < captables; k++) memset(&tables[k], 0, sizeof(Table)); }
                        Table *T = &tables[ntables++]; T->at = a; T->t.n = 0;
                        for (int k = 0; k < tab.n; k++) {
                            lpush(&T->t, tab.v[k]);
                            uint32_t t = tab.v[k];
                            if (start <= t && t < limit) { ADD(label_s, t); lpush(&work, t); }
                            else ext_flag[widx(t)] = 1;
                        }
                    }
                    break;
                }
                a += 8; continue;          /* jal / jalr */
            }
            if (!known(i)) break;
            a += 4;
        }
    }
    free(work.v);
    /* sequential flow past the end lands in the next function */
    uint32_t maxc = 0; int any = 0;
    for (uint32_t a = start; a < limit; a += 4) {
        if (IN(seen_s, a)) {
            uint32_t i = word(a), nxt = is_branch(i) ? a + 8 : a + 4;
            int stops = OP(i) == 2 || (OP(i) == 0 && FN(i) == 8);
            if (!stops && nxt >= limit && inside(nxt)) ext_flag[widx(nxt)] = 1;
        }
    }
    /* covered = seen | slots (slots may lie one past limit) */
    for (uint32_t a = start; a < limit + 8 && a < endaddr + 8; a += 4)
        if (IN(seen_s, a) || IN(slot_s, a)) { maxc = a; any = 1; }
    return any ? maxc + 4 : start + 4;
}

/* ------------------------------------------------------------ branches */
static int pending_branch(uint32_t a) { return IN(pend_s, a); }

static void go_str(uint32_t a, uint32_t t, uint32_t start, uint32_t end, char *out) {
    if (start <= t && t < end && IN(label_s, t)) {
        if (t <= a) {
            int cost = (int)((a - t) / 4 + 2) * 2; if (cost < 8) cost = 8;
            sprintf(out, "{ psx_loop(c, %d); goto L_%08X; }", cost, t);
        } else sprintf(out, "goto L_%08X;", t);
        return;
    }
    char cs[96]; call_str(t, cs); sprintf(out, "{ %s return; }", cs);
}

/* emits the lines of a branch into lines[] (each without indentation); returns count */
static int branch(uint32_t a, uint32_t i, uint32_t start, uint32_t end, char lines[][65536]) {
    uint32_t op = OP(i), rs = RS(i), rt = RT(i);
    char x[24], y[24], delay[512], g[256];
    simple_c(a + 4, word(a + 4), delay);
    if (pending_branch(a)) {
        int drt = (int)RT(word(a + 4)); char pat[32], tail[48];
        sprintf(pat, "c->r[%d] = ", drt); replace1(delay, pat, "c->pend_v = ");
        sprintf(tail, " c->pend_r = %d;", drt); strcat(delay, tail);
    }
    uint32_t tgt = a + 4 + ((uint32_t)SIMM(i) << 2);
    char cond[128]; int has = 0, link = 0;
    if (op == 4) { sprintf(cond, "%s == %s", R(rs, x), R(rt, y)); has = 1; }
    else if (op == 5) { sprintf(cond, "%s != %s", R(rs, x), R(rt, y)); has = 1; }
    else if (op == 6) { sprintf(cond, "(int32_t)%s <= 0", R(rs, x)); has = 1; }
    else if (op == 7) { sprintf(cond, "(int32_t)%s > 0", R(rs, x)); has = 1; }
    else if (op == 1) {
        if (rt == 0 || rt == 16) sprintf(cond, "(int32_t)%s < 0", R(rs, x)); else sprintf(cond, "(int32_t)%s >= 0", R(rs, x));
        has = 1; link = rt == 16 || rt == 17;
    }
    int n = 0;
    if (has) {
        sprintf(lines[n++], "t = (%s);", cond);
        if (link) sprintf(lines[n++], "c->r[31] = 0x%08X;", a + 8);
        strcpy(lines[n++], delay);
        if (link) { char cs[96]; call_str(tgt, cs); sprintf(lines[n++], "if (t) %s", cs); }
        else { go_str(a, tgt, start, end, g); sprintf(lines[n++], "if (t) %s", g); }
        return n;
    }
    if (op == 2) { uint32_t t = (a & 0xF0000000) | TGT(i); strcpy(lines[n++], delay); go_str(a, t, start, end, g); strcpy(lines[n++], g); return n; }
    if (op == 3) { uint32_t t = (a & 0xF0000000) | TGT(i); sprintf(lines[n++], "c->r[31] = 0x%08X;", a + 8); strcpy(lines[n++], delay); call_str(t, lines[n++]); return n; }
    if (op == 0 && FN(i) == 8) {
        if (rs == 31) { strcpy(lines[n++], delay); strcpy(lines[n++], "return;"); return n; }
        Table *T = find_table(a);
        static Buf cases; cases.n = 0; bputs(&cases, "");
        if (T) {
            List u = {0}; for (int k = 0; k < T->t.n; k++) lpush(&u, T->t.v[k]);
            qsort(u.v, (size_t)u.n, sizeof(uint32_t), cmpu);
            int first = 1;
            for (int k = 0; k < u.n; k++) {
                if (k && u.v[k] == u.v[k - 1]) continue;
                uint32_t l = u.v[k];
                if (!first) bputs(&cases, " ");
                first = 0;
                if (start <= l && l < end && IN(label_s, l)) bprintf(&cases, "case 0x%08X: goto L_%08X;", l, l);
                else { char cs[96]; call_str(l, cs); bprintf(&cases, "case 0x%08X: %s return;", l, cs); }
            }
            free(u.v);
        }
        sprintf(lines[n++], "t = %s;", R(rs, x));
        strcpy(lines[n++], delay);
        /* may be long: lines hold 64 KB */
        snprintf(lines[n++], 65536, "switch (t) { %s default: psx_jump(c, t); return; }", cases.p);
        return n;
    }
    if (op == 0 && FN(i) == 9) {
        sprintf(lines[n++], "t = %s;", R(rs, x));
        if (RD(i)) sprintf(lines[n++], "c->r[%u] = 0x%08X;", RD(i), a + 8); else lines[n++][0] = 0;
        strcpy(lines[n++], delay);
        strcpy(lines[n++], "psx_call(c, t);");
        return n;
    }
    lines[n++][0] = 0;
    return n;
}

/* ------------------------------------------------------------ one function */
static uint32_t function(Buf *out, uint32_t start, uint32_t limit, const uint32_t *ents, int nent) {
    uint32_t end = explore(start, limit, ents, nent);
    /* delay-slot loads that must land one instruction late */
    for (uint32_t b = start; b + 8 < end; b += 4) {
        uint32_t bi = word(b);
        if (!is_branch(bi)) continue;
        uint32_t d = word(b + 4);
        if (!is_load(OP(d)) || RT(d) == 0 || OP(d) == 34 || OP(d) == 38) continue;
        uint32_t targets[2]; int nt = 0;
        uint32_t bop = OP(bi);
        if (bop != 2 && bop != 3 && !(bop == 0 && (FN(bi) == 8 || FN(bi) == 9))) targets[nt++] = b + 8;
        if (bop == 1 || bop == 4 || bop == 5 || bop == 6 || bop == 7) targets[nt++] = b + 4 + ((uint32_t)SIMM(bi) << 2);
        else if (bop == 2) targets[nt++] = (b & 0xF0000000) | TGT(bi);
        else continue;
        int anyr = 0, all = 1;
        for (int k = 0; k < nt; k++) {
            uint32_t t = targets[k];
            int in = start <= t && t < end;
            if (in && ((reads(word(t)) >> RT(d)) & 1)) anyr = 1;
            if (!(in && (IN(label_s, t) || t == b + 8) && !is_branch(word(t)))) all = 0;
        }
        if (!anyr || !all) continue;
        ADD(pend_s, b);
        for (int k = 0; k < nt; k++) ADD(after_s, targets[k]);
    }
    char name[64]; sprintf(name, "%s_%08X", MOD, start);
    const char *hook = find_hook(MOD, start);
    if (nent) {
        bprintf(out, "static void %s_body(CPU *c, uint32_t entry) {\n    uint32_t t;\n    (void)t;\n    switch (entry) { ", name);
        for (int k = 0; k < nent; k++) bprintf(out, "case 0x%08X: goto L_%08X; ", ents[k], ents[k]);
        bputs(out, "default: break; }");
    } else bprintf(out, "void %s(CPU *c) {\n    uint32_t t;\n    (void)t;", name);
    if (hook) {
        if (nent) bprintf(out, "\n    if (entry == 0x%08X && %s(c)) return;", start, hook);
        else bprintf(out, "\n    if (%s(c)) return;", hook);
    }
    static char lines[16][65536]; char s[512], s2[512];
    uint32_t a = start;
#define LINE(...) do { bputs(out, "\n"); bprintf(out, __VA_ARGS__); } while (0)
    while (a < end) {
        uint32_t i = word(a);
        if (IN(label_s, a)) LINE("L_%08X:;", a);
        if (is_branch(i) && a + 4 < end) {
            int n = branch(a, i, start, end, lines);
            for (int k = 0; k < n; k++) { bputs(out, "\n    "); bputs(out, lines[k]); }
            if (IN(label_s, a + 4)) {
                if (a + 8 < end) { ADD(label_s, a + 8); LINE("    goto L_%08X;", a + 8); }
                else LINE("    psx_fallthrough(c, 0x%08X); return;", a + 8);
                LINE("L_%08X:;", a + 4);
                uint32_t d = word(a + 4), n2 = a + 8 < end ? word(a + 8) : 0;
                if (a + 12 <= end && !is_branch(n2) && !IN(after_s, a + 8) && load_delay_hazard(d, n2)) {
                    int drt = (int)RT(d); char pat[32];
                    simple_c(a + 4, d, s); sprintf(pat, "c->r[%d] = ", drt); replace1(s, pat, "ld = ");
                    LINE("    { uint32_t ld; %s", s);
                    simple_c(a + 8, n2, s2); LINE("    %s", s2);
                    if (writes(n2) != drt) LINE("    c->r[%d] = ld;", drt);
                    LINE("    }");
                    LINE("    goto L_%08X;", a + 12);
                    ADD(label_s, a + 12);
                } else {
                    simple_c(a + 4, word(a + 4), s); LINE("    %s", s);
                    if (!IN(label_s, a + 8) && a + 8 < end) { LINE("    goto L_%08X;", a + 8); ADD(label_s, a + 8); }
                }
            }
            a += 8; continue;
        }
        uint32_t nxt = a + 4 < end ? word(a + 4) : 0;
        if (a + 8 < end && !IN(label_s, a + 4) && load_delay_hazard(i, nxt) && !(is_branch(nxt) && IN(label_s, a + 8))) {
            int rt = (int)RT(i); char pat[32];
            simple_c(a, i, s); sprintf(pat, "c->r[%d] = ", rt); replace1(s, pat, "ld = ");
            LINE("    { uint32_t ld; %s", s);
            int w = writes(nxt);
            if (is_branch(nxt)) {
                int n = branch(a + 4, nxt, start, end, lines);
                LINE("    %s", lines[0]);
                if (w != rt) LINE("    c->r[%d] = ld;", rt);
                for (int k = 1; k < n; k++) { bputs(out, "\n    "); bputs(out, lines[k]); }
                LINE("    }");
                a += 12; continue;
            }
            simple_c(a + 4, nxt, s2); LINE("    %s", s2);
            if (w != rt) LINE("    c->r[%d] = ld;", rt);
            LINE("    }");
            a += 8; continue;
        }
        simple_c(a, i, s);
        if (s[0]) LINE("    %s", s);
        if (IN(after_s, a)) LINE("    psx_apply_pending(c, %d);", writes(i));
        a += 4;
    }
    LINE("    psx_fallthrough(c, 0x%08X);", end);
    LINE("}");
    if (nent) {
        LINE("void %s(CPU *c) { %s_body(c, 0x%08X); }", name, name, start);
        for (int k = 0; k < nent; k++) LINE("void %s_%08X(CPU *c) { %s_body(c, 0x%08X); }", MOD, ents[k], name, ents[k]);
    }
#undef LINE
    return end;
}

/* ------------------------------------------------------------ module */
static int write_file(const char *dir, const char *name, const char *data, size_t n) {
    char path[1200]; snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb"); if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n; fclose(f); return ok;
}

int psxrecomp_module(const uint8_t *data, size_t len, const char *mod, const char *outdir,
                     const PsxHook *hk, int nhk, char *summary, size_t summary_n) {
    if (len < 0x800 || memcmp(data, "PS-X EXE", 8)) return 0;
    #define LE(o) (data[o] | data[o + 1] << 8 | data[o + 2] << 16 | (uint32_t)data[o + 3] << 24)
    pc0 = LE(0x10); gp0 = LE(0x14); base = LE(0x18); uint32_t size = LE(0x1C);
    if (size > len - 0x800) size = (uint32_t)(len - 0x800);
    text = data + 0x800; endaddr = base + (size & ~3u); nwords = (endaddr - base) / 4;
    hooks = (const Hook *)hk; nhooks = nhk; MOD = mod; unknown = 0;

    uint8_t *f_func = calloc(nwords + 2, 1), *f_ent = calloc(nwords + 2, 1);
    is_func = calloc(nwords + 2, 1); ext_flag = calloc(nwords + 2, 1);
    seen_s = calloc(nwords + 8, 4); slot_s = calloc(nwords + 8, 4); label_s = calloc(nwords + 8, 4);
    after_s = calloc(nwords + 8, 4); pend_s = calloc(nwords + 8, 4); stamp = 0;
#define FADD(flags, v) do { if (inside(v)) flags[widx(v)] = 1; } while (0)
    /* discovery */
    FADD(f_func, pc0); FADD(f_func, base);
    { uint32_t lui[32]; int has[32] = {0};
      for (uint32_t a = base; a < endaddr; a += 4) {
          uint32_t i = word(a), op = OP(i);
          if (op == 3) { uint32_t t = (a & 0xF0000000) | TGT(i); FADD(f_func, t); }
          else if (op == 15) { lui[RT(i)] = IMM(i) << 16; has[RT(i)] = 1; }
          else if ((op == 9 || op == 13) && has[RS(i)]) {
              uint32_t v = lui[RS(i)] + (op == 9 ? (uint32_t)SIMM(i) : IMM(i));
              if (inside(v)) { if (looks_like_prologue(v)) f_func[widx(v)] = 1; else f_ent[widx(v)] = 1; }
          }
      } }
    {   /* setjmp-style functions: code after each call is resumed later */
        uint8_t *sj = calloc(nwords + 2, 1);
        for (uint32_t k = 0; k < nwords; k++) if (f_func[k]) {
            uint32_t a = base + k * 4;
            if (word(a) == 0xAC9F0000) sj[k] = 1;
            if (inside(a + 8) && word(a) == 0x240A00A0 && word(a + 4) == 0x01400008 && word(a + 8) == 0x24090013) sj[k] = 1;
        }
        for (uint32_t a = base; a < endaddr; a += 4) {
            uint32_t i = word(a);
            if (OP(i) == 3) { uint32_t t = (a & 0xF0000000) | TGT(i); if (inside(t) && sj[widx(t)]) FADD(f_ent, a + 8); }
        }
        free(sj);
    }
    for (uint32_t a = base; a < endaddr; a += 4) {      /* code pointers in data */
        uint32_t v = word(a);
        if (inside(v)) { if (looks_like_prologue(v)) f_func[widx(v)] = 1; else f_ent[widx(v)] = 1; }
    }
    for (uint32_t k = 0; k < nwords; k++) if (f_func[k]) f_ent[k] = 0;

    List funcs = {0};
    for (uint32_t k = 0; k < nwords; k++) if (f_func[k]) lpush(&funcs, base + k * 4);
    List ents = {0};
    /* entries for a function range, sorted */
#define RANGE_ENTS(s, e) do { ents.n = 0; for (uint32_t _a = (s) + 4; _a < (e); _a += 4) if (f_ent[widx(_a)]) lpush(&ents, _a); } while (0)
    /* fixpoint: branches that leave their function need entry points too */
    for (;;) {
        memset(ext_flag, 0, nwords + 2);
        for (int k = 0; k < funcs.n; k++) {
            uint32_t s = funcs.v[k], e = k + 1 < funcs.n ? funcs.v[k + 1] : endaddr;
            RANGE_ENTS(s, e);
            explore(s, e, ents.v, ents.n);
        }
        int added = 0;
        for (uint32_t k = 0; k < nwords; k++) if (ext_flag[k] && !f_func[k] && !f_ent[k]) { f_ent[k] = 1; added = 1; }
        if (!added) break;
    }
    int nall = 0;
    for (uint32_t k = 0; k < nwords; k++) { is_func[k] = f_func[k] | f_ent[k]; nall += is_func[k]; }

    /* code, 200 functions per file */
    Buf chunk = {0}, hdr = {0}; int nfile = 0, inchunk = 0; uint32_t covered = 0; char fname[300];
    bprintf(&hdr, "#include \"psx_runtime.h\"\n#include \"%s_funcs.h\"\n\n", mod);
    bputs(&chunk, hdr.p);
    for (int k = 0; k < funcs.n; k++) {
        uint32_t s = funcs.v[k], e = k + 1 < funcs.n ? funcs.v[k + 1] : endaddr;
        RANGE_ENTS(s, e);
        if (inchunk) bputs(&chunk, "\n\n");
        uint32_t fend = function(&chunk, s, e, ents.v, ents.n);
        inchunk++; covered += fend - s;
        if (inchunk == 200 || k == funcs.n - 1) {
            bputs(&chunk, "\n");
            snprintf(fname, sizeof fname, "%s_%03d.c", mod, nfile++);
            if (!write_file(outdir, fname, chunk.p, chunk.n)) return 0;
            chunk.n = 0; bputs(&chunk, hdr.p); inchunk = 0;
        }
    }
    Buf h = {0};
    bputs(&h, "#pragma once\n#include \"psx_runtime.h\"\n");
    for (uint32_t k = 0; k < nwords; k++) if (is_func[k]) bprintf(&h, "void %s_%08X(CPU *c);\n", mod, base + k * 4);
    snprintf(fname, sizeof fname, "%s_funcs.h", mod);
    if (!write_file(outdir, fname, h.p, h.n)) return 0;
    h.n = 0;
    bprintf(&h, "#include \"%s_funcs.h\"\n\nconst PsxFunc %s_funcs[] = {\n", mod, mod);
    for (uint32_t k = 0; k < nwords; k++) if (is_func[k]) bprintf(&h, "    {0x%08X, %s_%08X},\n", base + k * 4, mod, base + k * 4);
    bputs(&h, "};\n");
    bprintf(&h, "const PsxModule %s_module = {\"%s\", 0x%08X, 0x%08X, 0x%08X, 0x%08X, %s_funcs, %d};\n",
            mod, mod, base, endaddr, pc0, gp0, mod, nall);
    snprintf(fname, sizeof fname, "%s_table.c", mod);
    if (!write_file(outdir, fname, h.p, h.n)) return 0;
    if (summary) {
        int nf = 0; for (uint32_t k = 0; k < nwords; k++) nf += f_func[k];
        snprintf(summary, summary_n, "%s: %d functions + %d extra entries, %d source files, %u instructions translated, %d unknown, text %08X-%08X",
                 mod, nf, nall - nf, nfile, covered / 4, unknown, base, endaddr);
    }
    free(f_func); free(f_ent); free(is_func); free(ext_flag); free(seen_s); free(slot_s); free(label_s); free(after_s); free(pend_s);
    free(funcs.v); free(ents.v); free(chunk.p); free(hdr.p); free(h.p);
    return nfile + 2;
}

#ifdef PSXRECOMP_MAIN
/* hooks.txt next to the program or in the current folder */
static PsxHook file_hooks[32]; static char hook_text[32][3][64];
static int load_hooks(const char *argv0) {
    char path[1024]; const char *slash = strrchr(argv0, '/');
    if (slash) snprintf(path, sizeof path, "%.*s/hooks.txt", (int)(slash - argv0), argv0); else snprintf(path, sizeof path, "hooks.txt");
    FILE *f = fopen(path, "r"); if (!f) return 0;
    char line[256]; int n = 0;
    while (fgets(line, sizeof line, f) && n < 32) {
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        if (sscanf(line, "%63s %63s %63s", hook_text[n][0], hook_text[n][1], hook_text[n][2]) == 3) {
            file_hooks[n].mod = hook_text[n][0]; file_hooks[n].addr = (uint32_t)strtoul(hook_text[n][1], NULL, 16); file_hooks[n].fn = hook_text[n][2]; n++;
        }
    }
    fclose(f); return n;
}
int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: psxrecomp <input.exe> <module_name> <out_dir>\n"); return 1; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)n); if (fread(d, 1, (size_t)n, f) != (size_t)n) return 1; fclose(f);
    char sum[256];
    int nh = load_hooks(argv[0]);
    if (!psxrecomp_module(d, (size_t)n, argv[2], argv[3], file_hooks, nh, sum, sizeof sum)) { fprintf(stderr, "failed\n"); return 1; }
    puts(sum);
    return 0;
}
#endif
