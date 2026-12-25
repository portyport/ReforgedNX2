/* Threads, locks, atomics and time of SDL's interface. */
#include "nx.h"
#include <time.h>

#define NX_THREADS 128 // threads alive at once that the program's end can wait for

struct SDL_mutex { pthread_mutex_t lock; };
struct SDL_cond { pthread_cond_t cond; };
struct SDL_semaphore { Semaphore sem; };
struct SDL_Thread { pthread_t id; SDL_ThreadFunction run; void *arg; };

typedef struct { void *(*run)(void *); void *arg; } threadStart_t;

int __real_pthread_create(pthread_t *out, pthread_attr_t const *attr, void *(*run)(void *), void *arg);

static Mutex thread_lock;
static Handle thread_handles[NX_THREADS];

static void Remember(Handle from, Handle to) {
    mutexLock(&thread_lock);
    for (int i = 0; i < NX_THREADS; i++)
        if (thread_handles[i] == from) { thread_handles[i] = to; break; }
    mutexUnlock(&thread_lock);
}

/* Horizon keeps a new thread on the default core. Every core of the program may run it here, as on other systems. */
static void AllowEveryCore(void) {
    static u64 cores;
    if (!cores) svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    if (cores) svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, (u32)cores);
}

static void *ThreadMain(void *arg) {
    threadStart_t const start = *(threadStart_t *)arg;
    Handle const self = threadGetCurHandle();
    free(arg);
    AllowEveryCore();
    Remember(INVALID_HANDLE, self);
    void *const result = start.run(start.arg);
    Remember(self, INVALID_HANDLE);
    return result;
}

static int StartWith(pthread_t *out, pthread_attr_t const *attr, void *(*run)(void *), void *arg) {
    threadStart_t *start = malloc(sizeof(*start));
    if (!start) return ENOMEM;
    *start = (threadStart_t){ run, arg };
    int const failed = __real_pthread_create(out, attr, ThreadMain, start);
    if (failed) free(start), fprintf(stderr, "[nx] thread creation failed: %d\n", failed);
    return failed;
}

int NX_StartThread(pthread_t *out, size_t stack, void *(*run)(void *), void *arg) {
    pthread_attr_t attr;
    int failed = pthread_attr_init(&attr);
    if (failed) return failed;
    failed = pthread_attr_setstacksize(&attr, stack);
    if (!failed) failed = StartWith(out, &attr, run, arg);
    pthread_attr_destroy(&attr);
    return failed;
}

/* Every pthread_create in the program comes here, FFmpeg's too. */
int __wrap_pthread_create(pthread_t *out, pthread_attr_t const *attr, void *(*run)(void *), void *arg) {
    return attr ? StartWith(out, attr, run, arg) : NX_StartThread(out, 1u << 20, run, arg);
}

void NX_LeaveThread(void) {
    Remember(threadGetCurHandle(), INVALID_HANDLE);
    pthread_exit(NULL);
}

/* The program that started this one goes on in the same process, with the same memory. A thread's stack is taken out of
 * that memory until the thread has ended, and libounce gives back only such at the program's end: a thread that was
 * paused instead left a hole, and the homebrew menu ended in it each time the game was closed. */
int NX_WaitForThreads(int but, int ms) {
    NX_StopWatch();
    for (int left;; ms -= 10) {
        left = -but;
        mutexLock(&thread_lock);
        for (int i = 0; i < NX_THREADS; i++) left += thread_handles[i] != INVALID_HANDLE;
        mutexUnlock(&thread_lock);
        if (left <= 0 || ms <= 0) return left;
        svcSleepThread(10000000);
    }
}

static void *RunSDLThread(void *arg) {
    SDL_Thread *thread = arg;
    return (void *)(intptr_t)thread->run(thread->arg);
}

#undef SDL_CreateThread
SDL_Thread *SDL_CreateThread(SDL_ThreadFunction run, char const *name, void *arg) {
    SDL_Thread *thread = malloc(sizeof(*thread));
    (void)name;
    if (!thread) return NULL;
    thread->run = run, thread->arg = arg;
    if (!NX_StartThread(&thread->id, NX_THREAD_STACK, RunSDLThread, thread)) return thread;
    free(thread);
    SDL_SetError("the system refused a thread");
    return NULL;
}

void SDL_WaitThread(SDL_Thread *thread, int *status) {
    void *result = NULL;
    if (!thread) return;
    pthread_join(thread->id, &result);
    if (status) *status = (int)(intptr_t)result;
    free(thread);
}

void SDL_DetachThread(SDL_Thread *thread) { if (thread) pthread_detach(thread->id); /* it still reads the block */ }

SDL_mutex *SDL_CreateMutex(void) {
    pthread_mutexattr_t attr;
    SDL_mutex *mutex = calloc(1, sizeof(*mutex));
    if (!mutex) return NULL;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&mutex->lock, &attr);
    pthread_mutexattr_destroy(&attr);
    return mutex;
}
void SDL_DestroyMutex(SDL_mutex *mutex) { if (mutex) pthread_mutex_destroy(&mutex->lock), free(mutex); }
int SDL_LockMutex(SDL_mutex *mutex) { return mutex ? pthread_mutex_lock(&mutex->lock) : 0; }
int SDL_UnlockMutex(SDL_mutex *mutex) { return mutex ? pthread_mutex_unlock(&mutex->lock) : 0; }

SDL_cond *SDL_CreateCond(void) {
    SDL_cond *cond = calloc(1, sizeof(*cond));
    if (cond) pthread_cond_init(&cond->cond, NULL);
    return cond;
}
void SDL_DestroyCond(SDL_cond *cond) { if (cond) pthread_cond_destroy(&cond->cond), free(cond); }
int SDL_CondSignal(SDL_cond *cond) { return pthread_cond_signal(&cond->cond); }
int SDL_CondBroadcast(SDL_cond *cond) { return pthread_cond_broadcast(&cond->cond); }
int SDL_CondWait(SDL_cond *cond, SDL_mutex *mutex) { return pthread_cond_wait(&cond->cond, &mutex->lock); }
int SDL_CondWaitTimeout(SDL_cond *cond, SDL_mutex *mutex, Uint32 ms) {
    struct timespec until;
    if (ms == SDL_MUTEX_MAXWAIT) return SDL_CondWait(cond, mutex);
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ms / 1000, until.tv_nsec += (long)(ms % 1000) * 1000000l;
    if (until.tv_nsec >= 1000000000l) until.tv_sec++, until.tv_nsec -= 1000000000l;
    int const result = pthread_cond_timedwait(&cond->cond, &mutex->lock, &until);
    return result == ETIMEDOUT ? SDL_MUTEX_TIMEDOUT : result ? -1 : 0;
}

SDL_sem *SDL_CreateSemaphore(Uint32 value) {
    SDL_sem *sem = calloc(1, sizeof(*sem));
    if (sem) semaphoreInit(&sem->sem, value);
    return sem;
}
void SDL_DestroySemaphore(SDL_sem *sem) { free(sem); }
int SDL_SemPost(SDL_sem *sem) { semaphoreSignal(&sem->sem); return 0; }
int SDL_SemWait(SDL_sem *sem) { semaphoreWait(&sem->sem); return 0; }
int SDL_SemTryWait(SDL_sem *sem) { return semaphoreTryWait(&sem->sem) ? 0 : SDL_MUTEX_TIMEDOUT; }

int SDL_AtomicSet(SDL_atomic_t *a, int v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
int SDL_AtomicGet(SDL_atomic_t *a) { return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST); }
int SDL_AtomicAdd(SDL_atomic_t *a, int v) { return __atomic_fetch_add(&a->value, v, __ATOMIC_SEQ_CST); }
SDL_bool SDL_AtomicCAS(SDL_atomic_t *a, int old, int v) {
    return __atomic_compare_exchange_n(&a->value, &old, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? SDL_TRUE : SDL_FALSE;
}
void SDL_AtomicLock(SDL_SpinLock *lock) {
    for (int spins = 0; __atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE); spins++)
        if (spins > 64) svcSleepThread(spins > 256 ? 50000 : 0);
}
void SDL_AtomicUnlock(SDL_SpinLock *lock) { __atomic_store_n(lock, 0, __ATOMIC_RELEASE); }

/* libounce's system tick; the counter register CNTVCT_EL0 ends the program on this console (port/switch2/build.py). */
Uint64 SDL_GetPerformanceCounter(void) { return armGetSystemTick(); }
Uint64 SDL_GetPerformanceFrequency(void) { return armGetSystemTickFreq(); }
Uint32 SDL_GetTicks(void) {
    static atomic_ullong first;
    unsigned long long const now = armTicksToNs(armGetSystemTick()) / 1000000u;
    unsigned long long none = 0;
    if (!atomic_load(&first)) atomic_compare_exchange_strong(&first, &none, now);
    return (Uint32)(now - atomic_load(&first));
}
void SDL_Delay(Uint32 ms) { svcSleepThread((s64)ms * 1000000); }

/* The processor time this thread has had (common/common.h). */
double Sys_ThreadMs(void) {
    u64 ticks;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, TickCountInfo_Total))) return -1.0;
    return (double)armTicksToNs(ticks) / 1e6;
}
