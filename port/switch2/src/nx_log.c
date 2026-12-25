/* The log. A line goes to the card on a thread of its own: a card may take a tenth of a second for one, and the thread
 * that draws used to wait for it. The program's end, or the error that ends it, comes after what was written before. */
#include "nx.h"
#include <sys/iosupport.h>

#define LOG_ROOM (256u << 10) // bytes not on the card yet; loading a map writes some 30 KB in a second

static struct {
    Mutex lock;
    CondVar more, less;
    pthread_t thread;
    char text[LOG_ROOM];
    size_t at, count;
    int file;
    bool open, ending;
} out;

static void *WriteLog(void *unused) {
    (void)unused;
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x30); /* below the game */
    mutexLock(&out.lock);
    for (;;) {
        while (!out.count && !out.ending) condvarWait(&out.more, &out.lock);
        if (!out.count) break;
        size_t const at = out.at, take = out.count < LOG_ROOM - at ? out.count : LOG_ROOM - at;
        mutexUnlock(&out.lock); /* nobody writes over what is not counted off yet */
        if (write(out.file, out.text + at, take) < 0) { /* a full card: the game goes on without a log */ }
        mutexLock(&out.lock);
        out.at = (at + take) % LOG_ROOM, out.count -= take;
        condvarWakeAll(&out.less);
    }
    mutexUnlock(&out.lock);
    return NULL;
}

static ssize_t TakeText(struct _reent *r, void *fd, char const *text, size_t size) {
    (void)r, (void)fd;
    mutexLock(&out.lock);
    for (size_t done = 0; done < size && out.open;) {
        while (out.count == LOG_ROOM && out.open) condvarWait(&out.less, &out.lock);
        size_t const end = (out.at + out.count) % LOG_ROOM;
        size_t take = size - done;
        if (take > LOG_ROOM - out.count) take = LOG_ROOM - out.count;
        if (take > LOG_ROOM - end) take = LOG_ROOM - end;
        memcpy(out.text + end, text + done, take);
        out.count += take, done += take;
        condvarWakeAll(&out.more);
    }
    mutexUnlock(&out.lock);
    return (ssize_t)size;
}

static int OpenText(struct _reent *r, void *fd, char const *path, int flags, int mode) { (void)r, (void)path, (void)flags, (void)mode; *(int *)fd = 1; return 0; }
static int CloseText(struct _reent *r, void *fd) { (void)r, (void)fd; return 0; }
static devoptab_t const device = { .name = "log", .structSize = sizeof(int), .open_r = OpenText, .close_r = CloseText, .write_r = TakeText };

bool NX_OpenLog(char const *path) {
    out.file = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out.file < 0) return false;
    out.open = true, out.ending = false, out.at = out.count = 0;
    if (AddDevice(&device) >= 0 && !NX_StartThread(&out.thread, 1u << 16, WriteLog, NULL)) return true;
    out.open = false, close(out.file);
    return false;
}

/* All of it is on the card after this. */
void NX_CloseLog(void) {
    if (!out.open) return;
    mutexLock(&out.lock);
    out.ending = true;
    condvarWakeAll(&out.more);
    mutexUnlock(&out.lock);
    pthread_join(out.thread, NULL);
    mutexLock(&out.lock);
    out.open = false;
    condvarWakeAll(&out.less);
    mutexUnlock(&out.lock);
    close(out.file);
}
