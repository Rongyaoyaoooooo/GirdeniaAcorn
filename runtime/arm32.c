// A 32-bit game (Pikmin 3 Deluxe) on the runtime that was made for 64-bit ones. Its code (tools/gen32.py) keeps its own
// registers (Cpu.r, runtime/cpu32.h); the kernel, services and host functions take theirs from the 64-bit ones as
// before. So each system call and each call of a host function copies the arguments over (pointers become host
// addresses: the window's start plus the offset) and the results back. Everything the game sees lies in the window's
// first 4 GB (the layout below).
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"
#include "kernel.h"

#define GP(a) (GUEST_WINDOW + (uint32_t)(a))  // (as runtime/cpu32.h, whose register names would clash here)
#define CODE32_END 0x03000000u
void rt_call32_slow(Cpu *c, uint32_t t);
void vk_render_lock(void);  // runtime/nvn/vulkan/exec.c
void vk_render_unlock(void);
typedef __uint128_t u128;

#define W GUEST_WINDOW
GuestLayout g_guest = {
    false, W, W + 0x20000000ull,
    W + 0x80000000ull, W + 0x90000000ull, W + 0x92000000ull, W + 0x240000000ull, 0xD0000000ull,
    W + 0x340000000ull, HEAP_MAX - 0x100000000ull, W + 0x200000000ull, 0x40000000ull, W, 0x640000000ull,
};

void layout_choose(bool a32) {
    if (!a32) {
        g_guest = (GuestLayout){false, W, W + 0x20000000ull, W + 0x80000000ull, W + 0x90000000ull, W + 0x92000000ull,
                                 W + 0x240000000ull, 0xD0000000ull, W + 0x340000000ull, HEAP_MAX - 0x100000000ull,
                                 W + 0x200000000ull, 0x40000000ull, W, 0x640000000ull};
        return;
    }
    // 32-bit: code at 2 MB (main, then the SDK), thread stacks from 64 MB, the runtime's own pieces at 256 MB, the
    // heap from 1 GB (2 GB of it), as a 32-bit process on the Switch without an alias region
    g_guest = (GuestLayout){true, W + 0x00200000ull, W + 0x02200000ull, W + 0x11000000ull, W + 0x10000000ull,
                             W + 0x12000000ull, W + 0x40000000ull, 0x80000000ull, W + 0x20000000ull, 0x20000000ull,
                             W + 0x04000000ull, 0x0C000000ull, W + 0x00200000ull, 0xFFE00000ull};
}

// ------------------------------------------------------------------ the function table: code address / 4 -> function
static GuestFn *g_fn32;
void arm32_tables(const GameLibTables *g) {
    if (!g_guest.a32) return;
    if (!g_fn32) g_fn32 = calloc(CODE32_END >> 2, sizeof *g_fn32);
    else memset(g_fn32, 0, (CODE32_END >> 2) * sizeof *g_fn32);
    uint64_t n = 0;
    for (uint32_t t = 0; t < g->nmods; t++)
        for (uint64_t i = 0; i < *g->counts[t]; i++) {
            uint64_t a = g->addrs[t][i] - W;
            if (a < CODE32_END) g_fn32[a >> 2] = g->fns[t][i], n++;
        }
    LOG("[arm32] %llu functions in the table\n", (unsigned long long)n);
}
const void *arm32_fn_table(void) { return g_fn32; }

static void call32(Cpu *c, uint32_t t) {
    GuestFn f = t < CODE32_END ? g_fn32[t >> 2] : NULL;
    if (f) f(c);
    else rt_call32_slow(c, t);
}

// A call into the game from the runtime (a thread's start, a callback): x0-x3 are its arguments, x0 / x1 its result's halves
void guest_call32(Cpu *c, uint64_t addr) {
    uint32_t *r = c->r, lr0 = r[14], sp0 = r[13];
    if (!c->fn32) c->fn32 = g_fn32;
    if (!sp0) r[13] = sp0 = (uint32_t)c->sp;  // (a thread's first call: its stack)
    for (int i = 0; i < 4; i++) r[i] = (uint32_t)c->x[i];
    r[14] = 0;
    call32(c, (uint32_t)addr);
    c->x[0] = r[0];
    c->x[1] = r[1];
    r[14] = lr0;
    r[13] = sp0;
}

// ------------------------------------------------------------------ host functions
static const struct { const char *name, *sig; } k_sigs[] = {
#include "sig32.inc"
};
const char *hle_sig32(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof k_sigs / sizeof *k_sigs; i++)
        if (!strcmp(k_sigs[i].name, name)) return k_sigs[i].sig;
    if (name[0] == '<') return "";  // (the runtime's own: runtime/main.c, no arguments)
    return NULL;
}

// The arguments as the 32-bit procedure call standard (with VFP registers) passes them, into x0.. and v0.. as the 64-bit
// one does; the result back into r0 / r1 (a float one is in s0 / d0 already: v0's low bits)
void arm32_call_host(Cpu *c, HostFn fn, const char *sig) {
    uint32_t *r = c->r, sp = r[13], stk = 0, sbits = 0;
    int ncrn = 0, nint = 0, nfp = 0;
    bool vfp_stack = false;
    uint64_t xs[8] = {0};
    u128 vs[8] = {0}, saved[8];
    memcpy(saved, c->v, sizeof saved);
    bool addr_result = *sig == '=';
    for (const char *p = sig + addr_result; *p && nint < 8 && nfp < 8; p++) {
        switch (*p) {
        case 'p': case 'i': {
            uint32_t v;
            if (ncrn < 4) v = r[ncrn++];
            else v = LD32(GP(sp + stk)), stk += 4;
            xs[nint++] = *p == 'p' ? g2h(v) : v;
            break;
        }
        case 'l': case 'a': {
            uint64_t v;
            if (ncrn & 1) ncrn++;
            if (ncrn <= 2) v = r[ncrn] | (uint64_t)r[ncrn + 1] << 32, ncrn += 2;
            else ncrn = 4, stk = (stk + 7) & ~7u, v = LD64(GP(sp + stk)), stk += 8;
            xs[nint++] = *p == 'a' ? g2h(v) : v;
            break;
        }
        case 'f': {
            int k = vfp_stack ? 16 : __builtin_ctz(~sbits);
            uint32_t v;
            if (k < 16) v = ((const uint32_t *)c->v)[k], sbits |= 1u << k;
            else vfp_stack = true, v = LD32(GP(sp + stk)), stk += 4;
            vs[nfp++] = v;
            break;
        }
        case 'd': {
            int k = 0;
            while (k < 16 && (sbits >> k & 3)) k += 2;
            uint64_t v;
            if (k < 16 && !vfp_stack) v = ((const uint64_t *)c->v)[k / 2], sbits |= 3u << k;
            else vfp_stack = true, stk = (stk + 7) & ~7u, v = LD64(GP(sp + stk)), stk += 8;
            vs[nfp++] = v;
            break;
        }
        }
    }
    memcpy(c->x, xs, sizeof xs);
    for (int i = 0; i < nfp; i++) c->v[i] = vs[i];
    c->x[30] = GP(r[14]);
    c->sp = GP(sp);
    kernel_host(true);
    fn(c);
    kernel_host(false);
    r[0] = (uint32_t)c->x[0];
    r[1] = addr_result ? 0 : (uint32_t)(c->x[0] >> 32);  // (a GPU address: the 32-bit offset alone)
    memcpy(&c->v[4], &saved[4], 4 * sizeof *saved);  // (d8-d15 are the caller's)
}

// (crash reports: the host function a 32-bit game's thread is in)
__thread const char *g_hle32_name;

// A call the function table doesn't have: a host function's address, or code nobody saw (a crash report)
void rt_call32_slow(Cpu *c, uint32_t t) {
    uint64_t pc = GP(t);
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        rt_unwind_point();  // (a reboot's safe point)
        const char *sig, *name;
        HostFn fn = hle_slot((int)((pc - HLE_BASE) / 16), &sig, &name);
        static long trace = -2;  // (debug) LARECOMP_HLE_TRACE=<n>: the first n calls, their registers and results
        static long trace_from = -1;  // (and LARECOMP_HLE_TRACE_FROM=<frame>: from that presented frame on)
        if (trace == -2) {
            trace = getenv("LARECOMP_HLE_TRACE") ? atol(getenv("LARECOMP_HLE_TRACE")) : 0;
            trace_from = getenv("LARECOMP_HLE_TRACE_FROM") ? atol(getenv("LARECOMP_HLE_TRACE_FROM")) : 0;
        }
        extern uint64_t renderer_present_count(void);
        if (trace > 0 && fn && sig && (!trace_from || renderer_present_count() >= (uint64_t)trace_from)) {
            trace--;
            uint32_t in[4] = {c->r[0], c->r[1], c->r[2], c->r[3]}, lr = c->r[14];
            g_hle32_name = name;
            const bool nvn = name && name[0] == 'n' && name[1] == 'v' && name[2] == 'n';
            if (nvn) vk_render_lock();
            arm32_call_host(c, fn, sig);
            if (nvn) vk_render_unlock();
            g_hle32_name = NULL;
            LOG("[hle32] %s(%x, %x, %x, %x) -> %x %x  lr %x\n", name, in[0], in[1], in[2], in[3], c->r[0], c->r[1], lr);
            return;
        }
        if (fn && sig) {
            g_hle32_name = name;
            // (an NVN call holds the renderer: runtime/nvn/vulkan/frames.c's presenter takes turns with it)
            const bool nvn = name && name[0] == 'n' && name[1] == 'v' && name[2] == 'n';
            if (nvn) vk_render_lock();
            arm32_call_host(c, fn, sig);
            if (nvn) vk_render_unlock();
            g_hle32_name = NULL;
            return;
        }
        static int logged[64];
        int i = (int)((pc - HLE_BASE) / 16) & 63;
        if (logged[i]++ < 3)
            LOG("[hle] UNIMPLEMENTED %s (r0=%x r1=%x lr=%x) -> returning 0\n", name ? name : "?", c->r[0], c->r[1], c->r[14]);
        c->r[0] = c->r[1] = 0;
        return;
    }
    GuestFn f = dispatch_lookup(pc);
    if (f) { f(c); return; }
    c->x[30] = GP(c->r[14]);
    fprintf(stderr, "[arm32] r0-r12: %x %x %x %x %x %x %x %x %x %x %x %x %x sp %x\n", c->r[0], c->r[1], c->r[2], c->r[3], c->r[4],
            c->r[5], c->r[6], c->r[7], c->r[8], c->r[9], c->r[10], c->r[11], c->r[12], c->r[13]);
    if (c->r[0] >= 0x200000 && c->r[0] < 0xFFFFFF00u) {  // (an object's first words, and its vtable's)
        uint32_t o = c->r[0], vt = LD32(GP(o));
        fprintf(stderr, "[arm32] [r0] %x %x %x %x", vt, LD32(GP(o + 4)), LD32(GP(o + 8)), LD32(GP(o + 12)));
        if (vt >= 0x200000) fprintf(stderr, "; vtable %x %x %x %x %x %x", LD32(GP(vt)), LD32(GP(vt + 4)), LD32(GP(vt + 8)),
                                    LD32(GP(vt + 12)), LD32(GP(vt + 16)), LD32(GP(vt + 20)));
        fprintf(stderr, "\n");
    }
    kernel_log_guest_stack(c);
    FATAL("no function at %x (lr=%x)\n", t, c->r[14]);
}

static void arm32_memory_info(uint64_t out);

// ------------------------------------------------------------------ system calls
// The SDK's stubs (nn::svc for 32-bit processes) pass the arguments as Horizon's 64From32 calls take them: a 64-bit one
// split over two registers (WaitSynchronization's timeout: r0 and r3), out values in r1 on.
void rt_svc32(Cpu *c, uint32_t imm, uint32_t pc) {
    uint32_t *r = c->r, r0in = r[0];
    uint64_t *x = c->x;
#define PAIR(lo, hi) (r[lo] | (uint64_t)r[hi] << 32)
    switch (imm) {
    case 0x01: x[1] = r[1]; break;                                                   // SetHeapSize(size)
    case 0x02: case 0x03: break;                                                     // Set Memory Permission / Attribute
    case 0x04: case 0x05: x[0] = GP(r[0]), x[1] = GP(r[1]), x[2] = r[2]; break;      // (Un)MapMemory(dst, src, size)
    case 0x06: x[0] = GP(r[0]), x[2] = GP(r[2]); break;                              // QueryMemory(info, page, addr)
    case 0x08: x[1] = GP(r[1]), x[2] = r[2], x[3] = GP(r[3]), x[4] = r[0], x[5] = (uint64_t)(int64_t)(int32_t)r[4]; break;
    case 0x0B: x[0] = PAIR(0, 1); break;                                             // SleepThread(ns)
    case 0x0C: case 0x24: case 0x25: x[1] = r[1]; break;                             // Get Priority / ProcessId / ThreadId
    case 0x0E: x[2] = r[2]; break;                                                   // GetThreadCoreMask(.., handle)
    case 0x0F: x[0] = r[0], x[1] = (uint64_t)(int64_t)(int32_t)r[1], x[2] = PAIR(2, 3); break;
    case 0x13: case 0x14: x[0] = r[0], x[1] = GP(r[1]), x[2] = r[2], x[3] = r[3]; break;  // (Un)MapSharedMemory
    case 0x15: x[1] = GP(r[1]), x[2] = r[2], x[3] = r[3]; break;                     // CreateTransferMemory
    case 0x18: x[1] = GP(r[1]), x[2] = r[2], x[3] = PAIR(0, 3); break;               // WaitSynchronization
    case 0x1A: x[0] = r[0], x[1] = GP(r[1]), x[2] = r[2]; break;                     // ArbitrateLock
    case 0x1B: x[0] = GP(r[0]); break;                                               // ArbitrateUnlock
    case 0x1C: x[0] = GP(r[0]), x[1] = GP(r[1]), x[2] = r[2], x[3] = PAIR(3, 4); break;  // WaitProcessWideKeyAtomic
    case 0x1D: x[0] = GP(r[0]), x[1] = (uint64_t)(int64_t)(int32_t)r[1]; break;       // SignalProcessWideKey
    case 0x1F: x[1] = GP(r[1]); break;                                               // ConnectToNamedPort
    case 0x22: x[0] = GP(r[0]), x[1] = r[1], x[2] = r[2]; break;                     // SendSyncRequestWithUserBuffer
    case 0x26: x[0] = r[0], x[1] = GP(r[1]), x[2] = r[2]; break;                     // Break
    case 0x27: x[0] = GP(r[0]), x[1] = r[1]; break;                                  // OutputDebugString
    case 0x29: x[1] = r[1], x[2] = r[2], x[3] = PAIR(0, 3); break;                   // GetInfo(type, handle, subtype)
    case 0x2C: case 0x2D: x[0] = GP(r[0]), x[1] = r[1]; break;                       // (Un)MapPhysicalMemory
    case 0x34: x[0] = GP(r[0]), x[1] = r[1], x[2] = r[2], x[3] = PAIR(3, 4); break;  // WaitForAddress
    case 0x35: x[0] = GP(r[0]), x[1] = r[1], x[2] = r[2], x[3] = r[3]; break;        // SignalToAddress
    case 0x45: break;                                                                // CreateEvent
    default:                                                                         // (one handle, or nothing)
        x[0] = r[0], x[1] = r[1], x[2] = r[2], x[3] = r[3];
    }
#undef PAIR
    x[30] = GP(r[14]);
    c->sp = GP(r[13]);
    if (imm == 9 && getenv("LARECOMP_THREAD_LOG"))
        for (uint32_t o = 0; o < 0x60; o += 16)
            LOG("[arm32] thread object %x+%02x: %08x %08x %08x %08x\n", r[1], o, LD32(GP(r[1] + o)), LD32(GP(r[1] + o + 4)),
                LD32(GP(r[1] + o + 8)), LD32(GP(r[1] + o + 12)));
    rt_svc(c, imm, GP(pc));
    r[0] = (uint32_t)x[0];
    switch (imm) {
    case 0x01: case 0x08: case 0x0C: case 0x15: case 0x18: case 0x1F: r[1] = (uint32_t)x[1]; break;
    case 0x06: r[1] = (uint32_t)x[1], arm32_memory_info(GP(r0in)); break;  // (32-bit addresses, nothing past 4 GB)
    case 0x0E: r[1] = (uint32_t)x[1], r[2] = (uint32_t)x[2], r[3] = (uint32_t)(x[2] >> 32); break;
    case 0x24: case 0x25: r[1] = (uint32_t)x[1], r[2] = (uint32_t)(x[1] >> 32); break;
    case 0x29: {  // (addresses as the game's)
        uint64_t v = x[1];
        if (v >= W && v < W + 0x100000000ull && (r[1] == 2 || r[1] == 4 || r[1] == 12 || r[1] == 14)) v -= W;
        r[1] = (uint32_t)v, r[2] = (uint32_t)(v >> 32);
        break;
    }
    case 0x45: r[1] = (uint32_t)x[1], r[2] = (uint32_t)x[2]; break;
    }
}

// QueryMemory's answer as a 32-bit game sees it (kernel.c query_memory writes host addresses)
static void arm32_memory_info(uint64_t out) {
    uint64_t *info = (uint64_t *)(uintptr_t)out, a = info[0], e = info[0] + info[1];
    if (a < W) a = W;
    if (e > W + 0x100000000ull) e = W + 0x100000000ull;
    if (e < a) e = a;
    info[0] = a - W;
    info[1] = e - a;
}

// The guest's call chain for a crash or a stop: r11 is the frame pointer, [fp] the caller's, [fp + 4] the return address
void arm32_log_stack(const Cpu *c) {
    uint32_t fp = c->r[11];
    fprintf(stderr, "[kernel] guest stack: lr %x", c->r[14]);
    for (int i = 0; i < 24 && fp >= 0x200000 && !(fp & 3); i++) {
        uint32_t lr = LD32(GP(fp + 4)), next = LD32(GP(fp));
        fprintf(stderr, " %x", lr);
        if (next <= fp) break;
        fp = next;
    }
    fprintf(stderr, "\n");
}

// (debug) the return addresses on the guest's stack: words in the game's code (main and the SDK) just after a BL /
// BLX - its call chain where the frame records don't reach (code built without frame pointers)
void arm32_scan_stack(const Cpu *c, int words) {
    uint32_t sp = c->r[13];
    char line[2048];
    int n = snprintf(line, sizeof line, "[kernel] guest stack scan from sp %x:", sp);
    for (int i = 0; i < words && n < (int)sizeof line - 16; i++) {
        uint32_t v = LD32(GP(sp + 4 * i));
        if (v < 0x200004 || v >= 0x2E00000 || (v & 3)) continue;
        uint32_t insn = LD32(GP(v - 4));
        if ((insn & 0x0F000000) == 0x0B000000 || (insn & 0x0FFFFFF0) == 0x012FFF30 || (insn & 0xFE000000) == 0xFA000000)
            n += snprintf(line + n, sizeof line - n, " %x", v);
    }
    LOG("%s\n", line);
}

// (debug, a 32-bit game) LARECOMP_PEEK32=<hex>[+<off>]*[:<off>],...: 24 words at each place, following pointers
// (+<off>: the word there is the next address; :<off> an offset from it); logged when a problem is found and, with
// LARECOMP_PEEK32_EVERY=<frames>, every so many frames
void debug_peek32(void) {
    const char *pk = getenv("LARECOMP_PEEK32");
    if (!pk || !g_guest.a32) return;
    char buf[256], line[512];
    snprintf(buf, sizeof buf, "%s", pk);
    for (char *tok = buf; tok && *tok;) {
        char *end = strchr(tok, ',');
        if (end) *end = 0;
        uint32_t a = (uint32_t)strtoul(tok, &tok, 16);
        while (*tok == '+') { uint32_t o = (uint32_t)strtoul(tok + 1, &tok, 16); a = *(uint32_t *)g2h(a + o); }
        if (*tok == ':') a += (uint32_t)strtoul(tok + 1, &tok, 16);
        int n = 0;
        for (int k = 0; k < 24; k++) n += snprintf(line + n, sizeof line - n, " %x", *(uint32_t *)g2h(a + 4 * k));
        LOG("[peek] at %x:%s\n", a, line);
        tok = end ? end + 1 : NULL;
    }
}
void debug_peek32_frame(uint64_t frame) {
    static int every = -1;
    if (every < 0) every = getenv("LARECOMP_PEEK32_EVERY") ? atoi(getenv("LARECOMP_PEEK32_EVERY")) : 0;
    if (every > 0 && frame % (uint64_t)every == 0) debug_peek32();
}
