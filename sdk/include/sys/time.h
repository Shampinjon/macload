#ifndef _MACLOAD_SYS_TIME_H
#define _MACLOAD_SYS_TIME_H
#include <sys/types.h>
typedef int suseconds_t;
struct timeval { time_t tv_sec; suseconds_t tv_usec; };
int gettimeofday(struct timeval *, void *);
#endif
