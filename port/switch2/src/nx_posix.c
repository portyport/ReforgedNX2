/* POSIX calls that Horizon's C library lacks or that behave differently on the SD card.
 *
 * A folder cannot be opened as a file there, so a folder's descriptor is a number of ours that stands for its path, and
 * the ...at calls join paths. The engine opens folders this way to keep maps' files inside their own folder. */
#include "nx.h"
#include <dirent.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <stdarg.h>
#include <time.h>

#define FOLDER_FIRST 0x4000 // descriptors from here on are folders; the C library's stay below 1024
#define FOLDERS 64
#define NX_PATH 1024

FILE *__real_fopen(char const *path, char const *mode);
int __real_open(char const *path, int flags, ...);
int __real_close(int fd);
int __real_fstat(int fd, struct stat *st);
int __real_fsync(int fd);
int __real_rename(char const *from, char const *to);

static Mutex folder_lock;
static char *folders[FOLDERS];

static int OpenFolder(char const *path) {
    struct stat st;
    int fd = -1;
    if (stat(path, &st)) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    mutexLock(&folder_lock);
    for (int i = 0; i < FOLDERS && fd < 0; i++) if (!folders[i]) folders[i] = strdup(path), fd = FOLDER_FIRST + i;
    mutexUnlock(&folder_lock);
    if (fd < 0) errno = EMFILE;
    return fd;
}

static bool FolderPath(int fd, char const *name, char out[NX_PATH]) {
    bool good = false;
    if (fd == AT_FDCWD || *name == '/' || strchr(name, ':')) return snprintf(out, NX_PATH, "%s", name) < NX_PATH;
    if (fd < FOLDER_FIRST || fd >= FOLDER_FIRST + FOLDERS) { errno = EBADF; return false; }
    mutexLock(&folder_lock);
    char const *const base = folders[fd - FOLDER_FIRST];
    if (base) good = snprintf(out, NX_PATH, !*name || !strcmp(name, ".") ? "%s" : "%s/%s", base, name) < NX_PATH;
    mutexUnlock(&folder_lock);
    if (!good) errno = base ? ENAMETOOLONG : EBADF;
    return good;
}

int __wrap_open(char const *path, int flags, ...) {
    int mode = 0666;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    if (flags & O_DIRECTORY) return OpenFolder(path);
    return __real_open(path, flags & ~(O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK), mode);
}
int openat(int dir, char const *name, int flags, ...) {
    char path[NX_PATH];
    int mode = 0666;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    return FolderPath(dir, name, path) ? __wrap_open(path, flags, mode) : -1;
}
int __wrap_close(int fd) {
    if (fd < FOLDER_FIRST) return __real_close(fd);
    if (fd >= FOLDER_FIRST + FOLDERS) { errno = EBADF; return -1; }
    mutexLock(&folder_lock);
    bool const was_open = folders[fd - FOLDER_FIRST] != NULL;
    free(folders[fd - FOLDER_FIRST]), folders[fd - FOLDER_FIRST] = NULL;
    mutexUnlock(&folder_lock);
    if (!was_open) errno = EBADF;
    return was_open ? 0 : -1;
}
int __wrap_fstat(int fd, struct stat *st) {
    char path[NX_PATH];
    if (fd < FOLDER_FIRST) return __real_fstat(fd, st);
    return FolderPath(fd, "", path) ? stat(path, st) : -1;
}
int __wrap_fsync(int fd) { return fd < FOLDER_FIRST ? __real_fsync(fd) : 0; }

/* The C library reads 1 KiB at a time, and each read is a call to the system's file server. */
FILE *__wrap_fopen(char const *path, char const *mode) {
    FILE *const file = __real_fopen(path, mode);
    if (file && *mode == 'r') setvbuf(file, NULL, _IOFBF, 16384);
    return file;
}

DIR *fdopendir(int fd) { /* takes the descriptor over, as closedir closes it elsewhere */
    char path[NX_PATH];
    if (!FolderPath(fd, "", path)) return NULL;
    DIR *const dir = opendir(path);
    if (dir) __wrap_close(fd);
    return dir;
}
int fstatat(int dir, char const *name, struct stat *st, int flags) {
    char path[NX_PATH];
    (void)flags; /* the card's file system has no links */
    return FolderPath(dir, name, path) ? stat(path, st) : -1;
}
int mkdirat(int dir, char const *name, mode_t mode) {
    char path[NX_PATH];
    return FolderPath(dir, name, path) ? mkdir(path, mode) : -1;
}
int unlinkat(int dir, char const *name, int flags) {
    char path[NX_PATH];
    if (!FolderPath(dir, name, path)) return -1;
    return flags & AT_REMOVEDIR ? rmdir(path) : unlink(path);
}

/* The card's rename refuses a name that is taken, where POSIX replaces that file. The old file steps aside first, so a
 * save whose replacement fails is put back. */
int __wrap_rename(char const *from, char const *to) {
    struct stat st;
    char aside[NX_PATH];
    if (!__real_rename(from, to)) return 0;
    int const why = errno;
    if (stat(from, &st) || stat(to, &st) || S_ISDIR(st.st_mode) || !strcasecmp(from, to) ||
        snprintf(aside, sizeof(aside), "%s.replaced", to) >= (int)sizeof(aside)) { errno = why; return -1; }
    unlink(aside);
    if (__real_rename(to, aside)) return -1;
    if (__real_rename(from, to)) {
        int const failed = errno;
        __real_rename(aside, to);
        errno = failed;
        return -1;
    }
    unlink(aside);
    return 0;
}
int renameat(int from_dir, char const *from, int to_dir, char const *to) {
    char a[NX_PATH], b[NX_PATH];
    return FolderPath(from_dir, from, a) && FolderPath(to_dir, to, b) ? __wrap_rename(a, b) : -1;
}

ssize_t pread(int fd, void *out, size_t size, off_t offset) {
    static Mutex lock;
    mutexLock(&lock);
    off_t const before = lseek(fd, 0, SEEK_CUR);
    ssize_t const got = before < 0 || lseek(fd, offset, SEEK_SET) < 0 ? -1 : read(fd, out, size);
    if (before >= 0) lseek(fd, before, SEEK_SET);
    mutexUnlock(&lock);
    return got;
}
int flock(int fd, int how) { (void)fd, (void)how; return 0; } /* one program at a time uses the folder */
int getentropy(void *out, size_t size) { randomGet(out, size); return 0; }
pid_t getppid(void) { return 1; }
FILE *popen(char const *command, char const *mode) { (void)command, (void)mode; errno = ENOSYS; return NULL; }
int pclose(FILE *pipe) { (void)pipe; return -1; }
int timespec_get(struct timespec *now, int base) { return base == TIME_UTC && !clock_gettime(CLOCK_REALTIME, now) ? base : 0; }
