#ifndef _MACLOAD_TIME_H
#define _MACLOAD_TIME_H
#include <sys/types.h>
typedef unsigned long clock_t;
#define CLOCKS_PER_SEC 1000000
struct timespec { time_t tv_sec; long tv_nsec; };
typedef int clockid_t;
#define CLOCK_REALTIME       0
#define CLOCK_MONOTONIC_RAW  4
#define CLOCK_MONOTONIC      6
#define CLOCK_UPTIME_RAW     8
time_t  time(time_t *);
clock_t clock(void);
int     clock_gettime(clockid_t, struct timespec *);
int     nanosleep(const struct timespec *, struct timespec *);
#endif
