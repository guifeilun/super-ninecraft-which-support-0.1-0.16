#include "android_sysconf.h"

#ifdef _WIN32
#include <windows.h>
#include <stdlib.h>

/* The engine sizes its WorkerPool from _SC_NPROCESSORS_ONLN (gnustl's
   hardware_concurrency).  Measured on this port: 20 explosions in one tick take
   3.6 s with one worker, 8.5 s with two, 7.5 s with three and 7.8-9.9 s with
   seven, and the steady frame degrades from 16.7 ms to 19.3 ms as the pool
   grows.  Parallel builders therefore convoy on shared state here rather than
   helping, so the default stays at the historical single-worker value and the
   count is only overridable for experiments. */
static long cpu_count(void) {
    static long n;
    if (!n) {
        const char *e = getenv("NINE_NCPU");
        n = 2;
        if (e && atoi(e) > 0) n = atoi(e);
    }
    return n;
}
#endif

long android_sysconf(int name) {
    if (name == ANDROID_SC_PAGESIZE || name == ANDROID_SC_PAGE_SIZE) {
        return 4096;
    } else if (name == ANDROID_SC_NPROCESSORS_ONLN || name == ANDROID_SC_NPROCESSORS_CONF) {
#ifdef _WIN32
        return cpu_count();
#else
        return 2;
#endif
    }
    return -1;
}