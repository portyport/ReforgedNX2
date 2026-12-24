// Gives GCC's UndefinedBehaviorSanitizer the per-process report file its log_path asks for (docs/sanitizers.md).
//
// GCC links ASan and UBSan as two runtimes, libasan.so and libubsan.so, each with its own report file. UBSan sets
// its file at its first report through __sanitizer_set_report_path, which binds to libasan's copy: ASan's reports
// then go to UBSan's log_path and UBSan's own stay on stderr, where parallel test programs interleave them (#2116).
// Clang has one runtime and no libubsan.so, so nothing here runs. libshared is in every program, so its constructor
// reaches each sanitized process before its first report.
#if defined(__SANITIZE_ADDRESS__) && defined(__linux__) && !defined(__clang__)
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BZ_UBSAN_LOG_SUFFIX ".runtime-error" // after log_path: libasan's copy writes <log_path>.<pid> itself

/* HACK: libubsan's own copy of the report path is reachable only through dlsym on libubsan itself; the ordinary
 * call binds to libasan's. Its file is <log_path>.runtime-error.<pid>, since after UBSan's first report ASan writes
 * <log_path>.<pid>, and two runtimes opening one file would overwrite each other. */
__attribute__((constructor)) static void sanitizer_ubsan_log(void) {
    const char *opts = getenv("UBSAN_OPTIONS"), *val = opts ? strstr(opts, "log_path=") : NULL;
    char path[4096];
    void *ubsan, (*set)(const char *);
    if (!val)
        return;
    val += strlen("log_path=");
    if (snprintf(path, sizeof(path), "%.*s%s", (int)strcspn(val, ": ,\t"), val, BZ_UBSAN_LOG_SUFFIX) >= (int)sizeof(path))
        return (void)fprintf(stderr, "sanitizer_logs: UBSAN_OPTIONS log_path too long; UBSan reports stay on stderr\n");
    if (!(ubsan = dlopen("libubsan.so.1", RTLD_LAZY | RTLD_NOLOAD)))
        return;  // UBSan is not a library of its own here (Clang, or no -fsanitize=undefined)
    if ((set = (void (*)(const char *))dlsym(ubsan, "__sanitizer_set_report_path")))
        set(path);
    else
        fprintf(stderr, "sanitizer_logs: libubsan has no __sanitizer_set_report_path; UBSan reports stay on stderr\n");
    dlclose(ubsan);
}
#endif
