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
int     getopt(int, char * const [], const char *);
extern char *optarg;
extern int optind, opterr, optopt, optreset;
int     link(const char *, const char *);
int     symlink(const char *, const char *);
int     access(const char *, int);
int     isatty(int);
pid_t   getpid(void);
unsigned sleep(unsigned);
int     usleep(unsigned);
unsigned alarm(unsigned);
int     pause(void);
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
pid_t   fork(void);
pid_t   vfork(void);
pid_t   getppid(void);
pid_t   getpgrp(void);
pid_t   setsid(void);
int     setpgid(pid_t, pid_t);
int     execve(const char *, char *const [], char *const []);
int     execv(const char *, char *const []);
int     execvp(const char *, char *const []);
int     execl(const char *, const char *, ...);
int     execlp(const char *, const char *, ...);
int     execle(const char *, const char *, ...);
int     pipe(int [2]);
int     unlinkat(int, const char *, int);
int     renameat(int, const char *, int, const char *);
int     fchdir(int);
int     dup(int);
int     dup2(int, int);
#define _PC_NAME_MAX 4
#define _PC_PATH_MAX 5
#define _SC_PAGESIZE          29
#define _SC_NPROCESSORS_CONF  57
#define _SC_NPROCESSORS_ONLN  58
#endif
