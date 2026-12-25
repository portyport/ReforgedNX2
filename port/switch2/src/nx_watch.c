/* Where the logic is when it takes long. A thread of its own looks every 15 ms; once a call has run for WATCH_MS it stops
 * the logic for a moment, notes where it is and who called, and lets it go on. The log gets the places as offsets into
 * the program, which tools/nx/where.py turns into names. */
#include "nx.h"

#define WATCH_MS 40     // below that nothing is looked at
#define WATCH_LOOKS 12  // of one call
#define WATCH_PLACES 28 // of one look: where it is, then what looks like a caller on its stack, the nearest first
#define WATCH_STACK 3072 // words of the stack looked through

typedef struct { u32 count, at[WATCH_PLACES]; } look_t;

static Mutex watch_lock; /* everything below; the watched thread is only ever stopped by the holder */
static struct {
    Handle thread;
    u64 began;      /* 0: nothing is being watched */
    u64 code, code_size;
    u32 looks;
    look_t look[WATCH_LOOKS];
} watch;
static atomic_bool watch_started, watch_stop;

/* Between the two calls of svcSetThreadActivity the logic may hold any lock of the program: only system calls here. */
static void Look(look_t *look) {
    static ThreadContext at;
    MemoryInfo stack;
    u32 page;
    look->count = 0;
    if (R_FAILED(svcSetThreadActivity(watch.thread, ThreadActivity_Paused))) return;
    if (R_SUCCEEDED(svcGetThreadContext3(&at, watch.thread))) {
        u64 const first[2] = { at.pc.x, at.lr };
        for (int i = 0; i < 2; i++)
            if (first[i] - watch.code < watch.code_size) look->at[look->count++] = (u32)(first[i] - watch.code);
        if (!(at.sp & 7) && R_SUCCEEDED(svcQueryMemory(&stack, &page, at.sp)) && (stack.perm & Perm_R)) {
            u64 const *word = (u64 const *)at.sp, *top = (u64 const *)(stack.addr + stack.size);
            if (top - word > WATCH_STACK) top = word + WATCH_STACK;
            for (; word < top && look->count < WATCH_PLACES; word++)
                if (*word - watch.code < watch.code_size && !(*word & 3)) look->at[look->count++] = (u32)(*word - watch.code);
        }
    }
    svcSetThreadActivity(watch.thread, ThreadActivity_Runnable);
}

static void *Watch(void *unused) {
    (void)unused;
    while (!atomic_load(&watch_stop)) {
        svcSleepThread(15000000);
        mutexLock(&watch_lock);
        if (watch.began && watch.looks < WATCH_LOOKS && armTicksToNs(armGetSystemTick() - watch.began) > WATCH_MS * 1000000ull)
            Look(&watch.look[watch.looks++]);
        mutexUnlock(&watch_lock);
    }
    return NULL;
}

void NX_StopWatch(void) { atomic_store(&watch_stop, true); }

void Sys_WatchBegin(void) {
    if (!atomic_exchange(&watch_started, true)) {
        pthread_t thread;
        MemoryInfo code;
        u32 page;
        bool const allowed = envIsSyscallHinted(0x32) && envIsSyscallHinted(0x33); /* a refused call ends the program */
        if (allowed && R_SUCCEEDED(svcQueryMemory(&code, &page, (u64)&Watch))) watch.code = code.addr, watch.code_size = code.size;
        if (!watch.code_size || NX_StartThread(&thread, 1u << 16, Watch, NULL)) watch.code_size = 0, fprintf(stderr, "[nx] nothing watches the logic\n");
        else pthread_detach(thread);
    }
    if (!watch.code_size) return;
    mutexLock(&watch_lock);
    watch.thread = threadGetCurHandle(), watch.looks = 0, watch.began = armGetSystemTick();
    mutexUnlock(&watch_lock);
}

void Sys_WatchEnd(bool tell) {
    if (!watch.code_size) return;
    mutexLock(&watch_lock);
    watch.began = 0;
    mutexUnlock(&watch_lock);
    for (u32 i = 0; tell && i < watch.looks; i++) {
        char line[WATCH_PLACES * 9 + 32];
        int used = snprintf(line, sizeof(line), "[where]");
        for (u32 k = 0; k < watch.look[i].count; k++)
            used += snprintf(line + used, sizeof(line) - used, " %x", (unsigned)watch.look[i].at[k]);
        fprintf(stderr, "%s\n", line);
    }
}
