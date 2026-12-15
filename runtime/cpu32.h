// What the C made from 32-bit ARM code uses (tools/lifter32.py, tools/gen32.py: Pikmin 3 Deluxe), on top of cpu.h.
// A 32-bit game's addresses are offsets into the guest window (its lower half is 32 zero bits): window + address is the
// host's pointer, and the lower 32 bits of such a pointer are the address again.
// FP: IEEE single / double with the host's denormals and NaNs; NEON's flush-to-zero and default NaN aren't modeled.
#pragma once
#include "cpu.h"
#include "simd.h"
#pragma STDC FP_CONTRACT OFF  // (a multiply and an add stay two roundings, as VMLA is)

#ifndef GUEST_WINDOW
#define GUEST_WINDOW 0x7000000000ull
#endif
#define GP(a) (GUEST_WINDOW + (uint32_t)(a))
#define L8(a) LD8(GP(a))
#define L16(a) LD16(GP(a))
#define L32(a) LD32(GP(a))
#define L64(a) LD64(GP(a))
// (loads in a short loop that neither stores nor calls - a spin wait for another thread's write: the compiler would
// read the memory once, before the loop, and the loop would never end; ARM reads it each time round)
#define LV8(a) (*(volatile const uint8_t *)(uintptr_t)GP(a))
#define LV16(a) (*(volatile const u16u *)(uintptr_t)GP(a))
#define LV32(a) (*(volatile const u32u *)(uintptr_t)GP(a))
#define LV64(a) (*(volatile const u64u *)(uintptr_t)GP(a))
#define W8(a, v) ST8(GP(a), v)
#define W16(a, v) ST16(GP(a), v)
#define W32(a, v) ST32(GP(a), v)
#define W64(a, v) ST64(GP(a), v)

// ---- calls through a pointer: fn32 has the function at each code address / 4 (runtime/dispatch.c), NULL where none starts
#define CODE32_END 0x03000000u
void rt_call32_slow(Cpu *c, uint32_t t);  // the runtime's own functions, and what isn't known (a crash report)
#define CALL32(t) do { uint32_t t_ = (t); GuestFn f_ = t_ < CODE32_END ? ((const GuestFn *)c->fn32)[t_ >> 2] : 0;      \
                       if (__builtin_expect(f_ != 0, 1)) f_(c); else rt_call32_slow(c, t_); } while (0)
#define JUMP32(t) do { uint32_t t_ = (t); GuestFn f_ = t_ < CODE32_END ? ((const GuestFn *)c->fn32)[t_ >> 2] : 0;      \
                       if (__builtin_expect(f_ != 0, 1)) __attribute__((musttail)) return f_(c);                       \
                       rt_call32_slow(c, t_); return; } while (0)
void rt_svc32(Cpu *c, uint32_t imm, uint32_t pc);
#define SVC(imm, pc) rt_svc32(c, imm, pc)
#define TRAP(pc) rt_udf(c, GP(pc))
#define ENTER32(a) do { if (__builtin_expect(g_fnprof, 0)) fnprof_hit(GP(a), GP(c->r[14]), c->r[0]); } while (0)
#define FENCE() __atomic_thread_fence(__ATOMIC_SEQ_CST)

// ---- the VFP / NEON registers: S(n) single, D(n) double, SU / DU their bits; V(type, d): the vector that starts at
// double register d; VL(type, d, i): element i of a vector that starts at d
#define S(n) (((saf32 *)c->v)[n])
#define D(n) (((saf64 *)c->v)[n])
#define SU(n) (((sa32 *)c->v)[n])
#define DU(n) (((sa64 *)c->v)[n])
#define V(T, d) (*(T *)((uint8_t *)c->v + 8 * (d)))
#define VL(T, d, i) (((T __attribute__((may_alias)) *)((uint8_t *)c->v + 8 * (d)))[i])
#define VT32(name, T, n) typedef T name __attribute__((vector_size(n), may_alias));
VT32(u8x8, uint8_t, 8) VT32(u8x16, uint8_t, 16) VT32(s8x8, int8_t, 8) VT32(s8x16, int8_t, 16)
VT32(u16x4, uint16_t, 8) VT32(u16x8, uint16_t, 16) VT32(s16x4, int16_t, 8) VT32(s16x8, int16_t, 16)
VT32(u32x2, uint32_t, 8) VT32(u32x4, uint32_t, 16) VT32(s32x2, int32_t, 8) VT32(s32x4, int32_t, 16)
VT32(u64x1, uint64_t, 8) VT32(u64x2, uint64_t, 16) VT32(s64x1, int64_t, 8) VT32(s64x2, int64_t, 16)
VT32(f32x2, float, 8) VT32(f32x4, float, 16)
typedef u64x2 __attribute__((aligned(1))) u64x2u;
#define L128(a) (*(const u64x2u *)(uintptr_t)GP(a))
#define W128(a, v) (*(u64x2u *)(uintptr_t)GP(a) = (v))

// ---- shifts by a register (its low byte; 32 and more shift everything out), with the flag they leave
SI uint32_t lsl_r(uint32_t v, uint32_t s) { s &= 255; return s < 32 ? v << s : 0; }
SI uint32_t lsr_r(uint32_t v, uint32_t s) { s &= 255; return s < 32 ? v >> s : 0; }
SI uint32_t asr_r(uint32_t v, uint32_t s) { s &= 255; return (uint32_t)((int32_t)v >> (s < 32 ? s : 31)); }
SI uint32_t ror_r(uint32_t v, uint32_t s) { return ROR32(v, s); }
SI uint32_t lsl_c(uint32_t v, uint32_t s, uint32_t cin) { s &= 255; return !s ? cin : s <= 32 ? (v >> (32 - s)) & 1 : 0; }
SI uint32_t lsr_c(uint32_t v, uint32_t s, uint32_t cin) { s &= 255; return !s ? cin : s <= 32 ? (v >> (s - 1)) & 1 : 0; }
SI uint32_t asr_c(uint32_t v, uint32_t s, uint32_t cin) { s &= 255; return !s ? cin : s <= 32 ? (v >> (s - 1)) & 1 : v >> 31; }
SI uint32_t ror_c(uint32_t v, uint32_t s, uint32_t cin) { s &= 255; return !s ? cin : (v >> ((s - 1) & 31)) & 1; }

// ---- media instructions
SI uint32_t sat32(int32_t v, int32_t lo, int32_t hi) { return (uint32_t)(v < lo ? lo : v > hi ? hi : v); }
SI int32_t sat64_32(int64_t v) { return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v; }
SI int32_t qadd32(int32_t a, int32_t b) { return sat64_32((int64_t)a + b); }
SI int32_t qsub32(int32_t a, int32_t b) { return sat64_32((int64_t)a - b); }
SI uint32_t uxtb16(uint32_t v) { return v & 0x00ff00ffu; }
SI uint32_t sxtb16(uint32_t v) { return ((uint32_t)(int32_t)(int8_t)v & 0xffffu) | (uint32_t)(int32_t)(int8_t)(v >> 16) << 16; }
SI uint32_t add16x2(uint32_t a, uint32_t b) { return ((a + b) & 0xffffu) | ((a & 0xffff0000u) + (b & 0xffff0000u)); }
SN uint32_t usad8(uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int i = 0; i < 32; i += 8) { int x = (a >> i) & 255, y = (b >> i) & 255; r += (uint32_t)(x > y ? x - y : y - x); }
    return r;
}
// parallel add / subtract: op 0 add16, 1 asx, 2 sax, 3 sub16, 4 add8, 7 sub8; kinds q / sh / uq / uh (saturate, halve)
SN uint32_t par32(uint32_t a, uint32_t b, int op, int uns, int half) {
    uint32_t r = 0;
    int w = op >= 4 ? 8 : 16, n = 32 / w;
    for (int i = 0; i < n; i++) {
        int j = op == 1 || op == 2 ? 1 - i : i, sub = op == 3 || op == 7 || (op == 1 && !i) || (op == 2 && i);
        int32_t x = (int32_t)(a << (32 - w * (i + 1))) >> (32 - w), y = (int32_t)(b << (32 - w * (j + 1))) >> (32 - w);
        if (uns) x &= (1 << w) - 1, y &= (1 << w) - 1;
        int32_t v = sub ? x - y : x + y;
        if (half) v >>= 1;
        else if (uns) v = v < 0 ? 0 : v >= 1 << w ? (1 << w) - 1 : v;
        else v = v < -(1 << (w - 1)) ? -(1 << (w - 1)) : v >= 1 << (w - 1) ? (1 << (w - 1)) - 1 : v;
        r |= ((uint32_t)v & ((1u << w) - 1)) << (w * i);
    }
    return r;
}
#define par_q(a, b, op) par32(a, b, op, 0, 0)
#define par_sh(a, b, op) par32(a, b, op, 0, 1)
#define par_uq(a, b, op) par32(a, b, op, 1, 0)
#define par_uh(a, b, op) par32(a, b, op, 1, 1)

// ---- FP -> integer: toward zero, saturating, NaN is 0
SI int32_t ftos(float x) { return x >= 2147483648.0f ? INT32_MAX : x > -2147483648.0f ? (int32_t)x : x != x ? 0 : INT32_MIN; }
SI uint32_t ftou(float x) { return x >= 4294967296.0f ? UINT32_MAX : x > 0.0f ? (uint32_t)x : 0; }
SI int32_t dtos(double x) { return x >= 2147483648.0 ? INT32_MAX : x > -2147483649.0 ? (int32_t)x : x != x ? 0 : INT32_MIN; }
SI uint32_t dtou(double x) { return x >= 4294967296.0 ? UINT32_MAX : x > 0.0 ? (uint32_t)x : 0; }
#define ftos32 ftos
#define ftou32 ftou
#define dtos32 dtos
#define dtou32 dtou
SI int32_t ftos16(float x) { int32_t v = ftos(x); return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
SI uint32_t ftou16(float x) { uint32_t v = ftou(x); return v > 65535 ? 65535 : v; }
SI int32_t dtos16(double x) { int32_t v = dtos(x); return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
SI uint32_t dtou16(double x) { uint32_t v = dtou(x); return v > 65535 ? 65535 : v; }

#define rnd_round __builtin_round
#define rnd_roundf __builtin_roundf
#define rnd_roundeven __builtin_rint
#define rnd_roundevenf __builtin_rintf
#define rnd_ceil __builtin_ceil
#define rnd_ceilf __builtin_ceilf
#define rnd_floor __builtin_floor
#define rnd_floorf __builtin_floorf
#define rnd_truncf __builtin_truncf

// ---- minimum / maximum: the "nm" ones prefer a number to a NaN, NEON's plain ones give NaN; -0 is below +0
SI float maxnmf(float a, float b) { return a != a ? b : b != b ? a : a == b ? (__builtin_signbitf(a) ? b : a) : a > b ? a : b; }
SI float minnmf(float a, float b) { return a != a ? b : b != b ? a : a == b ? (__builtin_signbitf(a) ? a : b) : a < b ? a : b; }
SI double maxnm(double a, double b) { return a != a ? b : b != b ? a : a == b ? (__builtin_signbit(a) ? b : a) : a > b ? a : b; }
SI double minnm(double a, double b) { return a != a ? b : b != b ? a : a == b ? (__builtin_signbit(a) ? a : b) : a < b ? a : b; }
SI float fmax_n(float a, float b) { return a != a ? a : b != b ? b : a == b ? (__builtin_signbitf(a) ? b : a) : a > b ? a : b; }
SI float fmin_n(float a, float b) { return a != a ? a : b != b ? b : a == b ? (__builtin_signbitf(a) ? a : b) : a < b ? a : b; }
SI float recps_n(float a, float b) {
    float p = a * b;
    return __builtin_expect(p != p && a == a && b == b, 0) ? 2.0f : 2.0f - p;
}
SI float rsqrts_n(float a, float b) {
    float p = a * b;
    return __builtin_expect(p != p && a == a && b == b, 0) ? 1.5f : (3.0f - p) * 0.5f;
}
SI uint32_t recpe_u32(uint32_t a) { return a >> 31 ? (uint32_t)(256 + simd_recip_tab[(a >> 23) & 255]) << 23 : UINT32_MAX; }
SI uint32_t rsqrte_u32(uint32_t a) {
    if (!(a >> 30)) return UINT32_MAX;
    return (uint32_t)(256 + simd_rsqrt_tab[(a >> 31 ? 256 + ((a >> 23) & 255) : 128 + ((a >> 23) & 127)) - 128]) << 23;
}
SN float half_to_float(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000) << 16, e = (h >> 10) & 31, m = h & 1023;
    if (e == 31) return fv_s(s | 0x7f800000u | m << 13 | (m ? 0x400000u : 0));
    if (e) return fv_s(s | (e + 112) << 23 | m << 13);
    float v = (float)m * 0x1p-24f;
    return s ? -v : v;
}
SN uint32_t float_to_half(float f) {
    uint32_t u = fb_s(f), s = (u >> 16) & 0x8000, a = u & 0x7fffffff;
    if (a > 0x7f800000) return s | 0x7e00 | ((a >> 13) & 0x1ff);
    if (a >= 0x47800000) return s | 0x7c00;  // (65536 and more; what rounds up to it carries over below)
    if (a < 0x38800000) {  // smaller than the smallest normal half
        if (a < 0x33000000) return s;
        uint32_t m = (a & 0x7fffff) | 0x800000, sh = 126 - (a >> 23), q = m >> sh, r = m & ((1u << sh) - 1), hf = 1u << (sh - 1);
        return s | (q + (r > hf || (r == hf && (q & 1))));
    }
    uint32_t q = (a - 0x38000000) >> 13, r = a & 0x1fff;
    return s | (q + (r > 0x1000 || (r == 0x1000 && (q & 1))));
}

// ---- integer lanes: saturating, and shifts by a signed amount (negative: right; r: rounded, q: saturating)
#define ILANE(N)                                                                                                        \
    SI int##N##_t qadd_s##N(int##N##_t a, int##N##_t b) { int##N##_t r; return __builtin_add_overflow(a, b, &r) ? (a < 0 ? INT##N##_MIN : INT##N##_MAX) : r; } \
    SI int##N##_t qsub_s##N(int##N##_t a, int##N##_t b) { int##N##_t r; return __builtin_sub_overflow(a, b, &r) ? (a < 0 ? INT##N##_MIN : INT##N##_MAX) : r; } \
    SI uint##N##_t qadd_u##N(uint##N##_t a, uint##N##_t b) { uint##N##_t r; return __builtin_add_overflow(a, b, &r) ? UINT##N##_MAX : r; } \
    SI uint##N##_t qsub_u##N(uint##N##_t a, uint##N##_t b) { return a > b ? (uint##N##_t)(a - b) : 0; }                   \
    SI int##N##_t rshl_s##N(int##N##_t a, int s) {                                                                      \
        if (s >= 0) return s < N ? (int##N##_t)((uint##N##_t)a << s) : 0;                                               \
        s = -s; return s > N ? 0 : s == N ? 0 : (int##N##_t)((a >> s) + ((a >> (s - 1)) & 1)); }                        \
    SI uint##N##_t rshl_u##N(uint##N##_t a, int s) {                                                                    \
        if (s >= 0) return s < N ? (uint##N##_t)(a << s) : 0;                                                           \
        s = -s; return s > N ? 0 : s == N ? a >> (N - 1) : (uint##N##_t)((a >> s) + ((a >> (s - 1)) & 1)); }            \
    SI int##N##_t shl_s##N(int##N##_t a, int s) {                                                                       \
        return s >= 0 ? (s < N ? (int##N##_t)((uint##N##_t)a << s) : 0) : (int##N##_t)(a >> (-s < N ? -s : N - 1)); }  \
    SI uint##N##_t shl_u##N(uint##N##_t a, int s) {                                                                     \
        return s >= 0 ? (s < N ? (uint##N##_t)(a << s) : 0) : (-s < N ? (uint##N##_t)(a >> -s) : 0); }                  \
    SI int##N##_t qshl_s##N(int##N##_t a, int s) {                                                                      \
        if (s < 0) return shl_s##N(a, s);                                                                              \
        if (s >= N) return a == 0 ? 0 : a < 0 ? INT##N##_MIN : INT##N##_MAX;                                            \
        int##N##_t r = (int##N##_t)((uint##N##_t)a << s); return r >> s == a ? r : a < 0 ? INT##N##_MIN : INT##N##_MAX; } \
    SI uint##N##_t qshl_u##N(uint##N##_t a, int s) {                                                                    \
        if (s < 0) return shl_u##N(a, s);                                                                              \
        if (s >= N) return a ? UINT##N##_MAX : 0;                                                                       \
        uint##N##_t r = (uint##N##_t)(a << s); return (uint##N##_t)(r >> s) == a ? r : UINT##N##_MAX; }                 \
    SI int##N##_t qrshl_s##N(int##N##_t a, int s) { return s < 0 ? rshl_s##N(a, s) : qshl_s##N(a, s); }                  \
    SI uint##N##_t qrshl_u##N(uint##N##_t a, int s) { return s < 0 ? rshl_u##N(a, s) : qshl_u##N(a, s); }                \
    SI uint##N##_t qshlu_s##N(int##N##_t a, int s) { return a < 0 ? 0 : qshl_u##N((uint##N##_t)a, s); }
ILANE(8) ILANE(16) ILANE(32) ILANE(64)
#define NARROW(N, W)                                                                                                    \
    SI int##N##_t narrow_s##N(int##W##_t v) { return v > INT##N##_MAX ? INT##N##_MAX : v < INT##N##_MIN ? INT##N##_MIN : (int##N##_t)v; } \
    SI uint##N##_t narrow_u##N(uint##W##_t v) { return v > UINT##N##_MAX ? UINT##N##_MAX : (uint##N##_t)v; }              \
    SI uint##N##_t narrow_su##N(int##W##_t v) { return v < 0 ? 0 : v > UINT##N##_MAX ? UINT##N##_MAX : (uint##N##_t)v; }
NARROW(8, 16) NARROW(16, 32) NARROW(32, 64)
SI uint16_t pmull8(uint8_t a, uint8_t b) { uint32_t r = 0; for (int i = 0; i < 8; i++) if (b >> i & 1) r ^= (uint32_t)a << i; return (uint16_t)r; }
SI int16_t qdmulh_s16(int16_t a, int16_t b) { return a == INT16_MIN && b == INT16_MIN ? INT16_MAX : (int16_t)((2 * (int32_t)a * b) >> 16); }
SI int32_t qdmulh_s32(int32_t a, int32_t b) { return a == INT32_MIN && b == INT32_MIN ? INT32_MAX : (int32_t)((2 * (int64_t)a * b) >> 32); }
SI int16_t qrdmulh_s16(int16_t a, int16_t b) { return a == INT16_MIN && b == INT16_MIN ? INT16_MAX : (int16_t)(((int64_t)2 * a * b + 0x8000) >> 16); }
SI int32_t qrdmulh_s32(int32_t a, int32_t b) { return a == INT32_MIN && b == INT32_MIN ? INT32_MAX : (int32_t)(((int64_t)a * b + 0x40000000) >> 31); }
SI int32_t qdmull_s16(int16_t a, int16_t b) { return a == INT16_MIN && b == INT16_MIN ? INT32_MAX : 2 * (int32_t)a * b; }
SI int64_t qdmull_s32(int32_t a, int32_t b) { return a == INT32_MIN && b == INT32_MIN ? INT64_MAX : 2 * (int64_t)a * b; }

// ---- table lookup, loads and stores of interleaved elements
SI void vtbl(Cpu *c, int d, int n, int len, int m, int keep) {
    uint8_t *r = (uint8_t *)c->v, t[32], x[8];
    memcpy(t, r + 8 * n, (size_t)len * 8);
    memcpy(x, r + 8 * m, 8);
    for (int i = 0; i < 8; i++)
        if (x[i] < len * 8) r[8 * d + i] = t[x[i]];
        else if (!keep) r[8 * d + i] = 0;
}
// n registers of a group, `step` apart (typ VLD2 with four registers: two groups), es bytes an element
SI void vldn(Cpu *c, uint64_t a, int d, int n, int step, int groups, int es) {
    uint8_t *r = (uint8_t *)c->v, b[32];
    const uint8_t *p = b;
    memcpy(b, (const void *)(uintptr_t)a, (size_t)(8 * n * groups));
    for (int g = 0; g < groups; g++)
        for (int e = 0; e < 8 / es; e++)
            for (int i = 0; i < n; i++, p += es) memcpy(r + 8 * (d + g + i * step) + e * es, p, (size_t)es);
}
SI void vstn(Cpu *c, uint64_t a, int d, int n, int step, int groups, int es) {
    const uint8_t *r = (const uint8_t *)c->v;
    uint8_t b[32], *p = b;
    for (int g = 0; g < groups; g++)
        for (int e = 0; e < 8 / es; e++)
            for (int i = 0; i < n; i++, p += es) memcpy(p, r + 8 * (d + g + i * step) + e * es, (size_t)es);
    memcpy((void *)(uintptr_t)a, b, (size_t)(8 * n * groups));
}

#define a32_aes(c, d, m, dec) sv_aes(c, dec, d, m)
#define a32_aesmc(c, d, m, dec) sv_aes(c, 2 + (dec), d, m)
#define a32_sha1c(c, d, n, m) sv_sha1hash(c, 0, d, n, m)
#define a32_sha1p(c, d, n, m) sv_sha1hash(c, 1, d, n, m)
#define a32_sha1m(c, d, n, m) sv_sha1hash(c, 2, d, n, m)
#define a32_sha1su0(c, d, n, m) sv_sha_misc(c, 0, d, n, m)
#define a32_sha1su1(c, d, m) sv_sha_misc(c, 1, d, m, m)
#define a32_sha256h(c, d, n, m) sv_sha256hash(c, 1, d, n, m)
#define a32_sha256h2(c, d, n, m) sv_sha256hash(c, 0, d, n, m)
#define a32_sha256su0(c, d, m) sv_sha_misc(c, 2, d, m, m)
#define a32_sha256su1(c, d, n, m) sv_sha_misc(c, 3, d, n, m)

// ---- the registers (last: the names are short)
#define r0 (c->r[0])
#define r1 (c->r[1])
#define r2 (c->r[2])
#define r3 (c->r[3])
#define r4 (c->r[4])
#define r5 (c->r[5])
#define r6 (c->r[6])
#define r7 (c->r[7])
#define r8 (c->r[8])
#define r9 (c->r[9])
#define r10 (c->r[10])
#define r11 (c->r[11])
#define r12 (c->r[12])
#define sp (c->r[13])
#define lr (c->r[14])
