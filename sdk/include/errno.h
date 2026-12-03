#ifndef _MACLOAD_ERRNO_H
#define _MACLOAD_ERRNO_H
extern int *__error(void);
#define errno (*__error())
#define EPERM   1
#define ENOENT  2
#define EIO     5
#define EBADF   9
#define EDEADLK 11
#define ENOMEM  12
#define EACCES  13
#define EEXIST  17
#define EINVAL  22
#define ERANGE  34
#define EAGAIN  35
#define ENOTEMPTY 66
#endif
