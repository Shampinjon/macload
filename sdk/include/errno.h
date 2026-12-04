#ifndef _MACLOAD_ERRNO_H
#define _MACLOAD_ERRNO_H
extern int *__error(void);
#define errno (*__error())
#define EPERM   1
#define ENOENT  2
#define ECHILD 10
#define ESRCH   3
#define EIO     5
#define EBADF   9
#define EDEADLK 11
#define ENOMEM  12
#define EACCES  13
#define EBUSY   16
#define EEXIST  17
#define ENOTDIR 20
#define EINVAL  22
#define ERANGE  34
#define EAGAIN  35
#define ENOTEMPTY 66
#define ETIMEDOUT 60
#define EINTR 4
#define EISDIR 21
#define ENOTTY 25
#define EPIPE 32
#define EILSEQ 92
#define E2BIG 7
#define EINPROGRESS 36
#define ECONNREFUSED 61
#define EADDRINUSE 48
#endif
