#ifndef _MACLOAD_SYS_WAIT_H
#define _MACLOAD_SYS_WAIT_H
#include <sys/types.h>
#define WNOHANG    1
#define WUNTRACED  2
#define _WSTATUS(x)   ((x) & 0177)
#define WIFEXITED(x)   (_WSTATUS(x) == 0)
#define WEXITSTATUS(x) (((x) >> 8) & 0xff)
#define WIFSIGNALED(x) (_WSTATUS(x) != 0177 && _WSTATUS(x) != 0)
#define WTERMSIG(x)    (_WSTATUS(x))
#define WIFSTOPPED(x)  (_WSTATUS(x) == 0177)
pid_t wait(int *);
pid_t waitpid(pid_t, int *, int);
struct rusage;
pid_t wait3(int *, int, struct rusage *);
pid_t wait4(pid_t, int *, int, struct rusage *);
#endif
