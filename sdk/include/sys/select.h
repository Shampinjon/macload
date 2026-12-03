#ifndef _MACLOAD_SYS_SELECT_H
#define _MACLOAD_SYS_SELECT_H
#include <sys/time.h>
#define FD_SETSIZE 1024
typedef struct fd_set { int fds_bits[32]; } fd_set;
#define FD_ZERO(s)  __builtin_memset((s), 0, sizeof(fd_set))
#define FD_SET(n, s)   ((s)->fds_bits[(n) / 32] |= (1 << ((n) % 32)))
#define FD_CLR(n, s)   ((s)->fds_bits[(n) / 32] &= ~(1 << ((n) % 32)))
#define FD_ISSET(n, s) (((s)->fds_bits[(n) / 32] >> ((n) % 32)) & 1)
int select(int, fd_set *, fd_set *, fd_set *, struct timeval *) __asm("_select$1050");
#endif
