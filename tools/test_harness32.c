// Runs the tests of test_lift32.py: the memory block, then for each case its number and registers -> its end state.
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "cpu.h"

extern void (*const tests[])(Cpu *restrict, uint32_t *);
volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t b, uint64_t d) { (void)a; (void)b; (void)d; }
void rt_svc32(Cpu *c, uint32_t imm, uint32_t pc) { (void)c; (void)imm; (void)pc; }
void rt_udf(Cpu *c, uint64_t pc) { (void)c; (void)pc; abort(); }
void rt_call32_slow(Cpu *c, uint32_t t) { (void)c; (void)t; abort(); }
uint64_t rt_ticks(void) { return 0; }

#define BUF 0x7040000000ull
#define BUF_SIZE 0x4000
typedef struct { uint32_t k, r[15], f[4]; uint64_t d[32]; } __attribute__((packed)) In;
typedef struct { uint32_t r[15], f[4], fpscr; uint64_t d[32]; uint32_t crc; } __attribute__((packed)) Out;

static uint32_t crc(const uint8_t *p, size_t n) {
    static uint32_t t[256];
    if (!t[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? v >> 1 ^ 0xEDB88320u : v >> 1;
            t[i] = v;
        }
    uint32_t c = ~0u;
    while (n--) c = t[(c ^ *p++) & 255] ^ c >> 8;
    return ~c;
}

#ifdef _WIN32  // (an access outside the block: the case is marked, and the emulator has to fail there too)
static void *g_jmp[5];
static void faulted(void) { __builtin_longjmp(g_jmp, 1); }
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    e->ContextRecord->Rip = (uintptr_t)faulted;
    e->ContextRecord->Rsp = (e->ContextRecord->Rsp & ~15ull) - 40;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

static volatile long g_case = -1, g_done, g_test;  // (a case that never ends: which one)
#ifdef _WIN32
static DWORD WINAPI watchdog(void *a) {
    (void)a;
    for (long last = -2;; Sleep(3000)) {
        if (g_case == last && !g_done) { fprintf(stderr, "case %ld (test %ld) never ended\n", last, g_test); fflush(stderr); ExitProcess(4); }
        last = g_case;
    }
    return 0;
}
#endif

int main(int argc, char **argv) {
    (void)argc;
#ifdef _WIN32
    AddVectoredExceptionHandler(1, on_fault);
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    // (the whole 4 GB window: an access outside the block reads zeroes here, and is a fault the emulator reports)
    if (!VirtualAlloc((void *)0x7000000000ull, 1ull << 32, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return 2;
#else
    if (mmap((void *)BUF, BUF_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != (void *)BUF) return 2;
#endif
    static uint8_t b0[BUF_SIZE];
    FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
    if (!f || !o || fread(b0, 1, BUF_SIZE, f) != BUF_SIZE) return 3;
    static Cpu c;
    In in;
    while (fread(&in, sizeof in, 1, f) == 1) {
        memcpy((void *)BUF, b0, BUF_SIZE);
        memset(&c, 0, sizeof c);
        memcpy(c.r, in.r, sizeof in.r);
        memcpy(c.v, in.d, sizeof in.d);
        volatile int fault = 0;
        g_case++, g_test = (long)in.k;
#ifdef _WIN32
        if (__builtin_setjmp(g_jmp)) fault = 1;
        else
#endif
            tests[in.k](&c, in.f);
        Out out;
        memcpy(out.r, c.r, sizeof out.r);
        for (int i = 0; i < 4; i++) out.f[i] = in.f[i] != 0;
        out.fpscr = c.fpscr;
        memcpy(out.d, c.v, sizeof out.d);
        out.crc = fault ? 0xFAFAFAFAu : crc((const uint8_t *)BUF, BUF_SIZE);
        fwrite(&out, sizeof out, 1, o);
    }
    return 0;
}
