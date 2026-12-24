#ifndef SYS_LOCK_H
#define SYS_LOCK_H

/* Recursive mutex for state the local server thread and the client thread share (docs/architecture/threads.md).
 * Header-only on purpose: the engine, the renderer, the game and the menu library each link their own copy of
 * common/mpq.c, and an archive one of them opened is read through another's copy, so the lock lives in the shared
 * struct and every copy must lock it the same way. SYS_MUTEX_INIT initialises it statically: no init order, no
 * destroy. Recursion is counted per thread, so a locked FS_ReadFile may call FS_OpenFile. */

#include <stdatomic.h>
#include <stdint.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
/* Drop 16-bit <minwindef.h> empty macros so later files in a Windows unity shard can name locals `near`/`far`. */
#undef far
#undef near
/* CI's MinGW build of the tools (tools/tool_common.h includes mpq.c after common.h) saw windows.h without these two
 * declared, as if _WIN32_WINNT were below Vista; every Windows the game runs on has them. These are windows.h's own
 * prototypes, so declaring them again is harmless where it did declare them. */
WINBASEAPI VOID WINAPI AcquireSRWLockExclusive(PSRWLOCK SRWLock);
WINBASEAPI VOID WINAPI ReleaseSRWLockExclusive(PSRWLOCK SRWLock);
typedef SRWLOCK sysNativeLock_t;
#define SYS_NATIVE_LOCK_INIT SRWLOCK_INIT
static inline uintptr_t Sys_ThreadId(void) { return (uintptr_t)GetCurrentThreadId() + 1; }
static inline void Sys_NativeLock(sysNativeLock_t *lock) { AcquireSRWLockExclusive(lock); }
static inline void Sys_NativeUnlock(sysNativeLock_t *lock) { ReleaseSRWLockExclusive(lock); }
#else
#include <pthread.h>
typedef pthread_mutex_t sysNativeLock_t;
#define SYS_NATIVE_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline uintptr_t Sys_ThreadId(void) { return (uintptr_t)pthread_self(); }
static inline void Sys_NativeLock(sysNativeLock_t *lock) { pthread_mutex_lock(lock); }
static inline void Sys_NativeUnlock(sysNativeLock_t *lock) { pthread_mutex_unlock(lock); }
#endif

/* owner is the holding thread's id (0 when free); only the holder reads its own id back, so relaxed order does. */
typedef struct {
    sysNativeLock_t native;
    _Atomic uintptr_t owner;
    uint32_t depth;
} sysMutex_t;

#define SYS_MUTEX_INIT { SYS_NATIVE_LOCK_INIT, 0, 0 }

static inline void Sys_MutexLock(sysMutex_t *mutex) {
    uintptr_t const self = Sys_ThreadId();
    if (atomic_load_explicit(&mutex->owner, memory_order_relaxed) == self) {
        mutex->depth++;
        return;
    }
    Sys_NativeLock(&mutex->native);
    atomic_store_explicit(&mutex->owner, self, memory_order_relaxed);
    mutex->depth = 1;
}

static inline void Sys_MutexUnlock(sysMutex_t *mutex) {
    if (--mutex->depth) return;
    atomic_store_explicit(&mutex->owner, 0, memory_order_relaxed);
    Sys_NativeUnlock(&mutex->native);
}

#endif
