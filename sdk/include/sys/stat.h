#ifndef _MACLOAD_SYS_STAT_H
#define _MACLOAD_SYS_STAT_H
/* struct stat с 64-битным inode — как в Apple SDK для x86_64 (вызовы идут в *$INODE64) */
#include <sys/types.h>
#include <time.h>
struct stat {
    dev_t     st_dev;
    mode_t    st_mode;
    nlink_t   st_nlink;
    ino_t     st_ino;
    uid_t     st_uid;
    gid_t     st_gid;
    dev_t     st_rdev;
    struct timespec st_atimespec, st_mtimespec, st_ctimespec, st_birthtimespec;
    off_t     st_size;
    blkcnt_t  st_blocks;
    blksize_t st_blksize;
    unsigned int st_flags, st_gen;
    int       st_lspare;
    long long st_qspare[2];
};
#define st_atime st_atimespec.tv_sec
#define st_mtime st_mtimespec.tv_sec
#define st_ctime st_ctimespec.tv_sec
#define S_IFMT   0170000
#define S_IFIFO  0010000
#define S_IFCHR  0020000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)
int stat(const char *, struct stat *)  __asm("_stat$INODE64");
int lstat(const char *, struct stat *) __asm("_lstat$INODE64");
int fstat(int, struct stat *)          __asm("_fstat$INODE64");
int fstatat(int, const char *, struct stat *, int) __asm("_fstatat$INODE64");
int mkdirat(int, const char *, mode_t);
int utimensat(int, const char *, const struct timespec [2], int);
int futimens(int, const struct timespec [2]);
int mkdir(const char *, mode_t);
int chmod(const char *, mode_t);
mode_t umask(mode_t);
#endif
