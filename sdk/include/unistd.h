#ifndef _MACLOAD_UNISTD_H
#define _MACLOAD_UNISTD_H
#include <sys/types.h>
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
ssize_t read(int, void *, size_t);
ssize_t write(int, const void *, size_t);
int     close(int);
off_t   lseek(int, off_t, int);
int     unlink(const char *);
int     access(const char *, int);
int     isatty(int);
pid_t   getpid(void);
unsigned sleep(unsigned);
int     usleep(unsigned);
void    _exit(int) __attribute__((noreturn));
long    sysconf(int);
long    pathconf(const char *, int);
int     rmdir(const char *);
int     chdir(const char *);
char   *getcwd(char *, size_t);
ssize_t readlink(const char *, char *, size_t);
uid_t   getuid(void);
uid_t   geteuid(void);
gid_t   getgid(void);
gid_t   getegid(void);
char   *getlogin(void);
#define _PC_NAME_MAX 4
#define _PC_PATH_MAX 5
#define _SC_PAGESIZE          29
#define _SC_NPROCESSORS_CONF  57
#define _SC_NPROCESSORS_ONLN  58
#endif
