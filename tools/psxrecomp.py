#!/usr/bin/env python3
"""psxrecomp - static recompiler for PlayStation (MIPS R3000A) PS-X EXE files.

Translates every function in a PS-X EXE into portable C that runs against the
runtime in ../runtime. The output is generated from YOUR OWN disc and contains
the game's code: never commit or share it.

Usage: psxrecomp.py <input.exe> <module_name> <out_dir>
"""
import struct
import sys
import os

REG = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
       "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
       "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
       "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]

BIOS_VECTORS = {0xA0, 0xB0, 0xC0}


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


class Exe:
    def __init__(self, path):
        data = open(path, "rb").read()
        if data[:8] != b"PS-X EXE":
            raise SystemExit(f"{path}: not a PS-X EXE")
        self.pc, self.gp, self.base, self.size = struct.unpack("<4I", data[0x10:0x20])
        self.sp_base, self.sp_off = struct.unpack("<2I", data[0x30:0x38])
        self.text = data[0x800:0x800 + self.size]
        self.end = self.base + len(self.text)

    def inside(self, a):
        return self.base <= a < self.end and (a & 3) == 0

    def word(self, a):
        o = a - self.base
        return struct.unpack_from("<I", self.text, o)[0]


def fields(i):
    return dict(op=i >> 26, rs=(i >> 21) & 31, rt=(i >> 16) & 31, rd=(i >> 11) & 31,
                sa=(i >> 6) & 31, fn=i & 63, imm=i & 0xFFFF, simm=s16(i & 0xFFFF),
                tgt=(i & 0x3FFFFFF) << 2)


def is_branch(i):
    f = fields(i)
    op = f["op"]
    if op == 0 and f["fn"] in (8, 9):
        return True
    if op == 1 and f["rt"] in (0, 1, 16, 17):
        return True
    return op in (2, 3, 4, 5, 6, 7)


LOADS = {32, 33, 34, 35, 36, 37, 38}   # lb lh lwl lw lbu lhu lwr


def reads(i):
    """Registers an instruction reads."""
    f = fields(i); op = f["op"]; r = set()
    if op == 0:
        fn = f["fn"]
        if fn in (0, 2, 3): r = {f["rt"]}
        elif fn in (8, 9, 17, 19): r = {f["rs"]}
        elif fn in (12, 13, 16, 18): r = set()
        else: r = {f["rs"], f["rt"]}
    elif op == 1 or op in (6, 7) or 8 <= op <= 14: r = {f["rs"]}
    elif op in (4, 5): r = {f["rs"], f["rt"]}
    elif op in (32, 33, 35, 36, 37, 50): r = {f["rs"]}
    elif op in (34, 38): r = {f["rs"], f["rt"]}
    elif op in (40, 41, 42, 43, 46, 58): r = {f["rs"], f["rt"]}
    elif op == 16 and f["rs"] == 4: r = {f["rt"]}
    elif op == 18 and f["rs"] in (4, 6): r = {f["rt"]}
    r.discard(0)
    return r


def writes(i):
    """Register an instruction writes (or None)."""
    f = fields(i); op = f["op"]
    if op == 0:
        if f["fn"] in (8, 12, 13, 17, 19, 24, 25, 26, 27): return None
        return f["rd"] or None
    if op == 1: return 31 if f["rt"] in (16, 17) else None
    if op == 3: return 31
    if 8 <= op <= 15 or op in LOADS: return f["rt"] or None
    if op in (16, 18) and f["rs"] in (0, 2): return f["rt"] or None
    return None


def load_delay_hazard(i, nxt):
    """A load whose result the next instruction reads: on the R3000 the next
    instruction still sees the old register value (load delay slot)."""
    f = fields(i)
    if f["op"] not in LOADS or f["rt"] == 0:
        return False
    nf = fields(nxt)
    if nf["op"] in (34, 38) and nf["rt"] == f["rt"]:   # lwl/lwr pairs merge
        return False
    return f["rt"] in reads(nxt)


# ---------------------------------------------------------------- discovery

def discover(exe):
    """Return (functions, entries).

    functions: real function starts -- the EXE entry, every jal target, and
    code pointers that look like a function prologue.
    entries: other addresses execution can arrive at from outside (state
    machine pointers, setjmp resume points, cross-function branches). They
    become labels with an extra entry into the function that contains them,
    so loops stay inside one C function."""
    funcs = {exe.pc, exe.base}
    entries = set()
    lui = {}
    for a in range(exe.base, exe.end, 4):
        f = fields(exe.word(a))
        if f["op"] == 3:  # jal
            t = (a & 0xF0000000) | f["tgt"]
            if exe.inside(t):
                funcs.add(t)
        elif f["op"] == 15:
            lui[f["rt"]] = f["imm"] << 16
        elif f["op"] in (9, 13) and f["rs"] in lui:  # addiu/ori after lui
            v = (lui[f["rs"]] + (f["simm"] if f["op"] == 9 else f["imm"])) & 0xFFFFFFFF
            if exe.inside(v):
                (funcs if looks_like_prologue(exe, v) else entries).add(v)
    # setjmp-style functions (first instruction: sw ra,0(a0)): the code right
    # after each call is resumed later by longjmp or the BIOS interrupt hook.
    setjmps = {a for a in funcs if exe.word(a) == 0xAC9F0000}
    # BIOS setjmp stub: li t2,0xA0 / jr t2 / li t1,0x13
    setjmps |= {a for a in funcs if exe.inside(a + 8) and exe.word(a) == 0x240A00A0
                and exe.word(a + 4) == 0x01400008 and exe.word(a + 8) == 0x24090013}
    for a in range(exe.base, exe.end, 4):
        f = fields(exe.word(a))
        if f["op"] == 3 and ((a & 0xF0000000) | f["tgt"]) in setjmps:
            entries.add(a + 8)
    # Code pointers stored in data (callback tables, state machines)
    for a in range(exe.base, exe.end, 4):
        v = exe.word(a)
        if exe.inside(v):
            (funcs if looks_like_prologue(exe, v) else entries).add(v)
    return sorted(funcs), entries - funcs


def plausible_code(exe, a):
    """Constant points at something that decodes as code, not data.
    Splitting a function at a false positive is harmless: the recompiler
    turns the boundary into a tail call."""
    if looks_like_prologue(exe, a):
        return True
    if a > exe.base:
        prev = exe.word(a - 4)
        pf = fields(prev)
        # previous instruction ends a function (jr ra's delay slot / j)
        if exe.inside(a - 8):
            p2 = fields(exe.word(a - 8))
            if p2["op"] == 0 and p2["fn"] == 8:      # after jr (+ delay slot)
                return True
            if p2["op"] == 2:                         # after j (+ delay slot)
                return True
    return False


def looks_like_prologue(exe, a):
    i = exe.word(a)
    f = fields(i)
    # addiu sp,sp,-N
    return f["op"] == 9 and f["rs"] == 29 and f["rt"] == 29 and f["simm"] < 0


# ---------------------------------------------------------------- codegen

class Gen:
    def __init__(self, exe, mod, funcs):
        self.exe, self.mod, self.funcs = exe, mod, funcs
        self.fset = set(funcs)
        self.unknown = 0

    def fname(self, a):
        return f"{self.mod}_{a:08X}"

    def r(self, n):
        return "0" if n == 0 else f"c->r[{n}]"

    def w(self, n, expr):
        return "" if n == 0 else f"c->r[{n}] = {expr};"

    def ea(self, f):
        return f"(uint32_t)(c->r[{f['rs']}] + {f['simm']})" if f["rs"] else f"(uint32_t){f['simm']}"

    def simple(self, a, i):
        """C for a non-branch instruction."""
        f = fields(i)
        op, rs, rt, rd, sa, fn = f["op"], f["rs"], f["rt"], f["rd"], f["sa"], f["fn"]
        R, W = self.r, self.w
        if i == 0:
            return ""
        if op == 0:
            if fn == 0: return W(rd, f"{R(rt)} << {sa}")
            if fn == 2: return W(rd, f"{R(rt)} >> {sa}")
            if fn == 3: return W(rd, f"(uint32_t)((int32_t){R(rt)} >> {sa})")
            if fn == 4: return W(rd, f"{R(rt)} << ({R(rs)} & 31)")
            if fn == 6: return W(rd, f"{R(rt)} >> ({R(rs)} & 31)")
            if fn == 7: return W(rd, f"(uint32_t)((int32_t){R(rt)} >> ({R(rs)} & 31))")
            if fn == 12: return f"psx_syscall(c, 0x{a:08X});"
            if fn == 13: return f"psx_break(c, 0x{a:08X});"
            if fn == 16: return W(rd, "c->hi")
            if fn == 17: return f"c->hi = {R(rs)};"
            if fn == 18: return W(rd, "c->lo")
            if fn == 19: return f"c->lo = {R(rs)};"
            if fn == 24: return f"psx_mult(c, {R(rs)}, {R(rt)});"
            if fn == 25: return f"psx_multu(c, {R(rs)}, {R(rt)});"
            if fn == 26: return f"psx_div(c, {R(rs)}, {R(rt)});"
            if fn == 27: return f"psx_divu(c, {R(rs)}, {R(rt)});"
            if fn in (32, 33): return W(rd, f"{R(rs)} + {R(rt)}")
            if fn in (34, 35): return W(rd, f"{R(rs)} - {R(rt)}")
            if fn == 36: return W(rd, f"{R(rs)} & {R(rt)}")
            if fn == 37: return W(rd, f"{R(rs)} | {R(rt)}")
            if fn == 38: return W(rd, f"{R(rs)} ^ {R(rt)}")
            if fn == 39: return W(rd, f"~({R(rs)} | {R(rt)})")
            if fn == 42: return W(rd, f"(int32_t){R(rs)} < (int32_t){R(rt)}")
            if fn == 43: return W(rd, f"{R(rs)} < {R(rt)}")
        elif op in (8, 9): return W(rt, f"{R(rs)} + {f['simm']}")
        elif op == 10: return W(rt, f"(int32_t){R(rs)} < {f['simm']}")
        elif op == 11: return W(rt, f"{R(rs)} < (uint32_t){f['simm']}")
        elif op == 12: return W(rt, f"{R(rs)} & 0x{f['imm']:X}")
        elif op == 13: return W(rt, f"{R(rs)} | 0x{f['imm']:X}")
        elif op == 14: return W(rt, f"{R(rs)} ^ 0x{f['imm']:X}")
        elif op == 15: return W(rt, f"0x{f['imm'] << 16:X}")
        elif op == 16:  # COP0
            if rs == 0: return W(rt, f"psx_mfc0(c, {rd})")
            if rs == 4: return f"psx_mtc0(c, {rd}, {R(rt)});"
            if rs == 16 and fn == 16: return "psx_rfe(c);"
        elif op == 18:  # COP2 (GTE)
            if rs == 0: return W(rt, f"gte_mfc2(c, {rd})")
            if rs == 2: return W(rt, f"gte_cfc2(c, {rd})")
            if rs == 4: return f"gte_mtc2(c, {rd}, {R(rt)});"
            if rs == 6: return f"gte_ctc2(c, {rd}, {R(rt)});"
            if rs & 16: return f"gte_cmd(c, 0x{i & 0x1FFFFFF:X});"
        elif op == 32: return W(rt, f"(uint32_t)(int8_t)mem_r8(c, {self.ea(f)})")
        elif op == 33: return W(rt, f"(uint32_t)(int16_t)mem_r16(c, {self.ea(f)})")
        elif op == 34: return W(rt, f"psx_lwl(c, {self.ea(f)}, {R(rt)})")
        elif op == 35: return W(rt, f"mem_r32(c, {self.ea(f)})")
        elif op == 36: return W(rt, f"mem_r8(c, {self.ea(f)})")
        elif op == 37: return W(rt, f"mem_r16(c, {self.ea(f)})")
        elif op == 38: return W(rt, f"psx_lwr(c, {self.ea(f)}, {R(rt)})")
        elif op == 40: return f"mem_w8(c, {self.ea(f)}, (uint8_t){R(rt)});"
        elif op == 41: return f"mem_w16(c, {self.ea(f)}, (uint16_t){R(rt)});"
        elif op == 42: return f"psx_swl(c, {self.ea(f)}, {R(rt)});"
        elif op == 43: return f"mem_w32(c, {self.ea(f)}, {R(rt)});"
        elif op == 46: return f"psx_swr(c, {self.ea(f)}, {R(rt)});"
        elif op == 50: return f"gte_mtc2(c, {rt}, mem_r32(c, {self.ea(f)}));"
        elif op == 58: return f"mem_w32(c, {self.ea(f)}, gte_mfc2(c, {rt}));"
        self.unknown += 1
        return f"psx_bad(c, 0x{a:08X}, 0x{i:08X});"

    def call(self, t):
        if t in self.fset:
            return f"{self.fname(t)}(c);"
        if t in BIOS_VECTORS:
            return f"psx_bios_{t:02x}(c);"
        return f"psx_call(c, 0x{t:08X});"

    def jump_table(self, a, start, limit):
        """Find a switch jump table for a `jr` at a: look back for lui/lw
        (or lui/addu/lw) building the table address, then read entries."""
        exe = self.exe
        hi = {}
        base = None
        count = None
        for b in range(max(start, a - 64), a, 4):
            f = fields(exe.word(b))
            if f["op"] == 15:
                hi[f["rt"]] = f["imm"] << 16
            elif f["op"] == 9 and f["rs"] in hi:
                hi[f["rt"]] = (hi[f["rs"]] + f["simm"]) & 0xFFFFFFFF
            elif f["op"] == 35 and f["rs"] in hi:
                base = (hi[f["rs"]] + f["simm"]) & 0xFFFFFFFF
            elif f["op"] == 0 and f["fn"] == 33:
                for x, y in ((f["rs"], f["rt"]), (f["rt"], f["rs"])):
                    if x in hi:
                        hi[f["rd"]] = hi[x]
            elif f["op"] == 11:  # sltiu reg, N  -> case count
                count = f["imm"]
        if base is None or not exe.inside(base):
            return None
        out = []
        t = base
        while exe.inside(t) and (count is None or len(out) < count):
            v = exe.word(t)
            if not exe.inside(v):
                break
            out.append(v)
            t += 4
        return out or None

    def explore(self, start, limit, entries=()):
        """Walk control flow from start (and extra entries); return
        (end, labels, tables)."""
        exe = self.exe
        seen, work, labels, tables = set(), [start] + list(entries), set(entries), {}
        self.ext = set()
        slots = set()   # delay slots: covered, but still explorable as targets
        while work:
            a = work.pop()
            while start <= a < limit and a not in seen:
                seen.add(a)
                i = exe.word(a)
                f = fields(i)
                if is_branch(i):
                    slots.add(a + 4)
                    op = f["op"]
                    if op in (4, 5, 6, 7, 1):
                        t = (a + 4 + (f["simm"] << 2)) & 0xFFFFFFFF
                        if start <= t < limit:
                            labels.add(t); work.append(t)
                        elif exe.inside(t):
                            self.ext.add(t)
                        a += 8
                        continue
                    if op == 2:
                        t = (a & 0xF0000000) | f["tgt"]
                        if start <= t < limit:
                            labels.add(t); work.append(t)
                        elif exe.inside(t):
                            self.ext.add(t)
                        break
                    if op == 0 and f["fn"] == 8:
                        if f["rs"] != 31:
                            tab = self.jump_table(a, start, limit)
                            if tab:
                                tables[a] = tab
                                for t in tab:
                                    if start <= t < limit:
                                        labels.add(t); work.append(t)
                                    else:
                                        self.ext.add(t)
                        break
                    a += 8  # jal / jalr: execution continues after
                    continue
                if self.simple_known(i) is False:
                    break
                a += 4
        # sequential flow that runs past the end lands in the next function:
        # that address must be enterable
        for a in seen:
            i = exe.word(a)
            nxt = a + 8 if is_branch(i) else a + 4
            f = fields(i)
            stops = (f["op"] == 2) or (f["op"] == 0 and f["fn"] == 8)
            if not stops and nxt >= limit and exe.inside(nxt):
                self.ext.add(nxt)
        covered = seen | slots
        end = max(covered) + 4 if covered else start + 4
        return end, labels, tables

    def simple_known(self, i):
        saved = self.unknown
        s = self.simple(0, i)
        ok = not s.startswith("psx_bad")
        self.unknown = saved
        return ok

    def function(self, start, limit, entries=()):
        exe = self.exe
        entries = sorted(e for e in entries if start < e < limit)
        end, labels, tables = self.explore(start, limit, entries)
        self.tables = tables
        # Branch delay slot holding a load: the first instruction executed
        # afterwards (branch target or fall-through) still sees the old value.
        # The load goes to a pending slot that lands after that instruction.
        self.pending_branches, self.apply_after = set(), set()
        for b in range(start, end - 8, 4):
            bi = exe.word(b)
            if not is_branch(bi):
                continue
            d = exe.word(b + 4); df = fields(d)
            if df["op"] not in LOADS or df["rt"] == 0 or df["op"] in (34, 38):
                continue
            bf = fields(bi)
            targets = [b + 8] if bf["op"] not in (2, 3) and not (bf["op"] == 0 and bf["fn"] in (8, 9)) else []
            if bf["op"] in (1, 4, 5, 6, 7):
                targets.append((b + 4 + (bf["simm"] << 2)) & 0xFFFFFFFF)
            elif bf["op"] == 2:
                targets.append((b & 0xF0000000) | bf["tgt"])
            else:
                continue                         # calls / register jumps: leave as is
            if not any(start <= t < end and df["rt"] in reads(exe.word(t)) for t in targets):
                continue
            if all(start <= t < end and t in labels | {b + 8} and not is_branch(exe.word(t)) for t in targets):
                self.pending_branches.add(b)
                self.apply_after |= set(targets)
        name = self.fname(start)
        out = []
        hook = HOOKS.get((self.mod, start))
        if entries:
            out.append(f"static void {name}_body(CPU *c, uint32_t entry) {{")
            out.append("    uint32_t t;")
            out.append("    (void)t;")
            out.append("    switch (entry) { " + " ".join(f"case 0x{e:08X}: goto L_{e:08X};" for e in entries) + " default: break; }")
        else:
            out += [f"void {name}(CPU *c) {{", "    uint32_t t;", "    (void)t;"]
        if hook:
            out.append(f"    if (entry_is_start_{'yes' if entries else 'no'} && {hook}(c)) return;"
                       .replace("entry_is_start_yes", f"entry == 0x{start:08X}").replace("entry_is_start_no && ", ""))
        a = start
        while a < end:
            i = exe.word(a)
            if a in labels:
                out.append(f"L_{a:08X}:;")
            if is_branch(i) and a + 4 < end:
                out += ["    " + s for s in self.branch(a, i, start, end, labels)]
                if (a + 4) in labels:  # delay slot itself is a target
                    # branch not taken: continue after the delay slot
                    if a + 8 < end:
                        labels.add(a + 8)
                        out.append(f"    goto L_{a + 8:08X};")
                    else:
                        out.append(f"    psx_fallthrough(c, 0x{a + 8:08X}); return;")
                    out.append(f"L_{a + 4:08X}:;")
                    d, n2 = exe.word(a + 4), exe.word(a + 8) if a + 8 < end else 0
                    if a + 12 <= end and not is_branch(n2) and (a + 8) not in self.apply_after and load_delay_hazard(d, n2):
                        drt = fields(d)["rt"]
                        out.append("    { uint32_t ld; " + self.simple(a + 4, d).replace(f"c->r[{drt}] = ", "ld = ", 1))
                        out.append("    " + self.simple(a + 8, n2))
                        if writes(n2) != drt:
                            out.append(f"    c->r[{drt}] = ld;")
                        out.append("    }")
                        out.append(f"    goto L_{a + 12:08X};")
                        labels.add(a + 12)
                    else:
                        out.append("    " + self.simple(a + 4, exe.word(a + 4)))
                        if (a + 8) not in labels and a + 8 < end:
                            out.append(f"    goto L_{a + 8:08X};")
                            labels.add(a + 8)
                a += 8
                continue
            nxt = exe.word(a + 4) if a + 4 < end else 0
            if (a + 8 < end and (a + 4) not in labels and load_delay_hazard(i, nxt)
                    and not (is_branch(nxt) and (a + 8) in labels)):
                rt = fields(i)["rt"]
                ld = self.simple(a, i).replace(f"c->r[{rt}] = ", "ld = ", 1)
                out.append(f"    {{ uint32_t ld; {ld}")
                w = writes(nxt)
                if is_branch(nxt):
                    code = self.branch(a + 4, nxt, start, end, labels)
                    # condition/target is read first (old value), then the load lands
                    out.append("    " + code[0])
                    if w != rt:
                        out.append(f"    c->r[{rt}] = ld;")
                    out += ["    " + x for x in code[1:]]
                    out.append("    }")
                    a += 12
                    continue
                out.append("    " + self.simple(a + 4, nxt))
                if w != rt:
                    out.append(f"    c->r[{rt}] = ld;")
                out.append("    }")
                a += 8
                continue
            s = self.simple(a, i)
            if s:
                out.append("    " + s)
            if a in self.apply_after:
                w = writes(i)
                out.append(f"    psx_apply_pending(c, {w if w else 0});")
            a += 4
        out.append(f"    psx_fallthrough(c, 0x{end:08X});")
        out.append("}")
        if entries:
            out.append(f"void {name}(CPU *c) {{ {name}_body(c, 0x{start:08X}); }}")
            for e in entries:
                out.append(f"void {self.fname(e)}(CPU *c) {{ {name}_body(c, 0x{e:08X}); }}")
        return "\n".join(out), end

    def branch(self, a, i, start, end, labels):
        f = fields(i)
        op, rs, rt = f["op"], f["rs"], f["rt"]
        R = self.r
        delay = self.simple(a + 4, self.exe.word(a + 4))
        if a in getattr(self, "pending_branches", ()):
            drt = fields(self.exe.word(a + 4))["rt"]
            delay = delay.replace(f"c->r[{drt}] = ", "c->pend_v = ", 1) + f" c->pend_r = {drt};"
        tgt = (a + 4 + (f["simm"] << 2)) & 0xFFFFFFFF

        def go(t):
            if start <= t < end and t in labels:
                if t <= a:  # loop back-edge: advance time by the loop's size
                    cost = max(8, ((a - t) // 4 + 2) * 2)
                    return f"{{ psx_loop(c, {cost}); goto L_{t:08X}; }}"
                return f"goto L_{t:08X};"
            return f"{{ {self.call(t)} return; }}"

        cond = None
        link = False
        if op == 4: cond = f"{R(rs)} == {R(rt)}"
        elif op == 5: cond = f"{R(rs)} != {R(rt)}"
        elif op == 6: cond = f"(int32_t){R(rs)} <= 0"
        elif op == 7: cond = f"(int32_t){R(rs)} > 0"
        elif op == 1:
            cond = f"(int32_t){R(rs)} < 0" if rt in (0, 16) else f"(int32_t){R(rs)} >= 0"
            link = rt in (16, 17)
        if cond is not None:
            out = [f"t = ({cond});"]
            if link:
                out.append(f"c->r[31] = 0x{a + 8:08X};")
            out.append(delay)
            if link:
                out.append(f"if (t) {self.call(tgt)}")
            else:
                out.append(f"if (t) {go(tgt)}")
            return out
        if op == 2:  # j
            t = (a & 0xF0000000) | f["tgt"]
            return [delay, go(t)]
        if op == 3:  # jal
            t = (a & 0xF0000000) | f["tgt"]
            return [f"c->r[31] = 0x{a + 8:08X};", delay, self.call(t)]
        if op == 0 and f["fn"] == 8:  # jr
            if rs == 31:
                return [delay, "return;"]
            tab = self.tables.get(a)
            cases = " ".join(
                (f"case 0x{l:08X}: goto L_{l:08X};" if start <= l < end and l in labels
                 else f"case 0x{l:08X}: {self.call(l)} return;")
                for l in sorted(set(tab))) if tab else ""
            return [f"t = {R(rs)};", delay, f"switch (t) {{ {cases} default: psx_jump(c, t); return; }}"]
        if op == 0 and f["fn"] == 9:  # jalr
            return [f"t = {R(rs)};", self.w(f["rd"], f"0x{a + 8:08X}"), delay, "psx_call(c, t);"]
        raise AssertionError



HOOKS = {}


def load_hooks():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "hooks.txt")
    if not os.path.exists(path):
        return
    for line in open(path):
        parts = line.split("#")[0].split()
        if len(parts) == 3:
            HOOKS[(parts[0], int(parts[1], 16))] = parts[2]


def main():
    load_hooks()
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(1)
    path, mod, outdir = sys.argv[1:]
    exe = Exe(path)
    funcs, entries = discover(exe)

    def owner_ranges():
        return list(zip(funcs, funcs[1:] + [exe.end]))

    # Branches that leave their function need entry points too: repeat until
    # no new targets appear.
    while True:
        g = Gen(exe, mod, funcs)
        new = set()
        for s_, e_ in owner_ranges():
            mine = [x for x in entries if s_ < x < e_]
            g.explore(s_, e_, mine)
            new |= g.ext
        new -= set(funcs) | entries
        if not new:
            break
        entries |= new
    allnames = sorted(set(funcs) | entries)
    g = Gen(exe, mod, allnames)
    os.makedirs(outdir, exist_ok=True)
    bounds = owner_ranges()

    # Split output into chunks so compilers stay fast.
    chunk, n, files = [], 0, []
    covered = 0
    hdr = '#include "psx_runtime.h"\n#include "%s_funcs.h"\n\n' % mod
    for k, (s, e) in enumerate(bounds):
        code, fend = g.function(s, e, [x for x in entries if s < x < e])
        chunk.append(code)
        covered += fend - s
        if len(chunk) == 200 or k == len(bounds) - 1:
            fn = f"{mod}_{n:03d}.c"
            open(os.path.join(outdir, fn), "w").write(hdr + "\n\n".join(chunk) + "\n")
            files.append(fn)
            chunk, n = [], n + 1

    with open(os.path.join(outdir, f"{mod}_funcs.h"), "w") as h:
        h.write("#pragma once\n#include \"psx_runtime.h\"\n")
        for s in allnames:
            h.write(f"void {g.fname(s)}(CPU *c);\n")

    with open(os.path.join(outdir, f"{mod}_table.c"), "w") as t:
        t.write(f'#include "{mod}_funcs.h"\n\nconst PsxFunc {mod}_funcs[] = {{\n')
        for s in allnames:
            t.write(f"    {{0x{s:08X}, {g.fname(s)}}},\n")
        t.write("};\n")
        t.write(f"const PsxModule {mod}_module = {{\"{mod}\", 0x{exe.base:08X}, 0x{exe.end:08X}, "
                f"0x{exe.pc:08X}, 0x{exe.gp:08X}, {mod}_funcs, {len(allnames)}}};\n")

    print(f"{mod}: {len(funcs)} functions + {len(entries)} extra entries, {len(files)} source files, "
          f"{covered // 4} instructions translated, {g.unknown} unknown, text {exe.base:08X}-{exe.end:08X}")


if __name__ == "__main__":
    main()
