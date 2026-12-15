// iOS 9 has no clock_gettime/CLOCK_* (added in iOS 10). Prepended to libc++'s chrono.cpp.
#if defined(__APPLE__)
#include <stdint.h>
#include <time.h>
#include <sys/time.h>
#include <mach/mach_time.h>
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 6
#define CLOCK_MONOTONIC_RAW 4
#define CLOCK_UPTIME_RAW 8
static inline int clock_gettime(int id, struct timespec *tp) {
    if (id == CLOCK_REALTIME) {
        struct timeval tv;
        if (gettimeofday(&tv, 0) != 0) return -1;
        tp->tv_sec = tv.tv_sec;
        tp->tv_nsec = (long)tv.tv_usec * 1000;
        return 0;
    }
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    uint64_t t = mach_absolute_time() * tb.numer / tb.denom;
    tp->tv_sec = (time_t)(t / 1000000000ull);
    tp->tv_nsec = (long)(t % 1000000000ull);
    return 0;
}
#endif
#endif
