"""Generate C for a whole 32-bit ARM NSO module (Pikmin 3 Deluxe), with tools/lifter32.py.

Usage: gen32.py <name> <nso> <guest base> <outdir> [--chunk-bytes N]

Functions start where the module's unwind table (.ARM.exidx), its symbols, relocations and the code itself (calls, code
addresses it computes) say one does. Each one is the code reached from its start: a branch to another function's start is
a tail call, a branch anywhere else is part of this one (code two functions share is in both). Literal pools are
constants: the text never changes.
"""
import argparse
import os
import re
import struct
import sys
import time
from collections import Counter, deque

from lifter32 import (C, COND_FLAGS, COND_USES, NZCV, P, Ins, Lifter32, cond_direct, set_code, setter_sets)

R_ARM_ABS32, R_ARM_GLOB_DAT, R_ARM_JUMP_SLOT, R_ARM_RELATIVE = 2, 21, 22, 23
GUEST_WINDOW = 0x7000000000

# Runtime functions called at a function's start (before its first instruction; they may change its arguments), per
# module by its build id. New Super Mario Bros. U Deluxe v1.0.0's main:
#   0xb0c034 sead::Projection::doUpdateDeviceMatrix(this r0, device matrix r1, matrix r2, posture r3), shared by its
#            four classes: every camera's projection, a course's, the map's and the HUD layouts' alike - fitted to a
#            window taller than 16:9 (runtime/hle/game.c rt_projection_device32); the scene switch (main 0x9f6028: a
#            life lost goes straight back into the course - rt_scene_switch32)
HOOKS = {
    'aee6dccc06d9c05b': {0xb0c034: 'rt_projection_device32', 0x9f6028: 'rt_scene_switch32', 0x9ee160: 'rt_title_menu32', 0x9ee8a8: 'rt_title_menu32', 0xb0c42c: 'rt_persp_set32'},
}
# Runtime functions called at an instruction inside a function (before it runs; every way there - fall-through and
# branches alike - goes through the call), per module by its build id. NSMBUD v1.0.0's main:
#   0x9fc9cc the end of BgScrollMgr's per-frame update (main 0x9fc54c, this r4): its screen box is the camera's
#            16:9 view, made again each frame - widened to a wider window's view (runtime/hle/game.c rt_bgscroll_wide32)
#   0xa58ef0 nn::ui2d's Pane::Calculate (main 0xa58d50, the pane r8) after the pane's global matrix is made, before its
#            children's: the HUD's groups at the screen's sides marked for the renderer (game.c rt_ui2d_pane_calc32)
SITES = {
    'aee6dccc06d9c05b': {0x663b58: 'rt_stock32', 0x9fc9cc: 'rt_bgscroll_wide32', 0xa58ef0: 'rt_ui2d_pane_calc32'},
}


class Nso32:
    def __init__(self, path):
        import lz4.block
        raw = open(path, 'rb').read()
        assert raw[:4] == b'NSO0', path
        flags = struct.unpack_from('<I', raw, 0xC)[0]
        segs = []
        for i in range(3):
            fo, mo, ds = struct.unpack_from('<III', raw, 0x10 + i * 0x10)
            cs = struct.unpack_from('<I', raw, 0x60 + i * 4)[0]
            d = raw[fo:fo + cs]
            segs.append((mo, lz4.block.decompress(d, uncompressed_size=ds) if flags >> i & 1 else d))
        bss = struct.unpack_from('<I', raw, 0x3C)[0]
        self.text = (segs[0][0], len(segs[0][1]))
        self.size = (segs[2][0] + len(segs[2][1]) + bss + 0xFFF) & ~0xFFF
        img = bytearray(self.size)
        for o, d in segs:
            img[o:o + len(d)] = d
        self.image = img
        u32 = lambda o: struct.unpack_from('<I', img, o)[0]
        mod = u32(4)
        assert img[mod:mod + 4] == b'MOD0'
        f = struct.unpack_from('<7i', img, mod)
        dyn, self.exidx = mod + f[1], (mod + f[4], mod + f[5])
        T = {}
        while True:
            a, b = struct.unpack_from('<II', img, dyn)
            dyn += 8
            if a == 0: break
            T.setdefault(a, b)
        st = T.get(5, 0)
        cstr = lambda o: img[o:img.index(b'\0', o)].decode('utf8', 'replace')
        self.syms = []
        for i in range(u32(T[4] + 4) if 4 in T else 0):
            nm, val, sz, inf, oth, sh = struct.unpack_from('<IIIBBH', img, T[6] + 16 * i)
            self.syms.append((cstr(st + nm), inf, sh, val, sz))
        self.relocs = []
        for t, z in ((17, 18), (23, 2)):
            if t in T and z in T:
                for i in range(T[z] // 8):
                    off, info = struct.unpack_from('<II', img, T[t] + 8 * i)
                    self.relocs.append((off, info & 255, info >> 8))

    def u32(self, a):
        return struct.unpack_from('<I', self.image, a)[0]


NORETURN = {'abort', 'exit', '_exit', '_Exit', 'quick_exit', '__cxa_throw', '__cxa_rethrow', '__cxa_bad_cast', '__cxa_bad_typeid',
            '__cxa_pure_virtual', '__cxa_deleted_virtual', '_Unwind_Resume', '__stack_chk_fail', '__assert_fail', '__assert_func',
            '_ZSt9terminatev', '_ZSt10unexpectedv', 'longjmp', '_longjmp', 'siglongjmp', '__cxa_call_unexpected', 'pthread_exit',
            '__aeabi_unwind_cpp_pr0'}


def is_noreturn(n):
    return n in NORETURN or 'AbortImpl' in n or n.startswith('_ZSt') and '__throw_' in n or 'UnexpectedDefault' in n


def ror(v, r):
    return ((v >> r) | (v << (32 - r))) & 0xFFFFFFFF if r & 31 else v


def fname(g):
    return f'f_{g:x}'


def flags_set(w):
    """An A32 instruction that may change the condition flags (or ends a straight run: a branch, svc, the
    unconditional space): the search for a jump table's bound stops at it"""
    if w >> 28 == 15 or w & 0x0F000000 == 0x0F000000: return True     # unconditional space, svc
    if w & 0x0E000000 == 0x0A000000: return True                       # b / bl
    if w & 0x0FFF0FFF == 0x0EF10A10: return True                       # vmrs APSR_nzcv, fpscr
    if w & 0x0FFFFFF0 == 0x012FFF10 or w & 0x0FFFFFF0 == 0x012FFF30: return True  # bx / blx register
    if w & 0x0C000000 == 0 and w & 1 << 20 and not (w & 0x0F900000 == 0x01000000): return True  # data processing, S (cmp...)
    if w & 0x0FB00000 == 0x03200000 or w & 0x0FB000F0 == 0x01200000: return True  # msr
    return False


class Module:
    def __init__(self, name, path, base):
        self.name, self.base = name, base
        self.nso = n = Nso32(path)
        bid = open(path, 'rb').read(0x48)[0x40:0x48].hex()
        self.hooks, self.sites = HOOKS.get(bid, {}), SITES.get(bid, {})
        self.lo, self.hi = base + n.text[0], base + n.text[0] + n.text[1]
        self.words = struct.unpack(f'<{n.text[1] // 4}I', bytes(n.image[n.text[0]:n.text[0] + n.text[1] // 4 * 4]))
        self.L = Lifter32()
        self.cache = {}
        self.stats = Counter()
        self.data = set()  # literal pools and jump tables (addresses)
        self.relocated = {}  # address -> value after relocation (the module at base)
        for off, typ, sym in n.relocs:
            if typ == R_ARM_RELATIVE:
                self.relocated[base + off] = (n.u32(off) + base) & 0xFFFFFFFF

    def in_text(self, a):
        return self.lo <= a < self.hi and not a & 3

    def word(self, a):
        return self.words[(a - self.lo) >> 2]

    def lift(self, a):
        i = self.cache.get(a)
        if i is None:
            i = self.cache[a] = self.L.lift(self.word(a), a)
        return i

    def lit_value(self, addr, size):
        """A literal's value, or None (not in this module's text or rodata)"""
        o = addr - self.base
        if not 0 <= o < len(self.nso.image) - 8: return None
        if o >= self.nso.text[1] and self.base + o not in self.relocated and size == 4:
            return None  # (past the text: data that may change; only the text's literal pools are constants)
        if o >= self.nso.text[1]: return None
        if size == 4: return self.relocated.get(addr, self.nso.u32(o))
        if size == 2: return struct.unpack_from('<H', self.nso.image, o)[0]
        if size == 1: return self.nso.image[o]
        if size == 8: return struct.unpack_from('<Q', self.nso.image, o)[0]
        return None

    def starts(self):
        n, s = self.nso, set()
        for o in range(*n.exidx, 8):
            a = n.u32(o)
            s.add(self.base + ((o + (a & 0x7FFFFFFF) - (0x80000000 if a & 0x40000000 else 0)) & 0xFFFFFFFF))
        for nm, inf, sh, val, sz in n.syms:
            if sh and inf & 15 == 2: s.add(self.base + val)
        for a, v in self.relocated.items():
            if self.in_text(v) and not (self.lo <= a < self.hi): s.add(v)
        return {a for a in s if self.in_text(a)}

    # ---------------------------------------------------------------- one function: the code reached from its start
    def jump_table(self, a, rb, ro):
        """`add pc, rb, ro` after `ldr ro, [rb, ri, lsl #2]` and `add rb, pc, #k`: the table's targets, or None. (Or the
        other way around, as SDK 4's compiler has it: `add r3, pc, #k`, `ldr r2, [r2, r3]`, `add pc, r2, r3`.)"""
        base = None
        for reg in (rb, ro):
            for b in range(a - 4, max(self.lo, a - 64), -4):
                w = self.word(b)
                if w & 0x0FFFF000 == 0x028F0000 | reg << 12:  # add reg, pc, #imm
                    rot = (w >> 8 & 15) * 2
                    base = (b + 8 + (((w & 0xFF) >> rot) | ((w & 0xFF) << (32 - rot))) & 0xFFFFFFFF) & 0xFFFFFFFF
                    break
            if base is not None: break
        if base is None or not self.in_text(base): return None
        # the bound: `cmp ri, #n` then `bhi` / `bhs` past the table (some targets lie before it: a loop's start). The
        # branch may come up to two instructions after the compare, past ones that leave the flags alone (main 0xa03818:
        # `cmp r1, #0xf`, `vmov.f32 s0, s2`, `bhi`; read as the `cmp r1, #1` before it, the table was 2 entries of 16 and
        # New Super Luigi U crashed in 1-1 on the 9th, issue #5); the nearest such compare is the table's.
        count = None
        for b in range(a - 4, max(self.lo, a - 64), -4):
            w, w2 = self.word(b), None
            if w & 0x0FF0F000 != 0x03500000: continue
            for c in (b + 4, b + 8, b + 12):
                if c >= a: break
                wc = self.word(c)
                if wc & 0x0F000000 == 0x0A000000 or flags_set(wc):
                    w2 = wc
                    break
            if w2 is not None and w2 & 0x0F000000 == 0x0A000000 and w2 >> 28 in (8, 2):
                rot = (w >> 8 & 15) * 2
                n = ((w & 0xFF) >> rot | (w & 0xFF) << (32 - rot)) & 0xFFFFFFFF if rot else w & 0xFF
                count = n + 1 if w2 >> 28 == 8 else n
                # (the bound on the index shifted right: `lsr r1, r0, #k`, `cmp r1, #n` - 2^k times as many entries)
                rc = w >> 16 & 15
                for c in range(b - 4, max(self.lo, b - 16), -4):
                    wl = self.word(c)
                    if wl & 0x0FEF0070 == 0x01A00020 and (wl >> 12) & 15 == rc and (wl >> 7) & 31:
                        count <<= (wl >> 7) & 31
                        break
                break
        tgts, i = [], 0
        lim = self.hi
        while (i < count if count is not None else base + 4 * i < lim) and i < 4096:
            v = (base + self.word(base + 4 * i)) & 0xFFFFFFFF
            if not self.in_text(v) or (count is None and v < base): break
            tgts.append(v)
            if v >= base: lim = min(lim, v)
            i += 1
        if not tgts: return None
        for k in range(i): self.data.add(base + 4 * k)
        return tgts

    def plt_target(self, a):
        """The import a PLT stub at a jumps to (its name), or None"""
        try:
            w0, w1, w2 = self.word(a), self.word(a + 4), self.word(a + 8)
        except IndexError:
            return None
        if w0 & 0xFFFFF000 != 0xE28FC000 or w1 & 0xFFFFF000 != 0xE28CC000 or w2 & 0xFFFFF000 != 0xE5BCF000: return None
        imm = lambda w: ror(w & 0xFF, (w >> 8 & 15) * 2)
        got = (a + 8 + imm(w0) + imm(w1) + (w2 & 0xFFF)) & 0xFFFFFFFF
        return self.got_names.get(got)

    def noreturn_names(self):
        """Functions that never return, by name: this module's own and the imports its PLT stubs jump to"""
        self.got_names = {}
        n = self.nso
        for off, typ, sym in n.relocs:
            if typ in (R_ARM_JUMP_SLOT, R_ARM_GLOB_DAT, R_ARM_ABS32) and sym < len(n.syms):
                self.got_names[self.base + off] = n.syms[sym][0]
        self.names = {self.base + v: nm for nm, inf, sh, v, sz in n.syms if sh and inf & 15 == 2}
        out = {a for a, nm in self.names.items() if is_noreturn(nm)}
        return out

    def computed_jump(self, a, entries):
        """`bx rX` with rX worked out from pc a few instructions before (`add rX, pc, #k`, then arithmetic): a jump into
        the code that follows, up to the next function; those instructions, or None"""
        i = self.lift(a)
        if not isinstance(i.target, str) or not re.fullmatch(r'r\d+|sp', i.target or ''): return None
        for b in range(a - 4, max(self.lo, a - 40), -4):
            j = self.lift(b)
            if j.kind != 'op': return None
            if j.pcrel and isinstance(j.code, str) and re.match(r'(r\d+) = 0x[0-9a-f]+u \+ 0x[0-9a-f]+u;$', j.code): break
        else:
            return None
        nxt = min((e for e in self.sorted_entries(entries) if e > a), default=self.hi)
        return list(range(a + 4, min(nxt, a + 4 + 4 * 1024), 4))

    def sorted_entries(self, entries):
        if getattr(self, '_se', None) is None or self._se_n != len(entries):
            self._se, self._se_n = sorted(entries), len(entries)
        return self._se

    def explore(self, entry, entries, noret=()):
        """The instructions reached from entry (not crossing into other functions' starts), and what it refers to"""
        seen, todo, ext, tables, calls, refs = set(), deque([entry]), set(), {}, set(), set()
        while todo:
            a = todo.popleft()
            if a in seen: continue
            if not self.in_text(a):
                continue
            seen.add(a)
            i = self.lift(a)
            k = i.kind
            if i.lit: self.data.add(i.lit[0] & ~3)
            nxt = a + 4
            fall = True
            if k == 'b':
                t = i.target
                if t in entries and t != entry: ext.add(t)
                elif self.in_text(t): todo.append(t)
                fall = i.cond != 14
            elif k == 'bl':
                calls.add(i.target)
                if i.target in noret: fall = i.cond != 14
            elif k == 'bx':
                cj = self.computed_jump(a, entries)
                if cj:  # (a jump into this function's own code: compiler-rt's division, unrolled)
                    tables[a] = cj
                    todo.extend(cj)
                    self.stats['computed jumps'] += 1
                fall = i.cond != 14
            elif k == 'ret':
                fall = i.cond != 14
            elif k == 'jt':
                jt = self.jump_table(a, *i.reg)
                if jt:
                    tables[a] = jt
                    for t in jt:
                        if t in entries and t != entry: ext.add(t)
                        else: todo.append(t)
                else:
                    self.stats['jt unresolved'] += 1
                fall = i.cond != 14
            elif k == 'trap':
                fall = False
            elif k == 'op' and i.pcrel and isinstance(i.code, str):
                m = re.match(r'(r\d+|sp|lr) = (0x[0-9a-f]+)u \+ (0x[0-9a-f]+)u;$', i.code)  # add rX, pc, #imm: a code address?
                if m: refs.add(((int(m.group(2), 16) + int(m.group(3), 16)) & 0xFFFFFFFF))
                m = re.match(r'(r\d+|lr) = (0x[0-9a-f]+)u \+ (r\d+|lr);$', i.code)  # add rX, pc, rY: rY a literal's offset?
                if m:
                    ry = {'lr': 14}.get(m.group(3)) or int(m.group(3)[1:])
                    for b in range(a - 4, max(self.lo, a - 40), -4):  # (ldr rY, [pc, #k] a few instructions before)
                        w = self.word(b)
                        if w & 0x0F7F0000 == 0x051F0000 and (w >> 12) & 15 == ry:
                            v = self.lit_value((b + 8 + ((w & 0xFFF) if w >> 23 & 1 else -(w & 0xFFF))) & 0xFFFFFFFF, 4)
                            if v is not None: refs.add((int(m.group(2), 16) + v) & 0xFFFFFFFF)
                            break
            if fall:
                if nxt in entries and nxt != entry: ext.add(nxt)
                else: todo.append(nxt)
        return seen, ext, tables, calls, refs


# ---------------------------------------------------------------- flags across the function: what's needed where
def analyze(m, entry, seen, tables, entries, live_in, flagret):
    """Per instruction: the condition expression or None (direct), what each setter has to leave, the flags live at the
    start. A setter leaves only the flags some later instruction reads; a condition right after its compare uses the
    compared values. Returns (cond_expr, need, setters, live at entry, call sites whose flags are read after)."""
    order = sorted(seen)
    labels = {entry}
    for a in order:
        i = m.lift(a)
        if i.kind == 'b' and i.target in seen: labels.add(i.target)
        if a in tables: labels.update(t for t in tables[a] if t in seen)
    for a in order:  # (an instruction after one that doesn't fall through: reached from elsewhere)
        if a - 4 not in seen: labels.add(a)
    # forward: which conditions come straight from the last compare
    direct, setter = {}, {}
    last = None
    lastf = None  # the last vcmp (its values in fx / fy or dx / dy)
    for a in order:
        i = m.lift(a)
        if a in labels: last = lastf = None
        st = i.setter
        if st and st[0] == 'vmrs':
            st = ('vmrs', lastf is not None, None, lastf, None)
        setter[a] = st
        if i.cond < 14 or i.kind == 'sel':
            cc = i.cond if i.kind != 'sel' else i.code[0]
            direct[a] = cond_direct(last, cc)
        if st:
            if st[0] == 'fcmp':
                lastf = (1 if st[3] else 0) if i.cond == 14 else None
                # (a vmrs read straight from the compared values: another compare after it replaces them - its flags
                # are needed then, as vcmp a; vmrs; vcmp b; movmi; vmrs; vselgt does)
                if last is not None and last[0] == 'vmrs' and last[1]: last = None
            else:
                last = st if i.cond == 14 else None
        elif i.writes & NZCV: last = None
        elif i.writes & P: lastf = None
        if i.kind in ('bl', 'blx'): last = lastf = None
    # backward liveness
    succ, uses, defs = {}, {}, {}
    for a in order:
        i = m.lift(a)
        s = []
        k = i.kind
        term = (k in ('b', 'ret', 'bx', 'jt', 'trap') and i.cond == 14)
        if not term and a + 4 in seen: s.append(a + 4)
        if k == 'b' and i.target in seen: s.append(i.target)
        if a in tables: s += [t for t in tables[a] if t in seen]
        succ[a] = s
        st = setter[a]
        u = i.uses
        if st and st[0] == 'vmrs' and st[1]: u &= ~P
        cc = i.cond if k != 'sel' else i.code[0]
        if (i.cond < 14 or k == 'sel') and direct.get(a) is None: u |= COND_USES[cc]
        uses[a] = u
        d = setter_sets(st) if st and i.cond == 14 else 0
        if i.cond == 14: d |= i.writes
        defs[a] = d
    def exit_live(a):  # flags needed where control leaves the function
        i = m.lift(a)
        x = 0
        if i.kind == 'ret': x |= NZCV if entry in flagret else 0
        if i.kind == 'b' and i.target not in seen: x |= live_in.get(i.target, 0) | (NZCV if entry in flagret else 0)
        if a + 4 not in seen and i.kind not in ('ret', 'bx', 'jt', 'trap') and not (i.kind == 'b' and i.cond == 14):
            x |= live_in.get(a + 4, 0) | (NZCV if entry in flagret else 0)
        return x
    live_out = {a: 0 for a in order}
    live_at = {a: 0 for a in order}
    changed = True
    while changed:
        changed = False
        for a in reversed(order):
            o = exit_live(a)
            for s in succ[a]: o |= live_at[s]
            i = m.lift(a)
            if i.kind in ('bl', 'blx'):  # (a call: what it leaves comes from the callee, if it says so)
                inn = (o & ~(NZCV | P)) | uses[a]
            else:
                inn = (o & ~defs[a]) | uses[a]
                st = setter[a]
                if st and st[0] == 'logic' and st[4] and 'fC' in st[4] and o & C: inn |= C  # (a shift by 0 keeps it)
            if o != live_out[a] or inn != live_at[a]:
                live_out[a], live_at[a] = o, inn
                changed = True
    need = {a: (live_out[a] & setter_sets(setter[a]) if setter[a] else 0) for a in order}
    readers = {m.lift(a).target for a in order if m.lift(a).kind == 'bl' and live_out[a] & NZCV}
    return labels, direct, setter, need, live_at[entry], readers, live_out


def emit(m, entry, seen, tables, entries, labels, direct, setter, need, live_entry, flagret, live_in, live_out, noret):
    out = [f'void {fname(GUEST_WINDOW + entry)}(Cpu *restrict c) {{', f'    ENTER32({entry:#x}u);',
           '    uint32_t fN = 0, fZ = 0, fC = 0, fV = 0, fa = 0, fb = 0, fr = 0; float fx = 0, fy = 0; double dx = 0, dy = 0;']
    # Deluxe: keep the storage decision local to this pickup. The common
    # handler overwrites r1 before calling the score popup, then retires the
    # actor. Skip only the award, including its popup, never the retirement.
    pickup = entry == 0x663cd0 and m.sites.get(0x663b58) == 'rt_stock32'
    if pickup:
        out.append('    const int stored_item = r1 == 0x53544f52u;')
    if entry in m.hooks:  # (a runtime function first: HOOKS)
        out.append(f'    {{ extern void {m.hooks[entry]}(Cpu *restrict c); {m.hooks[entry]}(c); }}')
    if live_entry & NZCV:
        out.append('    fN = c->nzcv >> 31; fZ = c->nzcv >> 30 & 1; fC = c->nzcv >> 29 & 1; fV = c->nzcv >> 28 & 1;')
    order = sorted(seen)
    if any(m.lift(a).kind == 'bx' for a in order):
        out.append('    const uint32_t lr0 = lr;')
    if order[0] != entry:  # (code at lower addresses comes first: branches reached it)
        out.append(f'    goto L_{entry:x};')
    refs = set()
    store = 'c->nzcv = (uint64_t)(fN << 31 | fZ << 30 | fC << 29 | fV << 28); '
    # Spin waits: a short loop (a branch back over at most 32 instructions, all of them this function's) that neither
    # stores nor calls. Its loads are volatile, or the compiler would read the memory once and wait forever.
    spin = set()
    for a in order:
        i = m.lift(a)
        if i.kind not in ('b',) or i.target not in seen or i.target > a or a - i.target > 4 * 32: continue
        body = range(i.target, a, 4)
        if all(x in seen and m.lift(x).kind == 'op' and isinstance(m.lift(x).code, str)
               and not re.search(r'\bW(8|16|32|64|128)\(|\bst[lx]\d|SVC|vstn|vtbl', m.lift(x).code) for x in body):
            spin.update(body)

    def tail(t, carry):
        if not m.in_text(t): return f'TRAP({t:#x}u); return;'
        if t not in entries: return f'JUMP32({t:#x}u);'  # (not a function: data that looked like code jumping there)
        refs.add(t)
        s = store if carry & NZCV else ''
        return f'{s}__attribute__((musttail)) return {fname(GUEST_WINDOW + t)}(c);'
    for a in order:
        i = m.lift(a)
        if a in labels: out.append(f'L_{a:x}:;')
        if a in m.sites:  # (a runtime function at this instruction: SITES)
            out.append(f'    {{ extern void {m.sites[a]}(Cpu *restrict c); {m.sites[a]}(c); }}')
        k = i.kind
        cc = i.cond if k != 'sel' else i.code[0]
        cond = direct.get(a) or COND_FLAGS[cc]
        st = setter[a]
        ret_store = store if entry in flagret else ''
        if k == 'op':
            if st: code = set_code(st, need[a])
            elif a in spin and isinstance(i.code, str) and not i.lit: code = re.sub(r'\bL(8|16|32|64)\(', r'LV\1(', i.code)
            elif i.lit and isinstance(i.code, str):  # (a literal pool's word: a constant)
                v = m.lit_value(i.lit[0], {'8': 1, '16': 2, '32': 4, '64': 8}.get((re.search(r'\bL(8|16|32|64)\(', i.code) or [0, '0'])[1], 0))
                code = i.code if v is None else re.sub(r'\bL(8|16|32|64)\([^()]*\)', f'0x{v:x}ull' if v > 0xFFFFFFFF else f'0x{v:x}u', i.code)
            else: code = i.code
        elif k == 'sel': code = i.code[1] % f'({cond})'
        elif k == 'b':
            code = f'goto L_{i.target:x};' if i.target in seen else tail(i.target, live_in.get(i.target, 0) | (NZCV if entry in flagret else 0))
        elif k == 'bl':
            t = i.target
            if m.in_text(t) and t in entries:
                refs.add(t)
                code = f'lr = {a + 4:#x}u; {fname(GUEST_WINDOW + t)}(c);'
            else:
                code = f'lr = {a + 4:#x}u; CALL32({t:#x}u);'
            if pickup and a == 0x663dd8:
                assert t == 0x2221a0
                code = 'if (!stored_item) { ' + code + ' }'
            if t in noret and i.cond == 14: code += ' return;'
            if t in flagret and live_out[a] & NZCV:
                code += ' fN = c->nzcv >> 31; fZ = c->nzcv >> 30 & 1; fC = c->nzcv >> 29 & 1; fV = c->nzcv >> 28 & 1;'
        elif k == 'blx': code = f'{{ uint32_t t = {i.target}; lr = {a + 4:#x}u; CALL32(t); }}'
        elif k == 'ret': code = f'{i.code} {ret_store}return;'
        elif k == 'bx':
            cases = ' '.join(f'case {t:#x}u: goto L_{t:x};' for t in tables.get(a, ()) if t in seen)
            sw = f'switch (t) {{ {cases} default: break; }} ' if cases else ''
            code = f'{{ {i.code} uint32_t t = {i.target}; {sw}{ret_store}if (t == lr0) return; JUMP32(t); }}'
        elif k == 'jt':
            jt = tables.get(a)
            cases = ' '.join(f'case {t:#x}u: {"goto L_%x;" % t if t in seen else tail(t, 0)}' for t in sorted(set(jt or [])))
            code = f'{{ uint32_t t = {i.target}; switch (t) {{ {cases} default: break; }} JUMP32(t); }}'
        else:
            code = f'TRAP({a:#x}u); /* {i.code} */'
            m.stats['traps'] += 1
            out.append(f'    {code}' if i.cond == 14 else f'    if ({cond}) {{ {code} }}')
            continue
        out.append(f'    {code}' if i.cond == 14 or k == 'sel' else f'    if ({cond}) {{ {code} }}')
        if a + 4 not in seen and not (k in ('b', 'ret', 'bx', 'jt') and i.cond == 14) and not (k == 'bl' and i.target in noret and i.cond == 14):
            out.append('    ' + tail(a + 4, live_in.get(a + 4, 0)))
    out.append('}')
    return out, refs


def write_if_changed(path, text):
    try:
        with open(path) as f:
            if f.read() == text: return
    except FileNotFoundError:
        pass
    with open(path, 'w', newline='\n') as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('name')
    ap.add_argument('nso')
    ap.add_argument('base', type=lambda s: int(s, 0))
    ap.add_argument('outdir')
    ap.add_argument('--chunk-bytes', type=int, default=1500000)
    ap.add_argument('--chunk', type=int, default=1500)
    args = ap.parse_args()
    t0 = time.time()
    m = Module(args.name, args.nso, args.base)
    entries = m.starts()
    first = len(entries)
    noret = m.noreturn_names()
    found = {}
    todo = set(entries)
    rounds = 0
    while todo:  # (calls and computed code addresses add functions; their code may add more)
        rounds += 1
        new = set()
        if rounds > 1 or True:
            for e in entries:  # (stubs of imports that never return)
                nm = m.plt_target(e) if e not in noret else None
                if nm and is_noreturn(nm): noret.add(e)
        for e in sorted(todo):
            r = found[e] = m.explore(e, entries, noret)
            for t in r[3] | r[4]:
                if m.in_text(t) and t not in entries and t not in m.data and m.lift(t).kind != 'trap': new.add(t)
        todo = new - entries
        entries |= todo
        if todo:  # (a new start inside a function found already: that one is explored again, ending there)
            for e in list(found):
                if found[e][0] & todo: found.pop(e)
            todo |= set(entries) - set(found)
    # Code nothing reached that starts as a function does (push {..., lr} right after a return or a jump): the linker
    # merges neighbouring functions' identical unwind entries, so some functions have none of their own
    for rnd in range(8):
        covered = set().union(*(r[0] for r in found.values())) | m.data
        new = set()
        for idx in range(len(m.words)):
            a = m.lo + 4 * idx
            w = m.words[idx]
            if a in covered or a in entries or w & 0xFFFF4000 != 0xE92D4000: continue  # (push {..., lr}, always)
            prev = m.lift(a - 4) if a - 4 >= m.lo else None
            if prev is None or (a - 4) in m.data or (prev.kind in ('b', 'ret', 'bx', 'jt', 'trap') and prev.cond == 14) \
                    or (a - 4) not in covered:
                new.add(a)
        new = {a for a in new if m.lift(a).kind == 'op'}
        if not new: break
        entries |= new
        for e in sorted(new): found[e] = m.explore(e, entries, noret)
        for e in list(found):  # (a function that ran into one of them: it ends there now)
            if found[e][0] & new and e not in new: found[e] = m.explore(e, entries, noret)
        print(f'{args.name}: {len(new)} more functions by their prologue', file=sys.stderr)
    while True:  # what those call (or take the address of) is a function too, and what that calls, ...
        new = set()
        for r in found.values():
            for t in r[3] | r[4]:
                if m.in_text(t) and t not in entries and t not in m.data and m.lift(t).kind != 'trap': new.add(t)
        if not new: break
        entries |= new
        for e in list(found):  # (a function that ran into one of them: it ends there now)
            if found[e][0] & new: found.pop(e)
        for e in sorted(set(entries) - set(found)): found[e] = m.explore(e, entries, noret)
        print(f'{args.name}: {len(new)} more functions called from those', file=sys.stderr)
    while True:  # functions that can't return (they end in calls of those that can't, traps or endless loops)
        more = set()
        for e, (seen, ext, tables, calls, refs) in found.items():
            if e in noret: continue
            exits = any(m.lift(a).kind in ('ret', 'bx') for a in seen) or any(t not in noret for t in ext)
            if not exits: more.add(e)
        if not more: break
        noret |= more
        for e in list(found):
            if found[e][3] & more: found[e] = m.explore(e, entries, noret)
    print(f'{args.name}: {len(noret)} functions never return', file=sys.stderr)
    covered = set().union(*(r[0] for r in found.values()))
    words = m.nso.text[1] // 4
    print(f'{args.name}: {first} starts from tables, {len(entries)} functions ({rounds} rounds), {len(covered)} of {words} '
          f'words are code ({sum(len(r[0]) for r in found.values())} emitted), {len(m.data)} data words, {dict(m.stats)}, '
          f'{time.time() - t0:.0f}s', file=sys.stderr)
    # flags: which functions start with some live, which return them in flags (rare: run-time helpers)
    live_in, flagret = {}, set()
    for rnd in range(6):
        res = {}
        changed = False
        for e in sorted(found):
            seen, ext, tables, calls, refs = found[e]
            res[e] = analyze(m, e, seen, tables, entries, live_in, flagret)
            li, readers = res[e][4], res[e][5]
            if li != live_in.get(e, 0): live_in[e] = li; changed = True
            for t in readers:  # (only the run-time ABI's compares answer in the flags; a call to anything else leaves them undefined)
                nm = m.names.get(t) or m.plt_target(t) or ''
                if t not in flagret and re.fullmatch(r'__aeabi_c[df]r?cmp(eq|le|lt)?', nm): flagret.add(t); changed = True
        if not changed: break
    if os.environ.get('GEN32_WHY'):  # (debug) a few of those, with their code
        import capstone
        cs = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM | capstone.CS_MODE_V8)
        dis = lambda a: next((f'{x[2]} {x[3]}' for x in cs.disasm_lite(struct.pack('<I', m.word(a)), a)), '?')
        syms = {m.base + v: nm for nm, inf, sh, v, sz in m.nso.syms if sh}
        for e in [0x273daa0, 0x2743370] + [e for e in sorted(live_in) if live_in[e] and e not in m.data][-8:]:
            if e not in found: continue
            print('   live', live_in.get(e), 'noret', e in noret, 'plt', m.plt_target(e), file=sys.stderr)
            print('starts with flags', hex(e), syms.get(e, ''), '|', ' ; '.join(dis(a) for a in sorted(found[e][0])[:14]), file=sys.stderr)
        for t in sorted(flagret)[:6]:
            for e in found:
                lo = res[e][6]
                for a in found[e][0]:
                    if m.lift(a).kind == 'bl' and m.lift(a).target == t and lo[a] & NZCV:
                        print('flags after a call', hex(a), syms.get(e, hex(e)), '->', syms.get(t, m.plt_target(t) or hex(t)), '|',
                              ' ; '.join(dis(x) for x in range(a - 8, a + 16, 4)), file=sys.stderr)
                        break
                else: continue
                break
    print(f'{args.name}: {sum(1 for v in live_in.values() if v)} functions start with flags set, {len(flagret)} return flags: '
          f'{[hex(x) for x in sorted(flagret)][:12]}', file=sys.stderr)
    os.makedirs(args.outdir, exist_ok=True)
    order = sorted(found)
    nchunks, body, refs, size, fns = 0, [], set(), 0, 0

    def flush(ci):
        nonlocal nchunks, body, refs, size, fns
        text = ['#include "cpu32.h"\n'] + [f'void {fname(GUEST_WINDOW + r)}(Cpu *restrict c);\n' for r in sorted(refs)]
        write_if_changed(os.path.join(args.outdir, f'{args.name}_{nchunks:03d}.c'), ''.join(text) + '\n'.join(body) + '\n')
        nchunks += 1
        body, refs, size, fns = [], set(), 0, 0
        # each file as it's written (as tools/gen.py): the start screen's setup compiles the files these lines name - the
        # last ones too (runtime/gamebuild.c read_gen_log; with a line only every 5000 functions it left them out)
        print(f'{args.name}: progress {ci}/{len(order)} files {nchunks}', file=sys.stderr, flush=True)
    for idx, e in enumerate(order):
        seen, ext, tables, calls, crefs = found[e]
        labels, direct, setter, need, le, readers, live_out = res[e]
        lines, r = emit(m, e, seen, tables, entries, labels, direct, setter, need, le, flagret, live_in, live_out, noret)
        body += lines
        refs |= r
        size += sum(len(x) + 1 for x in lines)
        fns += 1
        if size >= args.chunk_bytes or fns >= args.chunk: flush(idx + 1)
    if body: flush(len(order))
    for fn in os.listdir(args.outdir):
        mm = re.fullmatch(re.escape(args.name) + r'_(\d{3})\.c', fn)
        if mm and int(mm.group(1)) >= nchunks: os.remove(os.path.join(args.outdir, fn))
    tab = ['#include "cpu32.h"\n'] + [f'void {fname(GUEST_WINDOW + a)}(Cpu *restrict c);\n' for a in order]
    tab.append(f'const uint64_t {args.name}_fn_addrs[] = {{\n' + ',\n'.join(f'GUEST_WINDOW + {a:#x}ull' for a in order) + '};\n')
    tab.append(f'const GuestFn {args.name}_fn_ptrs[] = {{\n' + ',\n'.join(fname(GUEST_WINDOW + a) for a in order) + '};\n')
    tab.append(f'const uint64_t {args.name}_fn_count = {len(order)};\n')
    tab.append(f'const unsigned char {args.name}_fn_resumable[{len(order)}];\n')
    write_if_changed(os.path.join(args.outdir, f'{args.name}_table.c'), ''.join(tab))
    print(f'{args.name}: wrote {nchunks} chunks, {time.time() - t0:.0f}s total', file=sys.stderr)


if __name__ == '__main__':
    main()
