#ifndef _MACLOAD_TIME_H
#define _MACLOAD_TIME_H
#include <sys/types.h>
typedef unsigned long clock_t;
#define CLOCKS_PER_SEC 1000000
time_t  time(time_t *);
clock_t clock(void);
#endif
