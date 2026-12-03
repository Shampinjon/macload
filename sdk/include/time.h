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
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long tm_gmtoff;          /* поля Apple/BSD, которых нет в Windows */
    char *tm_zone;
};
time_t  time(time_t *);
struct tm *gmtime(const time_t *);
struct tm *gmtime_r(const time_t *, struct tm *);
struct tm *localtime(const time_t *);
struct tm *localtime_r(const time_t *, struct tm *);
time_t  timegm(struct tm *);
time_t  mktime(struct tm *);
size_t  strftime(char *, size_t, const char *, const struct tm *);
char   *strptime(const char *, const char *, struct tm *);
clock_t clock(void);
int     clock_gettime(clockid_t, struct timespec *);
int     nanosleep(const struct timespec *, struct timespec *);
#endif
