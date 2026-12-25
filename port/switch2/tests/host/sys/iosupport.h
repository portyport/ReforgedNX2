/* As much of devkitPro's sys/iosupport.h as nx_log.c needs to run on a PC. */
#pragma once
#include <sys/types.h>
struct _reent;
typedef struct {
    char const *name;
    size_t structSize;
    int (*open_r)(struct _reent *, void *, char const *, int, int);
    int (*close_r)(struct _reent *, void *);
    ssize_t (*write_r)(struct _reent *, void *, char const *, size_t);
} devoptab_t;
int AddDevice(devoptab_t const *device);
