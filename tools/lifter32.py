"""ARM (A32) -> C: one instruction at a time, for tools/gen32.py (Pikmin 3 Deluxe is a 32-bit game).

The C uses runtime/cpu32.h: r0-r12, sp, lr are the Cpu's registers, S(n) / D(n) / V(type, d) views of the VFP / NEON
register file, L8..L64 / W8..W64 the guest's memory (a 32-bit address in the guest window), fN fZ fC fV the flags, which
are locals of the function. A compare followed by its branch uses the compared values themselves (gen32.py decides).
"""


class Unsupported(Exception):
    pass


N, Z, C, V, P = 1, 2, 4, 8, 16  # (P: the VFP compare's own flags, FPSCR's)
NZCV = 15
COND_USES = [Z, Z, C, C, N, N, V, V, C | Z, C | Z, N | V, N | V, N | V | Z, N | V | Z, 0, 0]
COND_FLAGS = ['fZ', '!fZ', 'fC', '!fC', 'fN', '!fN', 'fV', '!fV', '(fC && !fZ)', '(!fC || fZ)', 'fN == fV', 'fN != fV',
              '(!fZ && fN == fV)', '(fZ || fN != fV)', '1', '1']
# a condition straight from the values compared (the flags themselves needn't exist then)
COND_SUB = ['fa == fb', 'fa != fb', 'fa >= fb', 'fa < fb', '(int32_t)(fa - fb) < 0', '(int32_t)(fa - fb) >= 0', None, None,
            'fa > fb', 'fa <= fb', '(int32_t)fa >= (int32_t)fb', '(int32_t)fa < (int32_t)fb', '(int32_t)fa > (int32_t)fb',
            '(int32_t)fa <= (int32_t)fb']
COND_RES = ['fr == 0', 'fr != 0', None, None, '(int32_t)fr < 0', '(int32_t)fr >= 0'] + [None] * 8
COND_FCMP = ['{x} == {y}', '{x} != {y}', '!({x} < {y})', '{x} < {y}', '{x} < {y}', '!({x} < {y})', '({x} != {x} || {y} != {y})',
             '({x} == {x} && {y} == {y})', '!({x} <= {y})', '{x} <= {y}', '{x} >= {y}', '!({x} >= {y})', '{x} > {y}',
             '!({x} > {y})']


def bits(w, lo, n):
    return (w >> lo) & ((1 << n) - 1)


def sx(v, n):
    return v - (1 << n) if v & (1 << (n - 1)) else v


def ror32(v, r):
    r &= 31
    return ((v >> r) | (v << (32 - r))) & 0xFFFFFFFF if r else v


def h(v):
    v &= 0xFFFFFFFF
    return str(v) if v < 10 else f'0x{v:x}u'


REG = [f'r{i}' for i in range(13)] + ['sp', 'lr', None]


class Ins:
    """kind: op, sel (vsel: code = (condition, C with {cond})), b, bl, blx (register), bx (a jump through a register or
    a pointer in memory), ret, jt (add pc, base, offset), trap.
    setter: None, or (type, A, B, rd, carry) - an instruction that sets flags, whose code gen32 writes (set_code).
    uses / writes: flags it reads besides its condition / sets in its own code. code: the C of kind op, or what comes
    before the jump of others. lit: (address, size) of a literal it loads."""
    __slots__ = ('kind', 'cond', 'code', 'setter', 'uses', 'target', 'reg', 'pcrel', 'lit', 'writes')

    def __init__(self, kind, cond=14, code='', setter=None, uses=0, target=None, reg=None, writes=0):
        self.kind, self.cond, self.code, self.setter, self.uses = kind, cond, code, setter, uses
        self.target, self.reg, self.writes = target, reg, writes
        self.pcrel, self.lit = False, None


def set_code(st, need):
    """The C of a flag setter: the values its conditions use (fa, fb, fr), its result, and the flags in `need`."""
    t, a, b, rd, carry = st
    out = []
    if t in ('sub', 'add'):
        op = '-' if t == 'sub' else '+'
        out.append(f'fa = {a}; fb = {b};')
        if t == 'add':
            out.append('fr = fa + fb;')
        if rd:
            out.append(f'{rd} = fa {op} fb;')
        r = f'(fa {op} fb)'
        if need & N: out.append(f'fN = {r} >> 31;')
        if need & Z: out.append('fZ = fa == fb;' if t == 'sub' else f'fZ = {r} == 0;')
        if need & C: out.append('fC = fa >= fb;' if t == 'sub' else f'fC = {r} < fa;')
        if need & V:
            out.append(f'fV = ((fa ^ fb) & (fa ^ {r})) >> 31;' if t == 'sub' else f'fV = ((fa ^ {r}) & (fb ^ {r})) >> 31;')
    elif t in ('adc', 'sbc'):  # (sbc: a + ~b + C)
        bb = b if t == 'adc' else f'~({b})'
        out.append(f'{{ uint32_t _a = {a}, _b = {bb}; uint64_t _t = (uint64_t)_a + _b + fC; fr = (uint32_t)_t;')
        if need & N: out.append('fN = fr >> 31;')
        if need & Z: out.append('fZ = fr == 0;')
        if need & C: out.append('fC = (uint32_t)(_t >> 32);')
        if need & V: out.append('fV = ((_a ^ fr) & (_b ^ fr)) >> 31;')
        if rd: out.append(f'{rd} = fr;')
        out.append('}')
    elif t == 'logic':
        if carry and need & C:  # (from the operands as they were: before the result's register is written)
            out.append(f'{{ uint32_t _c = {carry}; fr = {a}; fC = _c; }}')
        else:
            out.append(f'fr = {a};')
        if rd: out.append(f'{rd} = fr;')
        if need & N: out.append('fN = fr >> 31;')
        if need & Z: out.append('fZ = fr == 0;')
    elif t == 'long':  # (a 64-bit product: a is the code that leaves it in _t)
        out.append(f'{{ {a}')
        if need & N: out.append('fN = (uint32_t)(_t >> 63);')
        if need & Z: out.append('fZ = _t == 0;')
        out.append('}')
    elif t == 'fcmp':  # (rd: double)
        x, y = ('dx', 'dy') if rd else ('fx', 'fy')
        out.append(f'{x} = {a}; {y} = {b};')
        if need & P:
            out.append(f'c->fpscr = (c->fpscr & 0x0fffffffu) | ({x} == {y} ? 0x60000000u : {x} < {y} ? 0x80000000u : '
                       f'{x} > {y} ? 0x20000000u : 0x30000000u);')
    elif t == 'vmrs':  # (a: the compare it reads is the last one of this stretch of code)
        if a:
            x, y = ('dx', 'dy') if rd else ('fx', 'fy')
            if need & N: out.append(f'fN = {x} < {y};')
            if need & Z: out.append(f'fZ = {x} == {y};')
            if need & C: out.append(f'fC = !({x} < {y});')
            if need & V: out.append(f'fV = {x} != {x} || {y} != {y};')
        else:
            for m, n, s in ((N, 'fN', 31), (Z, 'fZ', 30), (C, 'fC', 29), (V, 'fV', 28)):
                if need & m: out.append(f'{n} = (c->fpscr >> {s}) & 1;')
    return ' '.join(out)


def cond_direct(st, cond):
    """The condition from the last setter's own values, or None."""
    if st is None:
        return None
    t = st[0]
    if t == 'sub': return COND_SUB[cond]
    if t in ('add', 'logic', 'adc', 'sbc'): return COND_RES[cond]
    if t == 'vmrs' and st[1]:
        x, y = ('dx', 'dy') if st[3] else ('fx', 'fy')
        return COND_FCMP[cond].format(x=x, y=y)
    return None


def setter_sets(st):
    t = st[0]
    if t in ('sub', 'add', 'adc', 'sbc', 'vmrs'): return NZCV
    if t == 'long': return N | Z
    if t == 'fcmp': return P
    return N | Z | (C if st[4] else 0)


class Lifter32:
    def __init__(self):
        self.memo = {}

    def lift(self, w, pc):
        """pc: the instruction's 32-bit guest address"""
        i = self.memo.get(w)
        if i is not None:
            return i
        self.pc = pc
        self.used_pc = False
        self.lit = None
        try:
            i = self.decode(w)
        except Unsupported as e:
            i = Ins('trap', 14, str(e))
        i.pcrel = self.used_pc
        i.lit = self.lit
        if not self.used_pc:
            self.memo[w] = i
        return i

    # ---------------------------------------------------------------- operands
    def R(self, n, extra=8):
        if n == 15:
            self.used_pc = True
            return h(self.pc + extra)
        return REG[n]

    def Rd(self, n):
        if n == 15:
            raise Unsupported('writes pc')
        return REG[n]

    def shift_imm(self, rm, typ, imm):
        """(value, carry or None) of a register shifted by a constant"""
        m = self.R(rm)
        if typ == 0:
            return (m, None) if imm == 0 else (f'({m} << {imm})', f'({m} >> {32 - imm}) & 1')
        if typ == 1:
            return ('0u', f'{m} >> 31') if imm == 0 else (f'({m} >> {imm})', f'({m} >> {imm - 1}) & 1')
        if typ == 2:
            n = imm or 32
            return f'(uint32_t)((int32_t){m} >> {min(n, 31)})', f'({m} >> {n - 1}) & 1'
        if imm == 0:
            self.op_uses |= C
            return f'(fC << 31 | {m} >> 1)', f'{m} & 1'
        return f'ROR32({m}, {imm})', f'({m} >> {imm - 1}) & 1'

    def op2(self, w, carry):
        """The shifter operand of a data-processing instruction: (value, carry expression or None)"""
        if bits(w, 25, 1):
            rot, v = bits(w, 8, 4) * 2, ror32(w & 0xFF, bits(w, 8, 4) * 2)
            return h(v), (str(v >> 31) if rot else None)
        rm, typ = w & 15, bits(w, 5, 2)
        if not bits(w, 4, 1):
            return self.shift_imm(rm, typ, bits(w, 7, 5))
        rs = bits(w, 8, 4)
        if 15 in (rm, rs):
            raise Unsupported('pc in a register shift')
        f = ['lsl', 'lsr', 'asr', 'ror'][typ]
        m, s = REG[rm], REG[rs]  # (the carry reads fC, needed only where the carry is: gen32.py analyze)
        return f'{f}_r({m}, {s})', f'{f}_c({m}, {s}, fC)'

    # ---------------------------------------------------------------- decode
    def decode(self, w):
        cond = w >> 28
        self.op_uses = 0
        if cond == 15:
            return self.uncond(w)
        op = bits(w, 25, 3)
        if op == 0:
            i = self.reg_space(w)
        elif op == 1:
            i = self.imm_space(w)
        elif op == 2 or (op == 3 and not bits(w, 4, 1)):
            i = self.ldst(w)
        elif op == 3:
            i = self.media(w)
        elif op == 4:
            i = self.ldm(w)
        elif op == 5:
            self.used_pc = True
            t = (self.pc + 8 + sx(w & 0xFFFFFF, 24) * 4) & 0xFFFFFFFF
            i = Ins('bl' if bits(w, 24, 1) else 'b', target=t)
        elif op == 6:
            i = self.vfp_mem(w)
        else:
            i = self.cop(w)
        i.cond = cond
        i.uses |= self.op_uses
        return i

    def op(self, code):
        return Ins('op', code=code)

    def data(self, w):
        opc, s, rn, rd = bits(w, 21, 4), bits(w, 20, 1), bits(w, 16, 4), bits(w, 12, 4)
        test = 8 <= opc <= 11
        rd_ = None
        if test:
            if rd:
                raise Unsupported('reserved')
            s = 1
        logical = opc in (0, 1, 8, 9, 12, 13, 14, 15)
        b, carry = self.op2(w, s and logical)
        if opc in (13, 15) and rn:
            raise Unsupported('reserved')
        if rd == 15 and not test:
            if s:
                raise Unsupported('exception return')
            if opc == 13 and not bits(w, 25, 1) and not bits(w, 4, 8):
                return Ins('ret') if w & 15 == 14 else Ins('bx', target=self.R(w & 15))
            if opc == 4 and not bits(w, 25, 1) and not bits(w, 4, 8) and 15 not in (rn, w & 15):
                return Ins('jt', reg=(rn, w & 15), target=f'{REG[rn]} + {b}')
            raise Unsupported('writes pc')
        if not test:
            rd_ = REG[rd]
        a = self.R(rn) if opc not in (13, 15) else None
        if logical:
            e = {0: f'{a} & {b}', 8: f'{a} & {b}', 1: f'{a} ^ {b}', 9: f'{a} ^ {b}', 12: f'{a} | {b}', 13: b,
                 14: f'{a} & ~{b}', 15: f'~{b}'}[opc]
            return Ins('op', setter=('logic', e, None, rd_, carry)) if s else self.op(f'{rd_} = {e};')
        if opc in (2, 10): k, x, y = 'sub', a, b
        elif opc == 3: k, x, y = 'sub', b, a
        elif opc in (4, 11): k, x, y = 'add', a, b
        elif opc == 5: k, x, y = 'adc', a, b
        elif opc == 6: k, x, y = 'sbc', a, b
        else: k, x, y = 'sbc', b, a
        if k in ('adc', 'sbc'):
            self.op_uses |= C
        if s:
            return Ins('op', setter=(k, x, y, rd_, None))
        if k == 'adc': return self.op(f'{rd_} = {x} + {y} + fC;')
        if k == 'sbc': return self.op(f'{rd_} = {x} - {y} - 1 + fC;')
        return self.op(f'{rd_} = {x} {"-" if k == "sub" else "+"} {y};')

    def imm_space(self, w):
        op, rd = bits(w, 20, 5), bits(w, 12, 4)
        imm16 = bits(w, 16, 4) << 12 | w & 0xFFF
        if op == 0x10: return self.op(f'{self.Rd(rd)} = {h(imm16)};')
        if op == 0x14: return self.op(f'{self.Rd(rd)} = ({self.Rd(rd)} & 0xffffu) | {h(imm16 << 16)};')
        if op == 0x12:
            if w & 0x0FFFFF00 == 0x0320F000: return self.op(';')  # nop, yield, wfe, wfi, sev: hints
            raise Unsupported('msr imm')
        if op == 0x16: raise Unsupported('msr imm')
        return self.data(w)

    def reg_space(self, w):
        op, b74 = bits(w, 20, 5), bits(w, 4, 4)
        if b74 == 9:
            return self.mul(w) if op < 16 else self.sync(w)
        if b74 in (0xB, 0xD, 0xF):
            return self.extra(w)
        if op & 0x19 == 0x10:
            return self.misc(w) if not bits(w, 7, 1) else self.halfmul(w)
        return self.data(w)

    def mul(self, w):
        op, s = bits(w, 21, 3), bits(w, 20, 1)
        rd, rn, rs, rm = bits(w, 16, 4), bits(w, 12, 4), bits(w, 8, 4), w & 15
        if 15 in (rd, rs, rm): raise Unsupported('mul pc')
        m, t = REG[rm], REG[rs]
        if op == 0: e = f'{m} * {t}'
        elif op == 1: e = f'{self.Rd(rn)} + {m} * {t}'
        elif op == 3: e = f'{self.Rd(rn)} - {m} * {t}'
        elif op == 2:
            hi, lo = REG[rd], self.Rd(rn)
            return self.op(f'{{ uint64_t _t = (uint64_t){m} * {t} + {lo} + {hi}; {lo} = (uint32_t)_t; {hi} = (uint32_t)(_t >> 32); }}')
        else:
            hi, lo = REG[rd], self.Rd(rn)
            p = f'(uint64_t){m} * {t}' if op < 6 else f'(uint64_t)((int64_t)(int32_t){m} * (int32_t){t})'
            if op & 1: p += f' + ((uint64_t){hi} << 32 | {lo})'
            code = f'uint64_t _t = {p}; {lo} = (uint32_t)_t; {hi} = (uint32_t)(_t >> 32);'
            return Ins('op', setter=('long', code, None, None, None)) if s else self.op(f'{{ {code} }}')
        return Ins('op', setter=('logic', e, None, REG[rd], None)) if s else self.op(f'{REG[rd]} = {e};')

    def halfmul(self, w):
        op, rd, rn, rs, rm = bits(w, 21, 2), bits(w, 16, 4), bits(w, 12, 4), bits(w, 8, 4), w & 15
        if 15 in (rd, rs, rm): raise Unsupported('mul pc')
        x, y = bits(w, 5, 1), bits(w, 6, 1)
        half = lambda r, t: f'((int32_t){REG[r]} >> 16)' if t else f'(int32_t)(int16_t){REG[r]}'
        if op == 0: return self.op(f'{REG[rd]} = (uint32_t)({half(rm, x)} * {half(rs, y)}) + {self.Rd(rn)};')
        if op == 1:
            e = f'(uint32_t)(((int64_t)(int32_t){REG[rm]} * {half(rs, y)}) >> 16)'
            return self.op(f'{REG[rd]} = {e}{"" if x else " + " + self.Rd(rn)};')
        if op == 2:
            hi, lo = REG[rd], self.Rd(rn)
            return self.op(f'{{ uint64_t _t = ((uint64_t){hi} << 32 | {lo}) + (uint64_t)(int64_t)({half(rm, x)} * {half(rs, y)}); '
                           f'{lo} = (uint32_t)_t; {hi} = (uint32_t)(_t >> 32); }}')
        return self.op(f'{REG[rd]} = (uint32_t)({half(rm, x)} * {half(rs, y)});')

    def misc(self, w):
        op, op2, rd, rm = bits(w, 21, 2), bits(w, 4, 3), bits(w, 12, 4), w & 15
        if op2 == 0:
            if op == 0 and w & 0xFFF == 0 and bits(w, 16, 4) == 15:
                self.op_uses |= NZCV
                return self.op(f'{self.Rd(rd)} = fN << 31 | fZ << 30 | fC << 29 | fV << 28 | 0x10u;')
            if op == 1 and rd == 15 and bits(w, 4, 8) == 0 and bits(w, 18, 2):
                r = self.Rd(rm)
                if not bits(w, 19, 1): return self.op(';')
                i = self.op(f'{{ uint32_t _v = {r}; fN = _v >> 31; fZ = (_v >> 30) & 1; fC = (_v >> 29) & 1; fV = (_v >> 28) & 1; }}')
                i.writes = NZCV
                return i
        if op2 == 4: return self.crc(w)
        if op2 == 1 and op == 1:
            if rm == 14: return Ins('ret')
            return Ins('bx', target=self.Rd(rm))
        if op2 == 1 and op == 3: return self.op(f'{self.Rd(rd)} = clz32({self.Rd(rm)});')
        if op2 == 3 and op == 1:
            return Ins('blx', target=self.Rd(rm))
        if op2 == 5:
            rn = bits(w, 16, 4)
            if 15 in (rd, rn, rm): raise Unsupported('qadd pc')
            f = ['qadd32', 'qsub32', 'qadd32', 'qsub32'][op]
            n = f'(int32_t){REG[rn]}'
            if op >= 2: n = f'qadd32({n}, {n})'
            return self.op(f'{REG[rd]} = (uint32_t){f}((int32_t){REG[rm]}, {n});')
        raise Unsupported('misc')

    def crc(self, w):
        sz, rn, rd, rm = bits(w, 21, 2), bits(w, 16, 4), bits(w, 12, 4), w & 15
        if sz == 3 or bits(w, 4, 4) != 4 or bits(w, 10, 2) or bits(w, 8, 1) or 15 in (rn, rd, rm): raise Unsupported('crc')
        return self.op(f'{REG[rd]} = {"CRC32C" if bits(w, 9, 1) else "CRC32"}({REG[rn]}, {REG[rm]}, {1 << sz});')

    def sync(self, w):
        op, rn, rd = bits(w, 20, 4), bits(w, 16, 4), bits(w, 12, 4)
        if rn == 15: raise Unsupported('sync pc')
        kind, load, sz = bits(w, 8, 2), op & 1, ['32', '64', '8', '16'][bits(op, 1, 2)]
        if not op & 8 or kind == 1: raise Unsupported('sync')
        a = REG[rn]
        pair = sz == '64'
        if load:  # (kind 0: lda, 2: ldaex, 3: ldrex)
            if rd == 15 or (pair and rd > 12) or (kind == 0 and pair): raise Unsupported('sync')
            e = f'lda{sz}(GP({a}))' if kind == 0 else f'ldx{sz}(c, GP({a}))'
            if pair: return self.op(f'{{ uint64_t _t = {e}; {REG[rd]} = (uint32_t)_t; {REG[rd + 1]} = (uint32_t)(_t >> 32); }}')
            return self.op(f'{REG[rd]} = (uint32_t){e};')
        rt = w & 15
        if rt == 15 or (pair and rt > 12): raise Unsupported('sync')
        v = f'((uint64_t){REG[rt + 1]} << 32 | {REG[rt]})' if pair else REG[rt]
        if kind == 0:
            if rd != 15 or pair: raise Unsupported('sync')
            return self.op(f'stl{sz}(GP({a}), {v});')
        if rd == 15: raise Unsupported('sync')
        return self.op(f'{REG[rd]} = stx{sz}(c, GP({a}), {v});')

    def address(self, w, off):
        """(code before: declares _a, or '', address expression) of an indexed access"""
        p, u, wb, rn = bits(w, 24, 1), bits(w, 23, 1), bits(w, 21, 1), bits(w, 16, 4)
        n = self.R(rn)
        e = n if off == '0' else f'{n} {"+" if u else "-"} {off}'
        if p and not wb: return '', e
        if rn == 15: raise Unsupported('writeback pc')
        if p: return f'_a = {e}; {n} = _a; ', '_a'
        return f'_a = {n}; {n} = {e}; ', '_a'  # (ldrt and friends, p = 0 with wb: the same in user mode)

    def ldst(self, w):
        load, byte, rn, rt = bits(w, 20, 1), bits(w, 22, 1), bits(w, 16, 4), bits(w, 12, 4)
        p, wb = bits(w, 24, 1), bits(w, 21, 1)
        if bits(w, 25, 1):
            if w & 15 == 15: raise Unsupported('index pc')
            off = self.shift_imm(w & 15, bits(w, 5, 2), bits(w, 7, 5))[0]
        else:
            off = str(w & 0xFFF)
            if rn == 15 and load and p and not wb:
                self.lit = ((self.pc + 8 + (w & 0xFFF if bits(w, 23, 1) else -(w & 0xFFF))) & 0xFFFFFFFF, 1 if byte else 4)
        if rt == 15:
            if not load or byte: raise Unsupported('str pc')
            if w & 0x0FFFFFFF == 0x049DF004:  # ldr pc, [sp], #4: pop {pc}
                return Ins('ret', code='sp += 4;')
            pre, a = self.address(w, off)
            return Ins('bx', code=f'uint32_t {pre}' if pre else '', target=f'L32({a})')
        val = None if load else self.R(rt)
        if (not p or wb) and rn == rt and load: raise Unsupported('writeback to the loaded register')
        pre, a = self.address(w, off)
        sz = 8 if byte else 32
        if not load and pre and rn == rt:  # (the value before the writeback)
            return self.op(f'{{ uint32_t _v = {val}, {pre}W{sz}({a}, _v); }}')
        e = f'{REG[rt]} = L{sz}({a});' if load else f'W{sz}({a}, {val});'
        return self.op(f'{{ uint32_t {pre}{e} }}' if pre else e)

    def extra(self, w):
        op2, load, rt = bits(w, 5, 2), bits(w, 20, 1), bits(w, 12, 4)
        rn, p, wb = bits(w, 16, 4), bits(w, 24, 1), bits(w, 21, 1)
        if bits(w, 22, 1): off = str(bits(w, 8, 4) << 4 | w & 15)
        else:
            if w & 15 == 15 or bits(w, 8, 4): raise Unsupported('index pc')
            off = REG[w & 15]
        if rt == 15: raise Unsupported('ldrh pc')
        dual = not load and op2 in (2, 3)
        if dual and (rt & 1 or rt == 14): raise Unsupported('ldrd odd')
        if rn == 15 and bits(w, 22, 1) and p and not wb and (load or op2 == 2):
            o = int(off)
            self.lit = ((self.pc + 8 + (o if bits(w, 23, 1) else -o)) & 0xFFFFFFFF, 8 if dual else 2)
        loading = load or (dual and op2 == 2)
        if (not p or wb) and loading and (rn == rt or (dual and rn == rt + 1)): raise Unsupported('writeback to the loaded register')
        pre, a = self.address(w, off)
        t = REG[rt]
        if dual:
            t2 = REG[rt + 1]
            if not pre: pre = f'_a = {a}; '
            if op2 == 2: return self.op(f'{{ uint32_t {pre}{t} = L32(_a); {t2} = L32(_a + 4); }}')
            if rn in (rt, rt + 1) and (not p or wb):
                return self.op(f'{{ uint32_t _v = {t}, _w = {t2}, {pre}W32(_a, _v); W32(_a + 4, _w); }}')
            return self.op(f'{{ uint32_t {pre}W32(_a, {t}); W32(_a + 4, {t2}); }}')
        if load:
            e = {1: f'{t} = L16({a});', 2: f'{t} = (uint32_t)(int32_t)(int8_t)L8({a});', 3: f'{t} = (uint32_t)(int32_t)(int16_t)L16({a});'}[op2]
        else:
            if pre and rn == rt: return self.op(f'{{ uint32_t _v = {t}, {pre}W16({a}, _v); }}')
            e = f'W16({a}, {t});'
        return self.op(f'{{ uint32_t {pre}{e} }}' if pre else e)

    def ldm(self, w):
        p, u, s, wb, load, rn, regs = (bits(w, 24, 1), bits(w, 23, 1), bits(w, 22, 1), bits(w, 21, 1), bits(w, 20, 1),
                                       bits(w, 16, 4), w & 0xFFFF)
        if s or rn == 15 or not regs: raise Unsupported('ldm')
        lst = [i for i in range(16) if regs >> i & 1]
        n = len(lst)
        b = REG[rn]
        off = (4 if p else 0) if u else (-4 * n if p else -4 * n + 4)
        new = f'_a {"+" if u else "-"} {4 * n}'
        at = lambda i: '_a' if off + 4 * i == 0 else f'_a {"+" if off + 4 * i > 0 else "-"} {abs(off + 4 * i)}'
        out = [f'{{ uint32_t _a = {b};']
        if load:
            if wb and rn in lst: raise Unsupported('ldm writeback')
            if wb: out.append(f'{b} = {new};')
            out += [f'{REG[r]} = L32({at(i)});' for i, r in enumerate(lst) if r != 15]
            out.append('}')
            if 15 in lst: return Ins('ret', code=' '.join(out))
            return self.op(' '.join(out))
        if 15 in lst: raise Unsupported('stm pc')
        if wb and rn in lst and lst[0] != rn: raise Unsupported('stm writeback')
        out += [f'W32({at(i)}, {REG[r] if r != rn else "_a"});' for i, r in enumerate(lst)]
        if wb: out.append(f'{b} = {new};')
        out.append('}')
        return self.op(' '.join(out))

    def media(self, w):
        op1, rd, op2, rn = bits(w, 20, 5), bits(w, 12, 4), bits(w, 5, 3), w & 15
        ra = bits(w, 16, 4)
        if op1 == 0x1F and op2 == 7: raise Unsupported('udf')
        if op1 >> 3 == 2:  # smuad ... smmul, sdiv, udiv: rd at 16, ra at 12, rm at 8
            d, a, m, o = ra, rd, bits(w, 8, 4), op1 & 7
            if 15 in (d, m, rn): raise Unsupported('media pc')
            x, y = REG[rn], REG[m]
            if o in (1, 3) and op2 == 0 and a == 15: return self.op(f'{REG[d]} = {"sdiv32" if o == 1 else "udiv32"}({x}, {y});')
            if o == 5 and op2 in (0, 1, 6, 7):
                pr = f'(uint64_t)((int64_t)(int32_t){x} * (int32_t){y})'
                if op2 >= 6: pr = f'((uint64_t){self.Rd(a)} << 32) - {pr}'
                elif a != 15: pr = f'((uint64_t){REG[a]} << 32) + {pr}'
                if op2 & 1: pr += ' + 0x80000000ull'
                return self.op(f'{REG[d]} = (uint32_t)(({pr}) >> 32);')
            if o in (0, 4) and op2 < 4:
                m2 = f'ROR32({y}, 16)' if op2 & 1 else y
                sg = '-' if op2 & 2 else '+'
                e = f'(int64_t)((int32_t)(int16_t){x} * (int32_t)(int16_t)({m2})) {sg} (int64_t)(((int32_t){x} >> 16) * ((int32_t)({m2}) >> 16))'
                if o == 0: return self.op(f'{REG[d]} = (uint32_t)({e}{"" if a == 15 else f" + (int32_t){REG[a]}"});')
                lo, hi = self.Rd(a), REG[d]
                return self.op(f'{{ uint64_t _t = ((uint64_t){hi} << 32 | {lo}) + (uint64_t)({e}); {lo} = (uint32_t)_t; {hi} = (uint32_t)(_t >> 32); }}')
            raise Unsupported('media mul')
        if op1 == 0x18 and op2 == 0:
            d, a, m = ra, rd, bits(w, 8, 4)
            if 15 in (d, m, rn): raise Unsupported('media pc')
            return self.op(f'{REG[d]} = usad8({REG[rn]}, {REG[m]}){"" if a == 15 else " + " + REG[a]};')
        if op1 >> 1 in (0xD, 0xF) and op2 & 3 == 2:  # sbfx / ubfx
            lsb, wd = bits(w, 7, 5), bits(w, 16, 5) + 1
            if lsb + wd > 32 or 15 in (rd, rn): raise Unsupported('bfx')
            if op1 & 4: return self.op(f'{REG[rd]} = ({REG[rn]} >> {lsb}) & {h((1 << wd) - 1)};')
            return self.op(f'{REG[rd]} = (uint32_t)((int32_t)({REG[rn]} << {32 - lsb - wd}) >> {32 - wd});')
        if op1 >> 1 == 0xE and op2 & 3 == 0:
            lsb, msb = bits(w, 7, 5), bits(w, 16, 5)
            if msb < lsb or rd == 15: raise Unsupported('bfi')
            mask = (1 << (msb - lsb + 1)) - 1
            if rn == 15: return self.op(f'{REG[rd]} &= {h(~(mask << lsb))};')
            return self.op(f'{REG[rd]} = ({REG[rd]} & {h(~(mask << lsb))}) | ({REG[rn]} & {h(mask)}) << {lsb};')
        if rd == 15 or rn == 15: raise Unsupported('media pc')
        d, m = REG[rd], REG[rn]
        if op1 == 8 and op2 & 1 == 0:  # pkhbt / pkhtb
            s, n = bits(w, 7, 5), self.Rd(ra)
            if op2 & 2: return self.op(f'{d} = ({n} & 0xffff0000u) | ((uint32_t)((int32_t){m} >> {min(s or 32, 31)}) & 0xffffu);')
            return self.op(f'{d} = ({n} & 0xffffu) | (({m} << {s}) & 0xffff0000u);')
        if op2 == 3 and op1 in (8, 10, 11, 12, 14, 15):  # sxtb ... uxtah
            rot = bits(w, 10, 2) * 8
            v = f'ROR32({m}, {rot})' if rot else m
            o = op1 & 3
            sg = 'uint' if op1 & 4 else 'int'
            if o == 0:
                f = 'uxtb16' if op1 & 4 else 'sxtb16'
                return self.op(f'{d} = {f}({v});' if ra == 15 else f'{d} = add16x2({REG[ra]}, {f}({v}));')
            e = f'(uint32_t)({sg}32_t)({sg}{8 if o == 2 else 16}_t)({v})'
            return self.op(f'{d} = {e};' if ra == 15 else f'{d} = {REG[ra]} + {e};')
        if ra == 15 and bits(w, 8, 4) == 15:
            if op1 == 11 and op2 == 1: return self.op(f'{d} = __builtin_bswap32({m});')
            if op1 == 11 and op2 == 5: return self.op(f'{d} = rev16_32({m});')
            if op1 == 15 and op2 == 1: return self.op(f'{d} = rbit32({m});')
            if op1 == 15 and op2 == 5: return self.op(f'{d} = (uint32_t)(int32_t)(int16_t)__builtin_bswap16((uint16_t){m});')
        if op1 & 0x1A == 0x0A and op2 & 1 == 0:  # ssat / usat
            s, u = bits(w, 7, 5), op1 & 4
            v = f'((int32_t){m} >> {min(s or 32, 31)})' if op2 & 2 else f'(int32_t)({m} << {s})' if s else f'(int32_t){m}'
            n = bits(w, 16, 5) + (0 if u else 1)
            lo, hi = (0, (1 << n) - 1) if u else (-(1 << (n - 1)), (1 << (n - 1)) - 1)
            return self.op(f'{d} = sat32({v}, {lo if lo > -(1 << 31) else "INT32_MIN"}, {hi});')
        if 1 <= op1 <= 7 and op1 != 4 and bits(w, 8, 4) == 15:  # parallel add / subtract
            n = self.Rd(ra)
            names = {0: 'add16', 1: 'asx', 2: 'sax', 3: 'sub16', 4: 'add8', 7: 'sub8'}
            kind = {1: 's', 2: 'q', 3: 'sh', 5: 'u', 6: 'uq', 7: 'uh'}[op1]
            if op2 not in names or kind in ('s', 'u'): raise Unsupported('parallel (GE flags)')
            return self.op(f'{d} = par_{kind}({n}, {m}, {op2});')
        raise Unsupported('media')

    # ---------------------------------------------------------------- VFP / coprocessor
    def vfp_mem(self, w):
        cp = bits(w, 8, 4)
        p, u, wb, load, rn = bits(w, 24, 1), bits(w, 23, 1), bits(w, 21, 1), bits(w, 20, 1), bits(w, 16, 4)
        two = not p and not u and not wb and bits(w, 22, 1)  # two core registers <-> a coprocessor
        if cp not in (10, 11):
            if cp == 15 and two and load and w & 15 == 14 and bits(w, 4, 4) in (0, 1):  # mrrc p15: CNTPCT / CNTVCT
                lo, hi = self.Rd(bits(w, 12, 4)), self.Rd(rn)
                return self.op(f'{{ uint64_t _t = rt_ticks(); {lo} = (uint32_t)_t; {hi} = (uint32_t)(_t >> 32); }}')
            raise Unsupported('coprocessor load')
        dbl = cp == 11
        vd = (bits(w, 22, 1) << 4 | bits(w, 12, 4)) if dbl else (bits(w, 12, 4) << 1 | bits(w, 22, 1))
        if not p and not u and not wb:  # two core registers <-> a double or two singles
            if not two or not bits(w, 4, 1) or bits(w, 6, 2): raise Unsupported('vmov2')
            t, t2 = self.Rd(bits(w, 12, 4)), self.Rd(rn)
            m = (bits(w, 5, 1) << 4 | w & 15) * 2 if dbl else ((w & 15) << 1 | bits(w, 5, 1))
            if m > 62 or (not dbl and m > 30): raise Unsupported('vmov2')
            if load: return self.op(f'{t} = SU({m}); {t2} = SU({m + 1});')
            return self.op(f'SU({m}) = {t}; SU({m + 1}) = {t2};')
        imm = (w & 0xFF) * 4
        base = self.R(rn)
        if p and not wb:
            if rn == 15 and load: self.lit = ((self.pc + 8 + (imm if u else -imm)) & 0xFFFFFFFF, 8 if dbl else 4)
            a = f'{base} {"+" if u else "-"} {imm}' if imm else base
            n, sz = ('DU', 64) if dbl else ('SU', 32)
            return self.op(f'{n}({vd}) = L{sz}({a});' if load else f'W{sz}({a}, {n}({vd}));')
        if rn == 15: raise Unsupported('vldm pc')
        cnt = (w & 0xFF) // 2 if dbl else w & 0xFF
        if not cnt or vd + cnt > 32 or (dbl and cnt > 16) or p == u: raise Unsupported('vldm')
        sz, n = (8, 'DU') if dbl else (4, 'SU')
        tot = (w & 0xFF) * 4
        out = [f'{{ uint32_t _a = {base}{"" if u else f" - {tot}"};']
        if wb: out.append(f'{base} = {"_a + " + str(tot) if u else "_a"};')
        for i in range(cnt):
            a = f'_a + {i * sz}' if i else '_a'
            out.append(f'{n}({vd + i}) = L{sz * 8}({a});' if load else f'W{sz * 8}({a}, {n}({vd + i}));')
        out.append('}')
        return self.op(' '.join(out))

    def cop(self, w):
        if bits(w, 24, 1):
            self.used_pc = True
            return self.op(f'SVC({h(w & 0xFFFFFF)}, {h(self.pc)});')
        cp = bits(w, 8, 4)
        if cp in (10, 11): return self.vfp_dp(w) if not bits(w, 4, 1) else self.vfp_xfer(w)
        if cp == 15 and bits(w, 4, 1):
            op1, load, crn, rt, op2, crm = bits(w, 21, 3), bits(w, 20, 1), bits(w, 16, 4), bits(w, 12, 4), bits(w, 5, 3), w & 15
            if load and op1 == 0 and crn == 13 and crm == 0 and op2 in (2, 3):
                return self.op(f'{self.Rd(rt)} = (uint32_t)c->{"tpidr" if op2 == 2 else "tpidrro"};')
            if not load and op1 == 0 and crn == 13 and crm == 0 and op2 == 2: return self.op(f'c->tpidr = {self.Rd(rt)};')
            if not load and crn == 7: return self.op('FENCE();')
            if load and op1 == 0 and crn == 14 and crm == 0 and op2 == 0: return self.op(f'{self.Rd(rt)} = 19200000u;')
        raise Unsupported('coprocessor')

    def vfp_xfer(self, w):
        op, load, rt, cp = bits(w, 21, 3), bits(w, 20, 1), bits(w, 12, 4), bits(w, 8, 1)
        if not cp:
            if op == 0:
                n = bits(w, 16, 4) << 1 | bits(w, 7, 1)
                return self.op(f'{self.Rd(rt)} = SU({n});' if load else f'SU({n}) = {self.Rd(rt)};')
            if op == 7:
                sysreg = bits(w, 16, 4)
                if load:
                    if sysreg == 1 and rt == 15:
                        return Ins('op', setter=('vmrs', None, None, None, None), uses=P)
                    if sysreg == 1:
                        return Ins('op', code=f'{self.Rd(rt)} = c->fpscr;', uses=P)
                    return self.op(f'{self.Rd(rt)} = {"0x41034070u" if sysreg == 0 else "0x12111111u" if sysreg == 6 else "0x10110222u"};')
                if sysreg == 1: return Ins('op', code=f'c->fpscr = {self.Rd(rt)};', writes=P)
                return self.op(';')
            raise Unsupported('vmov')
        d = bits(w, 7, 1) << 4 | bits(w, 16, 4)
        o = bits(w, 21, 2) << 2 | bits(w, 5, 2)
        if load:
            u = bits(w, 23, 1)
            if o & 8: t, i = ('uint8_t' if u else 'int8_t'), o & 7
            elif o & 1: t, i = ('uint16_t' if u else 'int16_t'), (o >> 1) & 3
            elif o & 2 or u: raise Unsupported('vmov lane')
            else: return self.op(f'{self.Rd(rt)} = SU({d * 2 + (o >> 2 & 1)});')
            return self.op(f'{self.Rd(rt)} = (uint32_t)(int32_t)VL({t}, {d}, {i});')
        if bits(w, 23, 1):  # vdup from a core register
            b, e, q = bits(w, 22, 1), bits(w, 5, 1), bits(w, 21, 1)
            if b and e or bits(w, 6, 1): raise Unsupported('vdup')
            self.even(q, d)
            es = 8 if b else 16 if e else 32
            T = self.vt('u', es, q)
            return self.op(f'V({T}, {d}) = ({T}){{}} + (uint{es}_t){self.Rd(rt)};')
        if o & 8: t, i = 'uint8_t', o & 7
        elif o & 1: t, i = 'uint16_t', (o >> 1) & 3
        elif o & 2: raise Unsupported('vmov lane')
        else: return self.op(f'SU({d * 2 + (o >> 2 & 1)}) = {self.Rd(rt)};')
        return self.op(f'VL({t}, {d}, {i}) = ({t}){self.Rd(rt)};')

    @staticmethod
    def vt(k, es, q):
        return f'{k}{es}x{(128 if q else 64) // es}'

    @staticmethod
    def vregs(w, dbl):
        if dbl: return (bits(w, 22, 1) << 4 | bits(w, 12, 4), bits(w, 7, 1) << 4 | bits(w, 16, 4), bits(w, 5, 1) << 4 | w & 15)
        return (bits(w, 12, 4) << 1 | bits(w, 22, 1), bits(w, 16, 4) << 1 | bits(w, 7, 1), (w & 15) << 1 | bits(w, 5, 1))

    def vfp_dp(self, w):
        dbl = bits(w, 8, 1)
        d, n, m = self.vregs(w, dbl)
        F, U, f, T = ('D', 'DU', 'd', 'double') if dbl else ('S', 'SU', 'f', 'float')
        sf = '' if dbl else 'f'
        D, A, B = f'{F}({d})', f'{F}({n})', f'{F}({m})'
        o1, o2, o3 = bits(w, 20, 4) & 11, bits(w, 16, 4), bits(w, 6, 2)
        sub = o3 & 1
        if o1 == 0: return self.op(f'{{ {T} _p = {A} * {B}; {D} = {D} {"-" if sub else "+"} _p; }}')
        if o1 == 1: return self.op(f'{{ {T} _p = {A} * {B}; {D} = -{D} {"-" if sub else "+"} _p; }}')
        if o1 == 2: return self.op(f'{D} = -({A} * {B});' if sub else f'{D} = {A} * {B};')
        if o1 == 3: return self.op(f'{D} = {A} {"-" if sub else "+"} {B};')
        if o1 == 8 and not sub: return self.op(f'{D} = {A} / {B};')
        if o1 == 9: return self.op(f'{D} = __builtin_fma{sf}({"-" if sub else ""}{A}, {B}, -{D});')
        if o1 == 10: return self.op(f'{D} = __builtin_fma{sf}({"-" if sub else ""}{A}, {B}, {D});')
        if o1 != 11: raise Unsupported('vfp')
        if not sub:  # vmov immediate
            if o3 or bits(w, 5, 1): raise Unsupported('vmov imm')
            i = o2 << 4 | w & 15
            if dbl:
                v = (i & 0x80) << 56 | (0x3FC0 if i & 0x40 else 0x4000) << 48 | (i & 0x3F) << 48
                return self.op(f'DU({d}) = 0x{v:x}ull;')
            v = (i & 0x80) << 24 | (0x3E000000 if i & 0x40 else 0x40000000) | (i & 0x3F) << 19
            return self.op(f'SU({d}) = 0x{v:x}u;')
        hi = o3 >> 1
        if o2 == 0:
            if hi: return self.op(f'{U}({d}) = {U}({m}) & {"0x7fffffffffffffffull" if dbl else "0x7fffffffu"};')
            return self.op(f'{U}({d}) = {U}({m});')
        if o2 == 1:
            if hi: return self.op(f'{D} = __builtin_sqrt{sf}({B});')
            return self.op(f'{U}({d}) = {U}({m}) ^ {"0x8000000000000000ull" if dbl else "0x80000000u"};')
        sd, _, sm = self.vregs(w, 0)
        dd, _, dm = self.vregs(w, 1)
        if o2 == 2: return self.op(f'{D} = half_to_float((uint16_t)(SU({sm}) >> {16 * hi}));')  # half <-> single, double
        if o2 == 3:
            src = f'(float)D({dm})' if dbl else f'S({sm})'
            return self.op(f'{{ uint32_t _h = float_to_half({src}); SU({sd}) = (SU({sd}) & {"0xffffu" if hi else "0xffff0000u"}) | _h << {16 * hi}; }}')
        if o2 in (4, 5):
            if o2 == 5 and w & 0x2F: raise Unsupported('vcmp')
            return Ins('op', setter=('fcmp', D, B if o2 == 4 else ('0.0' if dbl else '0.0f'), dbl or None, None))
        if o2 == 6: return self.op(f'{D} = {"__builtin_trunc" if hi else "__builtin_rint"}{sf}({B});')
        if o2 == 7:
            if not hi: return self.op(f'{D} = __builtin_rint{sf}({B});')
            return self.op(f'S({sd}) = (float)D({dm});' if dbl else f'D({dd}) = (double)S({sm});')
        if o2 == 8: return self.op(f'{D} = ({T}){"(int32_t)" if hi else ""}SU({sm});')
        if o2 in (12, 13):
            return self.op(f'SU({sd}) = (uint32_t){f}to{"s" if o2 == 13 else "u"}({B if hi else f"__builtin_rint{sf}({B})"});')
        if o2 in (10, 11, 14, 15):  # fixed point, in place
            size, un = 32 if hi else 16, o2 & 1
            fr = size - ((w & 15) << 1 | bits(w, 5, 1))
            if fr < 0: raise Unsupported('vcvt fixed')
            it, one = f'{"u" if un else ""}int{size}_t', f'{float(1 << fr)!r}{sf}'
            if o2 < 12: return self.op(f'{D} = ({T})({it}){U}({d}) / {one};')
            e = f'{f}to{"u" if un else "s"}{size}({D} * {one})'
            return self.op(f'{U}({d}) = ({"uint64_t)(" + ("uint32_t" if un else "int64_t") if dbl else "uint32_t"}){e};')
        raise Unsupported('vfp')

    # ---------------------------------------------------------------- the unconditional space
    def uncond(self, w):
        op = bits(w, 20, 8)
        if op & 0xE0 == 0x20: return self.neon_dp(w)
        if op & 0xF1 == 0x40: return self.neon_mem(w)
        if op == 0x57:
            o = bits(w, 4, 4)
            if o == 1: return self.op('c->excl_addr = ~0ull;')
            if o in (4, 5): return self.op('FENCE();')
            if o == 6: return self.op(';')
        elif op & 0xD3 == 0x51 and bits(w, 12, 4) == 15: return self.op(';')  # pld, pldw, pli
        if op & 0xF0 == 0xE0 and bits(w, 9, 3) == 5 and not bits(w, 4, 1): return self.vfp_uncond(w)
        raise Unsupported('unconditional')

    def vfp_uncond(self, w):
        dbl = bits(w, 8, 1)
        d, n, m = self.vregs(w, dbl)
        F, U, f = ('D', 'DU', '') if dbl else ('S', 'SU', 'f')
        if not bits(w, 23, 1):  # vsel
            if bits(w, 6, 1): raise Unsupported('vsel')
            return Ins('sel', code=([0, 6, 10, 12][bits(w, 20, 2)], f'{U}({d}) = %s ? {U}({n}) : {U}({m});'))
        o1, o2, o3 = bits(w, 20, 2), bits(w, 16, 4), bits(w, 6, 2)
        if o1 == 0: return self.op(f'{F}({d}) = {"minnm" if o3 & 1 else "maxnm"}{f}({F}({n}), {F}({m}));')
        if o1 != 3 or not o3 & 1 or o2 < 8: raise Unsupported('vfp uncond')
        e = f'rnd_{["round", "roundeven", "ceil", "floor"][o2 & 3]}{f}({F}({m}))'
        if o2 & 12 == 8 and o3 == 1: return self.op(f'{F}({d}) = {e};')
        if o2 & 12 == 12:
            return self.op(f'SU({self.vregs(w, 0)[0]}) = (uint32_t){"d" if dbl else "f"}to{"s" if o3 & 2 else "u"}({e});')
        raise Unsupported('vfp uncond')

    # ---------------------------------------------------------------- NEON
    def neon_dp(self, w):
        D, Vn, M = self.vregs(w, 1)
        if not bits(w, 23, 1): return self.neon_same(w, D, Vn, M)
        if bits(w, 4, 1):
            if bits(w, 19, 3) == 0 and not bits(w, 7, 1): return self.neon_imm(w, D)
            return self.neon_shift(w, D, M)
        q = bits(w, 6, 1)
        if bits(w, 20, 2) != 3: return self.neon_long(w, D, Vn, M) if not q else self.neon_scalar(w, D, Vn, M)
        if not bits(w, 24, 1):  # vext
            imm, nb = bits(w, 8, 4), 16 if q else 8
            self.even(q, D, Vn, M)
            if imm >= nb: raise Unsupported('vext')
            T = self.vt('u', 8, q)
            return self.op(f'V({T}, {D}) = SHUF(V({T}, {Vn}), V({T}, {M}), {", ".join(str(imm + i) for i in range(nb))});')
        if not bits(w, 11, 1): return self.neon_misc(w, D, M, q)
        if bits(w, 10, 2) == 2:  # vtbl / vtbx
            ln = bits(w, 8, 2) + 1
            if Vn + ln > 32: raise Unsupported('vtbl')
            return self.op(f'vtbl(c, {D}, {Vn}, {ln}, {M}, {q});')
        if bits(w, 7, 5) == 0x18:  # vdup scalar
            i4 = bits(w, 16, 4)
            es = 8 if i4 & 1 else 16 if i4 & 2 else 32 if i4 & 4 else 0
            if not es: raise Unsupported('vdup')
            self.even(q, D)
            T = self.vt('u', es, q)
            return self.op(f'{{ uint{es}_t _e = VL(uint{es}_t, {M}, {i4 >> {8: 1, 16: 2, 32: 3}[es]}); V({T}, {D}) = ({T}){{}} + _e; }}')
        raise Unsupported('neon')

    @staticmethod
    def even(q, *regs):
        if q and any(r & 1 for r in regs): raise Unsupported('odd q register')

    def lanes(self, T, n, d, e, a=None, b=None):
        """a loop over the lanes: e uses _a[i], _b[i], _d[i] (the old destination) and i"""
        pre = ''
        if a is not None: pre += f'{T} _a = V({T}, {a}); '
        if b is not None: pre += f'{T} _b = V({T}, {b}); '
        return self.op(f'{{ {pre}{T} _d = V({T}, {d}); for (int i = 0; i < {n}; i++) _d[i] = {e}; V({T}, {d}) = _d; }}')

    def neon_same(self, w, D, Vn, M):
        u, sz, opc, q, o1 = bits(w, 24, 1), bits(w, 20, 2), bits(w, 8, 4), bits(w, 6, 1), bits(w, 4, 1)
        es = 8 << sz
        if opc == 0xC and not o1: return self.sha3(D, Vn, M, u, sz, q)
        self.even(q, D, Vn, M)
        n = (128 if q else 64) // es
        k = 'u' if u else 's'
        T, TI = self.vt(k, es, q), self.vt('u', es, q)
        A, B, O = f'V({T}, {Vn})', f'V({T}, {M})', f'V({T}, {D})'
        ai, bi, oi = f'V({TI}, {Vn})', f'V({TI}, {M})', f'V({TI}, {D})'
        ct = f'{"u" if u else ""}int{es}_t'
        wt = f'{"u" if u else ""}int{es * 2}_t' if es < 64 else f'{"unsigned " if u else ""}__int128'
        key = opc << 1 | o1
        if key == 0x03:
            T64 = self.vt('u', 64, q)
            a, b, o = f'V({T64}, {Vn})', f'V({T64}, {M})', f'V({T64}, {D})'
            if u == 0 and sz == 2 and Vn == M: return self.op(f'{o} = {a};')
            e = [f'{a} & {b}', f'{a} & ~{b}', f'{a} | {b}', f'{a} | ~{b}', f'{a} ^ {b}', f'({a} & {o}) | ({b} & ~{o})',
                 f'({a} & {b}) | ({o} & ~{b})', f'({a} & ~{b}) | ({o} & {b})'][u << 2 | sz]
            return self.op(f'{o} = {e};')
        if key == 0x10: return self.op(f'{oi} = {ai} {"-" if u else "+"} {bi};')
        if es == 64 and key not in (1, 5, 8, 9, 10, 11) and opc < 0xC: raise Unsupported('neon 64')
        if key == 0x00: return self.lanes(T, n, D, f'({ct})((({wt})_a[i] + _b[i]) >> 1)', Vn, M)
        if key == 0x02: return self.lanes(T, n, D, f'({ct})((({wt})_a[i] + _b[i] + 1) >> 1)', Vn, M)
        if key == 0x04: return self.lanes(T, n, D, f'({ct})((({wt})_a[i] - _b[i]) >> 1)', Vn, M)
        if key in (0x01, 0x05): return self.lanes(T, n, D, f'q{"sub" if key == 5 else "add"}_{k}{es}(_a[i], _b[i])', Vn, M)
        if key == 0x06: return self.op(f'{oi} = ({TI})({A} > {B});')
        if key == 0x07: return self.op(f'{oi} = ({TI})({A} >= {B});')
        if 0x08 <= key <= 0x0B:  # shift by register: Vm shifted by Vn's signed byte
            f = ['shl', 'qshl', 'rshl', 'qrshl'][key - 8]
            return self.lanes(T, n, D, f'{f}_{k}{es}(_a[i], (int8_t)_b[i])', M, Vn)
        if key in (0x0C, 0x0D): return self.op(f'{O} = __builtin_elementwise_{"min" if o1 else "max"}({A}, {B});')
        if key in (0x0E, 0x0F):
            dd = '_a[i] > _b[i] ? _a[i] - _b[i] : _b[i] - _a[i]'
            return self.lanes(T, n, D, f'({ct})(_d[i] + ({dd}))' if o1 else f'({ct})({dd})', Vn, M)
        if key == 0x11:
            if u: return self.op(f'{oi} = ({TI})({ai} == {bi});')
            return self.op(f'{oi} = ({TI})(({ai} & {bi}) != 0);')
        if key == 0x12: return self.op(f'{oi} = {oi} {"-" if u else "+"} {ai} * {bi};')
        if key == 0x13:
            if not u: return self.op(f'{oi} = {ai} * {bi};')
            if es != 8: raise Unsupported('vmul.p')
            return self.lanes(TI, n, D, '(uint8_t)pmull8(_a[i], _b[i])', Vn, M)
        if key in (0x14, 0x15) and not q:  # vpmax / vpmin
            o, hf = '<' if o1 else '>', n // 2
            pick = lambda v: f'{v}[2 * i] {o} {v}[2 * i + 1] ? {v}[2 * i] : {v}[2 * i + 1]'
            return self.op(f'{{ {T} _a = {A}, _b = {B}, _d; for (int i = 0; i < {hf}; i++) _d[i] = {pick("_a")}, _d[i + {hf}] = {pick("_b")}; {O} = _d; }}')
        if key == 0x16 and es in (16, 32):
            return self.lanes(self.vt('s', es, q), n, D, f'q{"r" if u else ""}dmulh_s{es}(_a[i], _b[i])', Vn, M)
        if key == 0x17 and not u and not q:
            ev, od = ', '.join(str(2 * i) for i in range(n)), ', '.join(str(2 * i + 1) for i in range(n))
            return self.op(f'{{ {TI} _a = {ai}, _b = {bi}; {oi} = SHUF(_a, _b, {ev}) + SHUF(_a, _b, {od}); }}')
        if opc < 0xC or sz & 1: raise Unsupported('neon same')
        hi = sz >> 1
        F, FU, fn = self.vt('f', 32, q), self.vt('u', 32, q), 4 if q else 2
        a, b, o = f'V({F}, {Vn})', f'V({F}, {M})', f'V({F}, {D})'
        if key == 0x19 and not u: return self.op(f'{o} = __builtin_elementwise_fma({"-" if hi else ""}{a}, {b}, {o});')
        if key == 0x1A:
            if u and hi: return self.op(f'{o} = __builtin_elementwise_abs({a} - {b});')
            if u:
                if q: raise Unsupported('vpadd q')
                return self.op(f'{{ {F} _a = {a}, _b = {b}; {o} = SHUF(_a, _b, 0, 2) + SHUF(_a, _b, 1, 3); }}')
            return self.op(f'{o} = {a} {"-" if hi else "+"} {b};')
        if key == 0x1B:
            if u:
                if hi: raise Unsupported('neon same')
                return self.op(f'{o} = {a} * {b};')
            return self.op(f'{{ {F} _p = {a} * {b}; {o} = {o} {"-" if hi else "+"} _p; }}')
        if key == 0x1C:
            if not u and hi: raise Unsupported('neon same')
            return self.op(f'V({FU}, {D}) = ({FU})({a} {">" if hi else ">=" if u else "=="} {b});')
        if key == 0x1D and u:
            return self.op(f'V({FU}, {D}) = ({FU})(__builtin_elementwise_abs({a}) {">" if hi else ">="} __builtin_elementwise_abs({b}));')
        if key == 0x1E:
            f = 'fmin_n' if hi else 'fmax_n'
            if not u: return self.lanes(F, fn, D, f'{f}(_a[i], _b[i])', Vn, M)
            if q: raise Unsupported('vpmax q')
            return self.op(f'{{ {F} _a = {a}, _b = {b}, _d; _d[0] = {f}(_a[0], _a[1]); _d[1] = {f}(_b[0], _b[1]); {o} = _d; }}')
        if key == 0x1F:
            if u: return self.lanes(F, fn, D, f'{"min" if hi else "max"}nmf(_a[i], _b[i])', Vn, M)
            return self.lanes(F, fn, D, f'{"rsqrts_n" if hi else "recps_n"}(_a[i], _b[i])', Vn, M)
        raise Unsupported('neon same')

    def sha3(self, D, Vn, M, u, sz, q):
        f = {(0, 0): 'sha1c', (0, 1): 'sha1p', (0, 2): 'sha1m', (0, 3): 'sha1su0', (1, 0): 'sha256h', (1, 1): 'sha256h2', (1, 2): 'sha256su1'}.get((u, sz))
        if not f or not q or (D | Vn | M) & 1: raise Unsupported('sha')
        return self.op(f'a32_{f}(c, {D // 2}, {Vn // 2}, {M // 2});')

    def neon_imm(self, w, D):
        q, cm, op = bits(w, 6, 1), bits(w, 8, 4), bits(w, 5, 1)
        i = bits(w, 24, 1) << 7 | bits(w, 16, 3) << 4 | w & 15
        self.even(q, D)
        k = cm >> 1
        if k < 4: v = (i << (8 * k)) * 0x100000001
        elif k < 6: v = (i << (8 * (k - 4))) * 0x0001000100010001
        elif k == 6: v = ((i << 16 | 0xFFFF) if cm & 1 else (i << 8 | 0xFF)) * 0x100000001
        elif not cm & 1:
            v = i * 0x0101010101010101 if not op else sum(0xFF << (8 * b) for b in range(8) if i >> b & 1)
        else:
            if op: raise Unsupported('vmov imm')
            v = ((i & 0x80) << 24 | (0x3E000000 if i & 0x40 else 0x40000000) | (i & 0x3F) << 19) * 0x100000001
        T = self.vt('u', 64, q)
        o = f'V({T}, {D})'
        if cm < 12 and cm & 1:  # vorr / vbic immediate
            return self.op(f'{o} = {o} {"& ~" if op else "| "}(({T}){{}} + 0x{v:x}ull);')
        if op and cm != 14: v = ~v & 0xFFFFFFFFFFFFFFFF
        return self.op(f'{o} = ({T}){{}} + 0x{v:x}ull;')

    def neon_shift(self, w, D, M):
        u, opc, q, i6, L = bits(w, 24, 1), bits(w, 8, 4), bits(w, 6, 1), bits(w, 16, 6), bits(w, 7, 1)
        if L: es, right, left = 64, 64 - i6, i6
        else:
            es = 32 if i6 & 32 else 16 if i6 & 16 else 8
            right, left = 2 * es - i6, i6 - es
        k = 'u' if u else 's'
        if opc < 8:
            self.even(q, D, M)
            T, TU = self.vt(k, es, q), self.vt('u', es, q)
            n = (128 if q else 64) // es
            a, o = f'V({T}, {M})', f'V({T}, {D})'
            if opc in (0, 1):
                e = f'{a} >> {right}' if right < es else (f'({T}){{}}' if u else f'{a} >> {es - 1}')
                return self.op(f'{o} = {o} + ({e});' if opc else f'{o} = {e};')
            if opc in (2, 3): return self.lanes(T, n, D, f'{"_d[i] + " if opc & 1 else ""}rshl_{k}{es}(_a[i], -{right})', M)
            a, o = f'V({TU}, {M})', f'V({TU}, {D})'
            if opc == 4 and u:
                if right == es: return self.op(';')
                return self.op(f'{o} = ({o} & ~(({TU}){{}} + (uint{es}_t)((uint{es}_t)~(uint{es}_t)0 >> {right}))) | ({a} >> {right});')
            if opc == 5:
                if u: return self.op(f'{o} = ({o} & (({TU}){{}} + (uint{es}_t)(((uint{es}_t)1 << {left}) - 1))) | ({a} << {left});')
                return self.op(f'{o} = {a} << {left};')
            if opc == 7: return self.lanes(T, n, D, f'qshl_{k}{es}(_a[i], {left})', M)
            if opc == 6 and u: return self.lanes(self.vt('s', es, q), n, D, f'qshlu_s{es}(_a[i], {left})', M)
            raise Unsupported('neon shift')
        if opc in (8, 9):  # narrowing
            if L or M & 1: raise Unsupported('neon narrow')
            r, n = q, 64 // es
            sk = k if opc == 9 else ('s' if u else 'u')
            S, T = self.vt(sk, es * 2, 1), self.vt('u', es, 0)
            if opc == 8 and not u and not r:
                return self.op(f'V({T}, {D}) = CVT(V({S}, {M}) >> {right}, {T});')
            e = f'{"r" if r else ""}shl_{sk}{es * 2}(_a[i], -{right})'
            if opc == 9: e = f'narrow_{k}{es}({e})'
            elif u: e = f'narrow_su{es}({e})'
            return self.op(f'{{ {S} _a = V({S}, {M}); {T} _d; for (int i = 0; i < {n}; i++) _d[i] = (uint{es}_t){e}; V({T}, {D}) = _d; }}')
        if opc == 10 and not q:  # vshll / vmovl
            if L or D & 1: raise Unsupported('vshll')
            S, T = self.vt(k, es, 0), self.vt(k, es * 2, 1)
            return self.op(f'V({T}, {D}) = CVT(V({S}, {M}), {T}){f" << {left}" if left else ""};')
        if opc in (14, 15) and not L and i6 & 32:  # fixed point
            self.even(q, D, M)
            fb = 64 - i6
            F, I = self.vt('f', 32, q), self.vt(k, 32, q)
            if opc == 14: return self.op(f'V({F}, {D}) = CVT(V({I}, {M}), {F}) * {2.0 ** -fb!r}f;')
            return self.op(f'{{ {F} _a = V({F}, {M}); {I} _d; for (int i = 0; i < {4 if q else 2}; i++) _d[i] = fto{k}(_a[i] * {float(1 << fb)!r}f); V({I}, {D}) = _d; }}')
        raise Unsupported('neon shift')

    def neon_long(self, w, D, Vn, M):
        u, sz, opc = bits(w, 24, 1), bits(w, 20, 2), bits(w, 8, 4)
        es = 8 << sz
        k = 'u' if u else 's'
        S, T, TU = self.vt(k, es, 0), self.vt(k, es * 2, 1), self.vt('u', es * 2, 1)
        wide = lambda r: f'CVT(V({S}, {r}), {T})'
        if opc in (4, 6):  # vaddhn / vsubhn
            if (Vn | M) & 1: raise Unsupported('odd q register')
            N_ = self.vt('u', es, 0)
            rnd = f' + (({TU}){{}} + {1 << (es - 1)})' if u else ''
            return self.op(f'V({N_}, {D}) = CVT((V({TU}, {Vn}) {"+" if opc == 4 else "-"} V({TU}, {M}){rnd}) >> {es}, {N_});')
        if D & 1: raise Unsupported('odd q register')
        if opc in (0, 2): return self.op(f'V({T}, {D}) = {wide(Vn)} {"-" if opc & 2 else "+"} {wide(M)};')
        if opc in (1, 3):
            if Vn & 1: raise Unsupported('odd q register')
            return self.op(f'V({T}, {D}) = V({T}, {Vn}) {"-" if opc & 2 else "+"} {wide(M)};')
        if opc in (5, 7):
            e = '__builtin_elementwise_max(_a, _b) - __builtin_elementwise_min(_a, _b)'
            return self.op(f'{{ {T} _a = {wide(Vn)}, _b = {wide(M)}; V({TU}, {D}) = {f"V({TU}, {D}) + " if opc == 5 else ""}({TU})({e}); }}')
        if opc in (8, 10): return self.op(f'V({TU}, {D}) = V({TU}, {D}) {"-" if opc & 2 else "+"} ({TU})({wide(Vn)} * {wide(M)});')
        if opc == 12: return self.op(f'V({T}, {D}) = {wide(Vn)} * {wide(M)};')
        if opc == 14 and es == 8: return self.lanes_w(D, Vn, M, 'u', 8, 'pmull8(_a[i], _b[i])')
        if opc in (9, 11, 13) and not u and es in (16, 32): return self.lanes_w(D, Vn, M, 's', es, self.qdml(opc, es, 13))
        raise Unsupported('neon long')

    @staticmethod
    def qdml(opc, es, plain):
        e = f'qdmull_s{es}(_a[i], _b[i])'
        return e if opc == plain else f'q{"sub" if opc in (7, 11) and plain - opc in (2, 4) else "add"}_s{es * 2}(_d[i], {e})'

    def lanes_w(self, D, Vn, M, k, es, e, scalar=None):
        S, T = self.vt(k, es, 0), self.vt(k, es * 2, 1)
        b = f'{S} _b = V({S}, {M});' if scalar is None else f'{S} _b = ({S}){{}} + {scalar};'
        return self.op(f'{{ {S} _a = V({S}, {Vn}); {b} {T} _d = V({T}, {D}); for (int i = 0; i < {64 // es}; i++) _d[i] = {e}; V({T}, {D}) = _d; }}')

    def neon_scalar(self, w, D, Vn, M):
        u, sz, opc = bits(w, 24, 1), bits(w, 20, 2), bits(w, 8, 4)
        if sz == 0: raise Unsupported('neon scalar')
        es = 8 << sz
        m, ix = (w & 7, bits(w, 5, 1) << 1 | bits(w, 3, 1)) if es == 16 else (w & 15, bits(w, 5, 1))
        if opc in (0, 1, 4, 5, 8, 9, 12, 13):
            q = u
            self.even(q, D, Vn)
            if opc in (1, 5, 9):
                if es != 32: raise Unsupported('f16')
                F = self.vt('f', 32, q)
                pre = f'{{ float _e = VL(float, {m}, {ix}); '
                if opc == 9: return self.op(f'{pre}V({F}, {D}) = V({F}, {Vn}) * _e; }}')
                return self.op(f'{pre}{F} _p = V({F}, {Vn}) * _e; V({F}, {D}) = V({F}, {D}) {"-" if opc == 5 else "+"} _p; }}')
            T = self.vt('u', es, q)
            pre = f'{{ uint{es}_t _e = VL(uint{es}_t, {m}, {ix}); '
            if opc == 8: return self.op(f'{pre}V({T}, {D}) = V({T}, {Vn}) * _e; }}')
            if opc in (0, 4): return self.op(f'{pre}V({T}, {D}) = V({T}, {D}) {"-" if opc else "+"} V({T}, {Vn}) * _e; }}')
            T = self.vt('s', es, q)
            return self.op(f'{{ int{es}_t _e = VL(int{es}_t, {m}, {ix}); {T} _a = V({T}, {Vn}), _d; for (int i = 0; i < {(128 if q else 64) // es}; i++) '
                           f'_d[i] = q{"r" if opc == 13 else ""}dmulh_s{es}(_a[i], _e); V({T}, {D}) = _d; }}')
        if D & 1: raise Unsupported('odd q register')
        k = 'u' if u else 's'
        S, T, TU = self.vt(k, es, 0), self.vt(k, es * 2, 1), self.vt('u', es * 2, 1)
        sc = f'VL({"u" if u else ""}int{es}_t, {m}, {ix})'
        p = f'CVT(V({S}, {Vn}), {T}) * CVT(({S}){{}} + {sc}, {T})'
        if opc == 10: return self.op(f'V({T}, {D}) = {p};')
        if opc in (2, 6): return self.op(f'V({TU}, {D}) = V({TU}, {D}) {"-" if opc == 6 else "+"} ({TU})({p});')
        if opc in (3, 7, 11) and not u: return self.lanes_w(D, Vn, M, 's', es, self.qdml(opc, es, 11), sc)
        raise Unsupported('neon scalar')

    def neon_misc(self, w, D, M, q):
        sz, A, op = bits(w, 18, 2), bits(w, 16, 2), bits(w, 7, 4)
        es = 8 << sz
        T = self.vt('u', es, q)
        n = (128 if q else 64) // es
        if A == 0:
            if op in (6, 7) and sz == 0:
                if (D | M) & 1: raise Unsupported('aes')
                return self.op(f'a32_{"aesmc" if op == 7 else "aes"}(c, {D // 2}, {M // 2}, {q});')
            self.even(q, D, M)
            if op < 3:
                cont = 64 >> op
                if es >= cont: raise Unsupported('vrev')
                g = cont // es
                return self.op(f'V({T}, {D}) = SHUF(V({T}, {M}), V({T}, {M}), {", ".join(str(i // g * g + g - 1 - i % g) for i in range(n))});')
            if op in (4, 5, 12, 13) and es < 64:  # vpaddl / vpadal
                k = 'u' if op & 1 else 's'
                S, W, wt = self.vt(k, es, q), self.vt(k, es * 2, q), f'{"u" if op & 1 else ""}int{es * 2}_t'
                return self.op(f'{{ {S} _a = V({S}, {M}); {W} _d = V({W}, {D}); for (int i = 0; i < {n // 2}; i++) _d[i] {"+=" if op & 8 else "="} ({wt})_a[2 * i] + _a[2 * i + 1]; V({W}, {D}) = _d; }}')
            if op == 8 and es < 64: return self.lanes(T, n, D, f'(uint{es}_t)(cls32((uint32_t)(int32_t)(int{es}_t)_a[i]) - {32 - es})', M)
            if op == 9 and es < 64: return self.lanes(T, n, D, f'(uint{es}_t)(clz32(_a[i]) - {32 - es})', M)
            if op == 10 and es == 8: return self.lanes(T, n, D, '(uint8_t)__builtin_popcount(_a[i])', M)
            if op == 11 and es == 8:
                T = self.vt('u', 64, q)
                return self.op(f'V({T}, {D}) = ~V({T}, {M});')
            if op in (14, 15) and es < 64:
                T = self.vt('s', es, q)
                return self.lanes(T, n, D, f'_a[i] == INT{es}_MIN ? INT{es}_MAX : {"-_a[i]" if op == 15 else "_a[i] < 0 ? -_a[i] : _a[i]"}', M)
            raise Unsupported('neon misc 0')
        if A == 1:
            if op == 5 and q and es == 32:
                if (D | M) & 1: raise Unsupported('sha1h')
                return self.op(f'{{ uint32_t _v = ROR32(SU({M * 2}), 2); V(u32x4, {D}) = (u32x4){{_v}}; }}')
            self.even(q, D, M)
            flt, o = op >> 3, op & 7
            if es == 64 or (flt and es != 32): raise Unsupported('neon misc 1')
            S = self.vt('f' if flt else 's', es, q)
            a = f'V({S}, {M})'
            if o < 5: return self.op(f'V({T}, {D}) = ({T})({a} {[">", ">=", "==", "<=", "<"][o]} 0);')
            if o == 6: return self.op(f'V({S}, {D}) = __builtin_elementwise_abs({a});')
            if o == 7: return self.op(f'V({T}, {D}) = V({T}, {M}) ^ 0x80000000u;' if flt else f'V({T}, {D}) = -V({T}, {M});')
            raise Unsupported('neon misc 1')
        if A == 2:
            if op == 0 and sz == 0:
                self.even(q, D, M)
                T = self.vt('u', 64, q)
                return self.op(f'{{ {T} _a = V({T}, {D}); V({T}, {D}) = V({T}, {M}); V({T}, {M}) = _a; }}')
            if op in (1, 2, 3):
                self.even(q, D, M)
                if es == 64 or (op > 1 and es == 32 and not q) or D == M: raise Unsupported('vtrn')
                if op == 1: x, y = [i if not i & 1 else n + i - 1 for i in range(n)], [i + 1 if not i & 1 else n + i for i in range(n)]
                elif op == 2: x, y = [2 * i for i in range(n)], [2 * i + 1 for i in range(n)]
                else:
                    z = [j for i in range(n) for j in (i, n + i)]
                    x, y = z[:n], z[n:]
                return self.op(f'{{ {T} _a = V({T}, {D}), _b = V({T}, {M}); V({T}, {D}) = SHUF(_a, _b, {", ".join(map(str, x))}); '
                               f'V({T}, {M}) = SHUF(_a, _b, {", ".join(map(str, y))}); }}')
            if op in (4, 5) and es < 64:
                if M & 1: raise Unsupported('vmovn')
                N_ = self.vt('u', es, 0)
                if op == 4 and not q: return self.op(f'V({N_}, {D}) = CVT(V({self.vt("u", es * 2, 1)}, {M}), {N_});')
                k = 'su' if op == 4 else 'u' if q else 's'
                S = self.vt('u' if k == 'u' else 's', es * 2, 1)
                return self.op(f'{{ {S} _a = V({S}, {M}); {N_} _d; for (int i = 0; i < {64 // es}; i++) _d[i] = (uint{es}_t)narrow_{k}{es}(_a[i]); V({N_}, {D}) = _d; }}')
            if op == 6 and not q and es < 64:
                if D & 1: raise Unsupported('vshll')
                W = self.vt('u', es * 2, 1)
                return self.op(f'V({W}, {D}) = CVT(V({self.vt("u", es, 0)}, {M}), {W}) << {es};')
            if op == 7 and es == 32:
                if (D | M) & 1: raise Unsupported('sha')
                return self.op(f'a32_{"sha256su0" if q else "sha1su1"}(c, {D // 2}, {M // 2});')
            if op in (8, 9, 10, 11, 13, 15) and es == 32:
                self.even(q, D, M)
                f = {8: 'roundeven', 9: 'roundeven', 10: 'round', 11: 'trunc', 13: 'floor', 15: 'ceil'}[op]
                return self.lanes(self.vt('f', 32, q), 4 if q else 2, D, f'rnd_{f}f(_a[i])', M)
            if op == 12 and es == 16 and not q:
                if M & 1: raise Unsupported('vcvt')
                return self.op(f'{{ f32x4 _a = V(f32x4, {M}); u16x4 _d; for (int i = 0; i < 4; i++) _d[i] = (uint16_t)float_to_half(_a[i]); V(u16x4, {D}) = _d; }}')
            if op == 14 and es == 16 and not q:
                if D & 1: raise Unsupported('vcvt')
                return self.op(f'{{ u16x4 _a = V(u16x4, {M}); f32x4 _d; for (int i = 0; i < 4; i++) _d[i] = half_to_float(_a[i]); V(f32x4, {D}) = _d; }}')
            raise Unsupported('neon misc 2')
        self.even(q, D, M)
        if es != 32: raise Unsupported('neon misc 3')
        F, I, U = self.vt('f', 32, q), self.vt('s', 32, q), self.vt('u', 32, q)
        n = 4 if q else 2
        if op < 8 or op > 13:
            e = '_a[i]' if op > 13 else f'rnd_{["round", "roundeven", "ceil", "floor"][op >> 1]}f(_a[i])'
            T = U if op & 1 else I
            return self.op(f'{{ {F} _a = V({F}, {M}); {T} _d; for (int i = 0; i < {n}; i++) _d[i] = fto{"u" if op & 1 else "s"}({e}); V({T}, {D}) = _d; }}')
        if op == 8: return self.lanes(U, n, D, 'recpe_u32(_a[i])', M)
        if op == 9: return self.lanes(U, n, D, 'rsqrte_u32(_a[i])', M)
        if op == 10: return self.lanes(F, n, D, 'recpe_s(c, _a[i])', M)
        if op == 11: return self.lanes(F, n, D, 'rsqrte_s(c, _a[i])', M)
        return self.op(f'V({F}, {D}) = CVT(V({U if op & 1 else I}, {M}), {F});')

    def neon_mem(self, w):
        load, rn, D, rm = bits(w, 21, 1), bits(w, 16, 4), bits(w, 22, 1) << 4 | bits(w, 12, 4), w & 15
        if rn == 15: raise Unsupported('vld pc')
        b = REG[rn]
        out = [f'{{ uint32_t _a = {b};']
        if not bits(w, 23, 1):  # whole registers
            typ, es = bits(w, 8, 4), 8 << bits(w, 6, 2)
            t = {7: (1, 1, 1), 10: (1, 2, 1), 6: (1, 3, 1), 2: (1, 4, 1), 8: (2, 2, 1), 9: (2, 2, 2), 3: (2, 4, 2),
                 4: (3, 3, 1), 5: (3, 3, 2), 0: (4, 4, 1), 1: (4, 4, 2)}.get(typ)
            if not t: raise Unsupported('vld')
            n, cnt, step = t
            if D + (cnt - 1) * (1 if typ == 3 else step) > 31: raise Unsupported('vld')
            total = cnt * 8
            if n == 1:  # (two registers that are one Q register: one 16-byte access)
                i = 0
                while i < cnt:
                    at = f'_a + {i * 8}' if i else '_a'
                    if (D + i) % 2 == 0 and i + 1 < cnt:
                        out.append(f'V(u64x2, {D + i}) = L128({at});' if load else f'W128({at}, V(u64x2, {D + i}));')
                        i += 2
                    else:
                        out.append(f'DU({D + i}) = L64({at});' if load else f'W64({at}, DU({D + i}));')
                        i += 1
            else:
                if es == 64: raise Unsupported('vld')
                out.append(f'{"vldn" if load else "vstn"}(c, GP(_a), {D}, {n}, {step}, {2 if typ == 3 else 1}, {es // 8});')
        else:
            sz, n = bits(w, 10, 2), bits(w, 8, 2) + 1
            if sz == 3:  # one element to all lanes
                if not load: raise Unsupported('vst')
                s, T = bits(w, 6, 2), bits(w, 5, 1)
                es = 4 if s == 3 else 1 << s
                regs = [[D, D + 1]] if n == 1 and T else [[D + i * (T + 1)] for i in range(n)]
                if any(r > 31 for x in regs for r in x): raise Unsupported('vld')
                total = n * es
                VT = self.vt('u', es * 8, 0)
                for i, rs in enumerate(regs):
                    out.append(f'{{ uint{es * 8}_t _e = L{es * 8}(_a{f" + {i * es}" if i else ""});')
                    out += [f'V({VT}, {r}) = ({VT}){{}} + _e;' for r in rs]
                    out.append('}')
            else:
                ia = bits(w, 4, 4)
                ix = ia >> (sz + 1)
                step = 1 if n == 1 or sz == 0 else (ia >> sz & 1) + 1
                es = 1 << sz
                total = n * es
                if D + (n - 1) * step > 31: raise Unsupported('vld')
                for i in range(n):
                    e, at = f'VL(uint{es * 8}_t, {D + i * step}, {ix})', f'_a + {i * es}' if i else '_a'
                    out.append(f'{e} = L{es * 8}({at});' if load else f'W{es * 8}({at}, {e});')
        if rm != 15: out.append(f'{b} = _a + {total if rm == 13 else REG[rm]};')
        out.append('}')
        return self.op(' '.join(out))
