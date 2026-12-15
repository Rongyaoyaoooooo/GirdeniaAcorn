"""Differential test: the C made from 32-bit ARM instructions vs Unicorn, one instruction at a time.

Usage (from tools/, MSYS2 UCRT64's clang on the PATH): test_lift32.py <nso>... [--per N] [--seed N]
Takes the instructions the modules hold, a few of each shape (the C with its numbers left out).
"""
import argparse
import os
import random
import re
import struct
import subprocess
import sys
import zlib

import unicorn as uc
from unicorn import arm_const as A

from lifter32 import COND_FLAGS, Lifter32, set_code
from nso import Nso

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE, BUF, BUF_SIZE = 0x00200000, 0x40000000, 0x4000
MID = BUF + 0x2000
SPECIAL = [0, 1, 2, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x3F800000, 0xBF800000, 0xFF, 0xFFFF, 0x8000, 31, 32, 33, 64]
REGS = [A.UC_ARM_REG_R0 + i for i in range(13)] + [A.UC_ARM_REG_SP, A.UC_ARM_REG_LR]


class Nso32(Nso):
    def _parse_mod0(self):
        pass


def rand32(r):
    k = r.random()
    if k < 0.3: return r.choice(SPECIAL)
    if k < 0.5: return r.getrandbits(8)
    if k < 0.65: return struct.unpack('<I', struct.pack('<f', r.uniform(-1000, 1000)))[0]
    return r.getrandbits(32)


def rand_d(r):
    k = r.random()
    if k < 0.55:
        f = [r.uniform(-100, 100), r.uniform(-3e9, 3e9) if r.random() < 0.1 else r.uniform(-100, 100)]
        if r.random() < 0.12: f[r.randrange(2)] = r.choice([0.0, -0.0, float('inf'), float('-inf'), float('nan'), 1.0, 0.5, -2.5])
        return struct.unpack('<Q', struct.pack('<2f', *f))[0]
    if k < 0.75: return struct.unpack('<Q', struct.pack('<d', r.choice([r.uniform(-1e6, 1e6), r.uniform(-5e9, 5e9), 0.0, 1.5])))[0]
    if k < 0.85: return int.from_bytes(bytes(r.choice([0, 1, 127, 128, 255, r.randrange(256)]) for _ in range(8)), 'little')
    return r.getrandbits(64)


def is_mem(w):
    op = w >> 25 & 7
    if w >> 28 == 15: return w >> 24 & 0xF in (4,)
    return op in (2, 4) or (op == 3 and not w >> 4 & 1) or (op == 6) or (op == 0 and w >> 4 & 9 == 9 and (w >> 5 & 3 or w >> 24 & 1))


def lane_ok(a, b, single):
    if a == b: return True
    e, m = (0x7F800000, 0x7FFFFFFF) if single else (0x7FF << 52, (1 << 63) - 1)
    if a & m > e and b & m > e: return True  # NaNs: which one isn't modeled
    return not a & e and not b & e  # tiny: NEON flushes them


def same_d(a, b):
    if a == b: return True
    if lane_ok(a, b, False): return True
    return lane_ok(a & 0xFFFFFFFF, b & 0xFFFFFFFF, True) and lane_ok(a >> 32, b >> 32, True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('nso', nargs='+')
    ap.add_argument('--per', type=int, default=6)
    ap.add_argument('--runs', type=int, default=4)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--show', type=int, default=40)
    args = ap.parse_args()
    r = random.Random(args.seed)
    L = Lifter32()
    words = set()
    for p in args.nso:
        n = Nso32(p)
        words |= set(struct.unpack(f'<{n.text[1] // 4}I', bytes(n.image[n.text[0]:n.text[0] + n.text[1] // 4 * 4])))
    words = sorted(words)
    r.shuffle(words)
    shapes = {}
    for w in words:
        i = L.lift(w, CODE)
        if i.kind not in ('op', 'sel') or i.lit or (isinstance(i.code, str) and ('SVC' in i.code or 'rt_ticks' in i.code or 'c->tpidr' in i.code)): continue
        if 'x8(c' in str(i.code) or 'x16(c' in str(i.code) or 'x32(c' in str(i.code) or 'x64(c' in str(i.code): continue  # (exclusives)
        key = str(i.kind) + str(i.setter or i.code) + ('c' if i.cond < 14 else '')
        if 'SHUF' not in key: key = re.sub(r'\br\d+\b|\bsp\b|\blr\b', 'R', re.sub(r'0x[0-9a-f]+', '0', re.sub(r'\b\d+\b', '0', key)))
        else: key = re.sub(r'(V\([a-z0-9]+, )\d+\)', r'\1)', key)
        s = shapes.setdefault(key, [])
        if len(s) < args.per: s.append(w)
    tests = [w for s in shapes.values() for w in s]
    print(f'{len(words)} different words, {len(shapes)} shapes, {len(tests)} instructions, {args.runs} runs each')
    out = os.path.join(ROOT, 'build', 'lift32')
    os.makedirs(out, exist_ok=True)
    body = ['#include "cpu32.h"\n']
    for k, w in enumerate(tests):
        i = L.lift(w, CODE)
        code = set_code(i.setter, 31) if i.setter else i.code[1] % f'({COND_FLAGS[i.code[0]]})' if i.kind == 'sel' else i.code
        body.append(f'static void t_{k}(Cpu *restrict c, uint32_t *f) {{ uint32_t fN = f[0], fZ = f[1], fC = f[2], fV = f[3], fa, fb, fr; float fx, fy; double dx, dy; '
                    f'if ({COND_FLAGS[i.cond]}) {{ {code} }} f[0] = fN; f[1] = fZ; f[2] = fC; f[3] = fV; }}\n')
    body.append('void (*const tests[])(Cpu *restrict, uint32_t *) = {' + ', '.join(f't_{k}' for k in range(len(tests))) + '};\n')
    open(os.path.join(out, 'tests.c'), 'w').write(''.join(body))
    exe = os.path.join(out, 'test.exe')
    subprocess.check_call(['clang', '-O1', '-march=x86-64-v3', '-fno-strict-aliasing', '-Wno-everything', '-I' + os.path.join(ROOT, 'runtime'),
                           os.path.join(out, 'tests.c'), os.path.join(ROOT, 'tools', 'test_harness32.c'), '-o', exe])
    buf0 = bytes(r.getrandbits(8) for _ in range(BUF_SIZE))
    cases = []
    for k, w in enumerate(tests):
        for _ in range(args.runs):
            regs = [rand32(r) for _ in range(15)]
            if is_mem(w):
                if w >> 28 == 15: rm, rn = w & 15, w >> 16 & 15
                else: rm, rn = w & 15, w >> 16 & 15
                if rm < 15: regs[rm] = r.randrange(64) * 4
                if rn < 15: regs[rn] = MID + r.randrange(16) * 16
            else: regs[13] = rand32(r) & ~3
            cases.append((k, regs, [r.getrandbits(1) for _ in range(4)], [rand_d(r) for _ in range(32)]))
    with open(os.path.join(out, 'in.bin'), 'wb') as f:
        f.write(buf0)
        for k, regs, fl, d in cases: f.write(struct.pack('<I15I4I32Q', k, *regs, *fl, *d))
    res = subprocess.run([exe, os.path.join(out, 'in.bin'), os.path.join(out, 'out.bin')])
    if res.returncode: sys.exit(f'harness: {res.returncode}')
    data = open(os.path.join(out, 'out.bin'), 'rb').read()
    fmt = '<15I4II32QI'
    size = struct.calcsize(fmt)
    mu = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
    mu.ctl_set_cpu_model(A.UC_CPU_ARM_MAX)
    mu.mem_map(CODE, 0x1000)
    mu.mem_map(BUF, BUF_SIZE)
    mu.reg_write(A.UC_ARM_REG_C1_C0_2, mu.reg_read(A.UC_ARM_REG_C1_C0_2) | 0xF << 20)
    mu.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
    bad, skipped, ok = {}, {}, 0
    for j, (k, regs, fl, d) in enumerate(cases):
        w = tests[k]
        o = struct.unpack_from(fmt, data, j * size)
        mu.mem_write(CODE, struct.pack('<I', w))
        mu.mem_write(BUF, buf0)
        for i in range(15): mu.reg_write(REGS[i], regs[i])
        mu.reg_write(A.UC_ARM_REG_CPSR, 0x10 | fl[0] << 31 | fl[1] << 30 | fl[2] << 29 | fl[3] << 28)
        mu.reg_write(A.UC_ARM_REG_FPSCR, 0)
        for i in range(32): mu.reg_write(A.UC_ARM_REG_D0 + i, d[i])
        try: mu.emu_start(CODE, CODE + 4, count=1)
        except uc.UcError as e:
            skipped.setdefault(str(e), set()).add(w)
            continue
        why = []
        for i in range(15):
            v = mu.reg_read(REGS[i])
            if v != o[i] and not (w >> 24 & 0xF == 14 and 0): why.append(f'r{i} {o[i]:x}, want {v:x}')
        cp = mu.reg_read(A.UC_ARM_REG_CPSR)
        for i, n in enumerate('NZCV'):
            if (cp >> (31 - i)) & 1 != o[15 + i]: why.append(f'flag {n} {o[15 + i]}')
        fs = mu.reg_read(A.UC_ARM_REG_FPSCR)
        if (fs ^ o[19]) >> 28: why.append(f'fpscr {o[19]:x}, want {fs:x}')
        for i in range(32):
            v = mu.reg_read(A.UC_ARM_REG_D0 + i)
            if not same_d(o[20 + i], v): why.append(f'd{i} {o[20 + i]:016x}, want {v:016x}')
        if zlib.crc32(bytes(mu.mem_read(BUF, BUF_SIZE))) != o[52]: why.append('memory')
        if why: bad.setdefault(k, []).append((why, regs, d))
        else: ok += 1
    print(f'{ok} runs the same, {len(bad)} instructions differ; not run by Unicorn: ' + ', '.join(f'{e}: {len(s)}' for e, s in skipped.items()))
    import capstone
    cs = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM | capstone.CS_MODE_V8)
    dis = lambda w: next((f'{m} {o}' for _, _, m, o in cs.disasm_lite(struct.pack('<I', w), CODE)), '?')
    for k in list(bad)[:args.show]:
        w = tests[k]
        i = L.lift(w, CODE)
        print(f'{w:08x} {dis(w)}\n    {i.setter or i.code}\n    {len(bad[k])}/{args.runs}: ' + '; '.join(bad[k][0][0][:5]))
    for e, s in skipped.items(): print(e, [f'{w:08x} {dis(w)}' for w in sorted(s)[:12]])
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
