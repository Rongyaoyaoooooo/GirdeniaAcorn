// Kernel object types shared by kernel.c and the IPC/service layer.
#pragma once
#include <setjmp.h>

#include "rt.h"

#define STACK_BASE (g_guest.stack)  // (rt.h; 64-bit: +8 GB, 1 GB)
#define STACK_SIZE (g_guest.stack_size)

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

typedef struct KObject {
    KType type;
    int refs;
    bool signaled;
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
#ifdef _WIN32
    uintptr_t host;  // (platform/windows_threads.h: a stack reserved, not committed)
#else
    pthread_t host;
#endif
    uint64_t entry, tlr, id;
    uint32_t handle;
    int prio, core;
    bool cancel, in_sync_wait;
    // wait state (protected by g_klock)
    WaitKind wait_kind;
    uint64_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    KThread *wnext;
    KThread *snext;        // in WaitSynchronization (g_syncwaiters)
    pthread_cond_t cond;   // each thread sleeps on its own condition; wakers signal it directly
    // in-place reboot (kernel_stop_threads): thread_main's setjmp point, where the thread unwinds to and ends
    jmp_buf unwind;
    bool started, finished;
    volatile uint32_t waits;  // how often it went to sleep so far (first_run)
    _Atomic bool asleep;      // it's waiting now, and nothing has woken it yet (pads.c wait_for, kernel_settle)
    volatile uint32_t wakes;  // how often it was woken (kernel.c wake: a short timed wait sees one while it yields)
    bool debut;               // it hasn't run yet: whoever lets it go on gives way to it once
    int base;                 // its priority apart from a stretch at the top one (core_take); 0: never at it
    _Atomic int running;      // it's in the game's code, not asleep or in the runtime's
    KThread *anext;        // every thread of this boot (g_klock)
    uint64_t last_fn, last_fn_lr;  // (debug, with the function profiler on: the last guest function entered)
    void *callring;                // (debug, LARECOMP_CALLRING: its last function entries - runtime/fnprof.c)
};

typedef struct KSharedMem {
    KObject obj;
    uint64_t size, guest_addr;  // guest_addr: where the guest mapped it (0 if not mapped)
    void (*on_map)(struct KSharedMem *s);  // HLE owner fills initial contents
    void *owner;
} KSharedMem;

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle);

typedef struct {
    KObject obj;
    uint64_t addr, size;
} KTransferMem;

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
void kernel_signal(KObject *o);  // caller holds g_klock
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
KThread *kernel_current_thread(void);
// Waits until every other thread of the game is asleep - but skip, and the sound's, on core 1 - so that what they were
// given to do is done (runtime/hle/steps.c). How long it took (ns); after most (ns) it gives up: late is the one still busy.
uint64_t kernel_settle(KThread *skip, uint64_t most, KThread **late);
void kernel_host(bool in);  // the current thread goes into the runtime's code, or back into the game's (core_gate)
void kernel_waiting(void);  // the current thread does what would put it to sleep on the Switch (kernel.c first_run)
uint64_t kernel_heap_size(void);  // bytes from HEAP_BASE set by SetHeapSize
extern uint64_t g_system_resource_size;  // main.npdm's (GetInfo 16; runtime/main.c sets it)
