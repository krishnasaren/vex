
/* VEX Runtime — Wall-clock time and sleeping */

#include "../include/vex_rt.h"

#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>

static uint64_t time_to_ns(const struct timespec *ts)
{
    if (ts->tv_sec < 0 || ts->tv_nsec < 0 ||
        ts->tv_nsec >= 1000000000L)
        vex_panic("invalid system clock value",
                  sizeof("invalid system clock value") - 1,
                  __FILE__, __LINE__);

    uint64_t seconds = (uint64_t)ts->tv_sec;

    if (seconds > (UINT64_MAX - (uint64_t)ts->tv_nsec) /
                  UINT64_C(1000000000))
        vex_panic_overflow(__FILE__, __LINE__);

    return seconds * UINT64_C(1000000000) +
           (uint64_t)ts->tv_nsec;
}

uint64_t vex_time_now_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        vex_panic("clock_gettime failed",
                  sizeof("clock_gettime failed") - 1,
                  __FILE__, __LINE__);

    return time_to_ns(&ts);
}

uint64_t vex_time_now_ms(void)
{
    return vex_time_now_ns() / UINT64_C(1000000);
}

void vex_time_sleep_ms(uint64_t ms)
{
    vex_thread_sleep_ms(ms);
}

void vex_time_sleep_ns(uint64_t ns)
{
    uint64_t seconds = ns / UINT64_C(1000000000);
    uint64_t nanoseconds = ns % UINT64_C(1000000000);

    struct timespec request;

    request.tv_sec = (time_t)seconds;
    request.tv_nsec = (long)nanoseconds;

    if (request.tv_sec < 0 || (uint64_t)request.tv_sec != seconds)
        vex_panic_overflow(__FILE__, __LINE__);

    while (nanosleep(&request, &request) != 0) {
        if (errno == EINTR)
            continue;

        vex_panic("nanosleep failed",
                  sizeof("nanosleep failed") - 1,
                  __FILE__, __LINE__);
    }
}
