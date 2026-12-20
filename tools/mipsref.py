#!/usr/bin/env python3
"""Reference MIPS R3000 interpreter for checking the recompiler.

Runs one function from a saved CPU/RAM snapshot (written by a debug build)
with exact delay-slot and load-delay behavior, then compares the memory it
produces with what the recompiled C produced.

Usage: mipsref.py <in_cpu> <in_ram> <in_scratch> <out_ram> <entry_hex>
"""
import struct
import sys


def s16(x): return x - 0x10000 if x & 0x8000 else x
def s32(x): return x - 0x100000000 if x & 0x80000000 else x


class Mem:
    def __init__(self, ram, scratch):
        self.ram = bytearray(ram); self.scratch = bytearray(scratch)

    def buf(self, a):
        p = a & 0x1FFFFFFF
        if p < 0x800000: return self.ram, p & 0x1FFFFF
        if 0x1F800000 <= p < 0x1F800400: return self.scratch, p & 0x3FF
        raise RuntimeError(f"I/O access {a:08X}")

    def r(self, a, n):
        b, o = self.buf(a); return int.from_bytes(b[o:o + n], "little")

    def w(self, a, v, n):
        b, o = self.buf(a); b[o:o + n] = (v & ((1 << (8 * n)) - 1)).to_bytes(n, "little")


import os
TRACE = open(os.environ["REF_JTRACE"], "w") if os.environ.get("REF_JTRACE") else None


def run(cpu_bytes, mem, entry, max_steps=50_000_000):
    regs = list(struct.unpack_from("<32I", cpu_bytes, 0))
    hi, lo = struct.unpack_from("<2I", cpu_bytes, 128)
    cop0 = list(struct.unpack_from("<32I", cpu_bytes, 136))
    ret = regs[31]
    pc, npc = entry, entry + 4
    pending = None          # (reg, value) load in flight
    steps = 0
    while steps < max_steps:
        if pc == ret:
            break
        i = mem.r(pc, 4)
        op, rs, rt, rd, sa, fn = i >> 26, (i >> 21) & 31, (i >> 16) & 31, (i >> 11) & 31, (i >> 6) & 31, i & 63
        imm, simm = i & 0xFFFF, s16(i & 0xFFFF)
        R = regs
        new_pending = None
        cur_pc, pc, npc = pc, npc, npc + 4
        wr = None   # (reg, value) written by this instruction
        def br(cond, target):
            nonlocal npc
            if cond: npc = target & 0xFFFFFFFF
        if op == 0:
            if fn == 0: wr = (rd, R[rt] << sa)
            elif fn == 2: wr = (rd, R[rt] >> sa)
            elif fn == 3: wr = (rd, s32(R[rt]) >> sa)
            elif fn == 4: wr = (rd, R[rt] << (R[rs] & 31))
            elif fn == 6: wr = (rd, R[rt] >> (R[rs] & 31))
            elif fn == 7: wr = (rd, s32(R[rt]) >> (R[rs] & 31))
            elif fn == 8:
                npc = R[rs]
                if rs != 31 and TRACE: print("J %08X" % R[rs], file=TRACE)
            elif fn == 9: wr = (rd, cur_pc + 8); npc = R[rs]
            elif fn == 16: wr = (rd, hi)
            elif fn == 17: hi = R[rs]
            elif fn == 18: wr = (rd, lo)
            elif fn == 19: lo = R[rs]
            elif fn == 24: p = s32(R[rs]) * s32(R[rt]); lo, hi = p & 0xFFFFFFFF, (p >> 32) & 0xFFFFFFFF
            elif fn == 25: p = R[rs] * R[rt]; lo, hi = p & 0xFFFFFFFF, (p >> 32) & 0xFFFFFFFF
            elif fn == 26:
                n, d = s32(R[rs]), s32(R[rt])
                if d == 0: hi, lo = R[rs], (0xFFFFFFFF if n >= 0 else 1)
                else:
                    q = abs(n) // abs(d); q = q if (n >= 0) == (d >= 0) else -q
                    lo, hi = q & 0xFFFFFFFF, (n - q * d) & 0xFFFFFFFF
            elif fn == 27:
                if R[rt] == 0: hi, lo = R[rs], 0xFFFFFFFF
                else: lo, hi = R[rs] // R[rt], R[rs] % R[rt]
            elif fn in (32, 33): wr = (rd, R[rs] + R[rt])
            elif fn in (34, 35): wr = (rd, R[rs] - R[rt])
            elif fn == 36: wr = (rd, R[rs] & R[rt])
            elif fn == 37: wr = (rd, R[rs] | R[rt])
            elif fn == 38: wr = (rd, R[rs] ^ R[rt])
            elif fn == 39: wr = (rd, ~(R[rs] | R[rt]))
            elif fn == 42: wr = (rd, int(s32(R[rs]) < s32(R[rt])))
            elif fn == 43: wr = (rd, int(R[rs] < R[rt]))
            else: raise RuntimeError(f"special {fn} at {cur_pc:08X}")
        elif op == 1:
            if rt in (16, 17): wr = (31, cur_pc + 8)
            br((s32(R[rs]) < 0) if rt in (0, 16) else (s32(R[rs]) >= 0), cur_pc + 4 + (simm << 2))
        elif op == 2: npc = (cur_pc & 0xF0000000) | ((i & 0x3FFFFFF) << 2)
        elif op == 3: wr = (31, cur_pc + 8); npc = (cur_pc & 0xF0000000) | ((i & 0x3FFFFFF) << 2)
        elif op == 4: br(R[rs] == R[rt], cur_pc + 4 + (simm << 2))
        elif op == 5: br(R[rs] != R[rt], cur_pc + 4 + (simm << 2))
        elif op == 6: br(s32(R[rs]) <= 0, cur_pc + 4 + (simm << 2))
        elif op == 7: br(s32(R[rs]) > 0, cur_pc + 4 + (simm << 2))
        elif op in (8, 9): wr = (rt, R[rs] + simm)
        elif op == 10: wr = (rt, int(s32(R[rs]) < simm))
        elif op == 11: wr = (rt, int(R[rs] < (simm & 0xFFFFFFFF)))
        elif op == 12: wr = (rt, R[rs] & imm)
        elif op == 13: wr = (rt, R[rs] | imm)
        elif op == 14: wr = (rt, R[rs] ^ imm)
        elif op == 15: wr = (rt, imm << 16)
        elif op in (32, 33, 35, 36, 37, 34, 38):
            a = (R[rs] + simm) & 0xFFFFFFFF
            if op == 32: v = s16(mem.r(a, 1) | (0xFF00 if mem.r(a, 1) & 0x80 else 0)) & 0xFFFFFFFF
            elif op == 33: v = s16(mem.r(a, 2)) & 0xFFFFFFFF
            elif op == 35: v = mem.r(a, 4)
            elif op == 36: v = mem.r(a, 1)
            elif op == 37: v = mem.r(a, 2)
            else:
                old = pending[1] if pending and pending[0] == rt else R[rt]
                w = mem.r(a & ~3, 4); s = a & 3
                if op == 34: v = (old & (0x00FFFFFF >> (s * 8))) | (w << ((3 - s) * 8))
                else: v = (old & ~(0xFFFFFFFF >> (s * 8))) | (w >> (s * 8))
            new_pending = (rt, v & 0xFFFFFFFF)
        elif op in (40, 41, 43):
            a = (R[rs] + simm) & 0xFFFFFFFF
            mem.w(a, R[rt], {40: 1, 41: 2, 43: 4}[op])
        elif op in (42, 46):
            a = (R[rs] + simm) & 0xFFFFFFFF; s = a & 3; w = mem.r(a & ~3, 4); v = R[rt]
            if op == 42: w = (w & ~(0xFFFFFFFF >> ((3 - s) * 8))) | (v >> ((3 - s) * 8))
            else: w = (w & ~((0xFFFFFFFF << (s * 8)) & 0xFFFFFFFF)) | ((v << (s * 8)) & 0xFFFFFFFF)
            mem.w(a & ~3, w, 4)
        elif op == 16 and rs == 0: wr = (rt, cop0[rd])
        elif op == 16 and rs == 4: cop0[rd] = R[rt]
        elif op in (16, 18, 50, 58):
            raise RuntimeError(f"coprocessor op at {cur_pc:08X}")
        else:
            raise RuntimeError(f"op {op} at {cur_pc:08X}")
        # retire: previous load lands now (unless this instruction wrote the same reg)
        if pending and not (wr and wr[0] == pending[0]):
            regs[pending[0]] = pending[1]
        if wr and wr[0]:
            regs[wr[0]] = wr[1] & 0xFFFFFFFF
        pending = new_pending if new_pending and new_pending[0] else None
        regs[0] = 0
        steps += 1
    if pending: regs[pending[0]] = pending[1]
    return regs, steps


def main():
    cpu_in, ram_in, scr_in, ram_out, entry = sys.argv[1:6]
    mem = Mem(open(ram_in, "rb").read(), open(scr_in, "rb").read())
    regs, steps = run(open(cpu_in, "rb").read(), mem, int(entry, 16))
    print(f"reference: {steps} instructions, v0={regs[2]:08X} s1={regs[17]:08X} sp={regs[29]:08X}")
    if len(sys.argv) > 6:
        out = struct.unpack_from("<32I", open(sys.argv[6], "rb").read(), 0)
        print(f"recompiled: v0={out[2]:08X} s1={out[17]:08X} sp={out[29]:08X}")
    got = open(ram_out, "rb").read()
    diffs = [a for a in range(0, len(got), 4) if got[a:a + 4] != mem.ram[a:a + 4]]
    print(f"{len(diffs)} differing words")
    if diffs:
        print("first differences (addr: recompiled vs reference):")
        for a in diffs[:12]:
            print(f"  {0x80000000 + a:08X}: {got[a:a+4].hex()} vs {mem.ram[a:a+4].hex()}")


if __name__ == "__main__":
    main()
