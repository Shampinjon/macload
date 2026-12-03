#ifndef _MACLOAD_SYS_RESOURCE_H
#define _MACLOAD_SYS_RESOURCE_H
typedef unsigned long long rlim_t;
struct rlimit { rlim_t rlim_cur, rlim_max; };
#define RLIMIT_NOFILE 8
int getrlimit(int, struct rlimit *);
#endif
