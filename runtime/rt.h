// Runtime-internal declarations.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#include "cpu.h"
#include "platform.h"

// The log (stderr, unbuffered so nothing is lost on a crash): each LOG formatted first, then written in one go - the
// Windows CRT writes an unbuffered fprintf in pieces, ~0.4 ms a line (the 2-second stats line cost a frame 8 ms:
// a stutter every 2 s, plainest in the main menu).
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) rt_log(__VA_ARGS__)
#define FATAL(...) (fprintf(stderr, "FATAL: " __VA_ARGS__), rt_fatal_trace())

// ---- address space layout (guest addresses == host addresses)
// The guest lives in a 25 GB window claimed at startup (see main.c); guest addresses must fit in 39 bits. macOS
// reserves 0x2_0000_0000-0x70_0000_0000, so on a computer the window is at 0x70_0000_0000. Android: a phone with a
// 39-bit address space (512 GB) has its system libraries mapped down from 0x80_0000_0000 through all of that before
// the app starts (issue #20), so there it is at 0x10_0000_0000. The game code is generated for the window it runs in
// (the Makefile's GUEST_WINDOW, which matches this; runtime/gamelib.c refuses a library made for another).
#ifndef GUEST_WINDOW
#ifdef __ANDROID__
#define GUEST_WINDOW 0x1000000000ull
#else
#define GUEST_WINDOW 0x7000000000ull
#endif
#endif
#define GUEST_LO     GUEST_WINDOW
#ifdef __APPLE__
// macOS 27 puts memory of its own at random addresses in those 25 GB: free in 54 of 600 launches (2026-12-17, an M3 Max),
// so even 20 tries (runtime/main.c reserve_guest_space) left one launch in five refused. The first 4 GB were free in all
// 600, and a 32-bit game - the only one here - has everything in them (layout_choose); 64 KB more, for a read across
// their end.
#define GUEST_HI     (GUEST_WINDOW + 0x100010000ull)
#else
#define GUEST_HI     (GUEST_WINDOW + 0x240000000ull + HEAP_MAX)  // (25 GB)
#endif
// Where everything is depends on the game (runtime/arm32.c layout_choose): a 64-bit one has its own layout (below); a
// 32-bit one (Pikmin 3) has all of it in the window's first 4 GB, its addresses the offsets from the window's start.
typedef struct {
    bool a32;              // a 32-bit game: guest addresses are 32-bit offsets (runtime/cpu32.h GP)
    uint64_t main, sdk;    // the code modules
    uint64_t hle, tls, hle_heap, heap, heap_region, alias, alias_size, stack, stack_size, space, space_size;
} GuestLayout;
extern GuestLayout g_guest;
void layout_choose(bool a32);  // (before the game loads: runtime/main.c boot)
// a guest pointer as the host's: a 32-bit game's offset into the window (0 stays 0); a 64-bit game's is one already
static inline uint64_t g2h(uint64_t a) { return g_guest.a32 && a && a < 0x100000000ull ? GUEST_WINDOW + a : a; }
#define MAIN_BASE    (g_guest.main)  // (64-bit: the window's start; 32-bit: +2 MB)
#define SDK_BASE     (g_guest.sdk)   // (64-bit: +512 MB, Pikmin 2's main is 338 MB in memory, its zeroed data 325 MB)
// The code modules, in Horizon's load (and symbol lookup) order. subsdk0 (nnMedia, the movie:: library) is not
// loaded: movie:: is host code on FFmpeg (runtime/hle/movie.c), as in LAS Recomp.
#define GAME_NMODULES 2
#define GAME_MODULE_NAMES {"main", "sdk"}
static inline uint64_t game_module_base(int i) { return i ? SDK_BASE : MAIN_BASE; }
#define HLE_BASE     (g_guest.hle)   // fake addresses for host-implemented functions
#define HLE_SIZE     0x0000100000ull
#define TLS_BASE     (g_guest.tls)
#define TLS_SIZE     0x0000100000ull
#define HLE_HEAP     (g_guest.hle_heap)  // guest-visible memory owned by host code
#define HLE_HEAP_SIZE 0x000E000000ull
// The heap window: guest RAM the GPU reaches (the renderer imports it, tracks its writes and addresses shader global
// memory in it: runtime/nvn/vulkan/exec.c). It holds SetHeapSize's heap (its first HEAP_REGION_SIZE) and, above that,
// the alias region: svcMapMemory targets and the SDK's virtual address memory (nn::os VammManager, which TTYD's
// allocator runs on: address regions reserved there, their pages backed with MapPhysicalMemory - runtime/kernel.c),
// where the game's memory pools then are.
#define HEAP_BASE    (g_guest.heap)  // (64-bit: +9 GB)
#define HEAP_MAX     0x0400000000ull   // 16 GB
#define HEAP_REGION_SIZE (g_guest.heap_region)  // 64-bit: 3.25 GB (SetHeapSize's most)
#define ALIAS_BASE   (g_guest.alias)  // (64-bit: HEAP_BASE + 4 GB, 12 GB)
#define ALIAS_SIZE   (g_guest.alias_size)

// ---- loader.c
typedef struct Module {
    const char *name;
    uint64_t base, size;
    uint64_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint64_t dynamic, init, fini, init_array, init_array_sz, fini_array, fini_array_sz;
    uint64_t symtab, strtab, nsyms;
} Module;

extern Module g_modules[4];
extern int g_nmodules;
void loader_load(const char *exefs_dir);  // (again after a reboot: modules are reloaded into wiped memory)
uint64_t loader_find_symbol(const char *name);
const char *loader_symbol_at(uint64_t addr, uint64_t *offset);

// ---- dispatch.c
typedef void (*HostFn)(Cpu *c);
void dispatch_init(void);
GuestFn dispatch_lookup(uint64_t addr);
uint64_t hle_register(const char *name, HostFn fn);  // returns fake guest address
const char *hle_sig32(const char *name);
HostFn hle_slot(int i, const char **sig, const char **name);  // host function slot i (NULL: not implemented)
// ---- arm32.c: a 32-bit game
struct GameLibTables;
void arm32_tables(const struct GameLibTables *g);  // the function table (dispatch_init)
const void *arm32_fn_table(void);
void guest_call32(Cpu *c, uint64_t addr);
void arm32_log_stack(const Cpu *c);
void kernel_log_guest_stack(const Cpu *c);  // a 32-bit game: how it passes this host function's arguments (runtime/sig32.inc)
HostFn hle_lookup_impl(const char *name);
void hle_override(uint64_t guest_addr, HostFn fn, const char *name);
void rt_fatal_trace(void) __attribute__((noreturn));
void crash_handler_install(void);  // per thread (alternate signal stack)

// ---- kernel.c
typedef struct KThread KThread;
void kernel_init(void);
void kernel_stop_threads(void (*idle)(void));  // reboot: unwind every guest thread and join it (idle: called while waiting)
void kernel_reset(void);                       // reboot: empty handle table, memory map, thread list
KThread *kernel_create_main_thread(uint64_t entry, uint64_t stack_size, int prio);
void kernel_run_main(KThread *t, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4);
Cpu *kernel_current_cpu(void);

// ---- ipc.c
typedef struct Service Service;
int ipc_handle_request(Cpu *c, uint32_t handle);
uint32_t ipc_connect_named_port(const char *name);

// ---- in-place reboot (main.c): switch seeds or go back to the start screen without leaving the process
enum { RT_REBOOT_NONE, RT_REBOOT_GAME, RT_REBOOT_TITLE };  // GAME: boot the game again at once; TITLE: start screen
void rt_request_reboot(int kind);  // any thread; the window loop (ui_run) returns it and main() carries it out
int rt_reboot_requested(void);
extern volatile int g_rt_unwind;   // set while guest threads are being stopped (kernel.c)
void rt_unwind_point(void);        // guest threads: unwind to thread_main if a reboot is stopping them

// ---- ui (runtime/nvn/vulkan/device.c)
int ui_run(void);  // window loop; returns the reboot kind requested (the window stays open)

// ---- helpers
void guest_call(Cpu *c, uint64_t addr);   // call guest function at addr (saves/restores x30); a 32-bit game: x0-x3 its
                                          // arguments, x0 / x1 its result's halves (runtime/arm32.c)
uint64_t guest_sym(const char *name);     // cached loader_find_symbol, fatal if missing
void *hle_alloc(uint64_t size);           // zeroed guest-visible memory (never freed)
extern const char *g_romfs_dir;
