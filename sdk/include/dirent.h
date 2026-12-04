#ifndef _MACLOAD_DIRENT_H
#define _MACLOAD_DIRENT_H
/* struct dirent с 64-битным inode — как в Apple SDK (вызовы идут в *$INODE64) */
#include <sys/types.h>
struct dirent {
    unsigned long long d_ino;
    unsigned long long d_seekoff;
    unsigned short     d_reclen;
    unsigned short     d_namlen;
    unsigned char      d_type;
    char               d_name[1024];
};
#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8
#define DT_LNK     10
typedef struct { int __dd_fd; } DIR;      /* остальное — внутреннее дело libSystem */
DIR *opendir(const char *)                   __asm("_opendir$INODE64");
DIR *fdopendir(int)                          __asm("_fdopendir$INODE64");
struct dirent *readdir(DIR *)                __asm("_readdir$INODE64");
int  readdir_r(DIR *, struct dirent *, struct dirent **) __asm("_readdir_r$INODE64");
int  closedir(DIR *);
void rewinddir(DIR *)                        __asm("_rewinddir$INODE64");
long telldir(DIR *)                          __asm("_telldir$INODE64");
void seekdir(DIR *, long)                    __asm("_seekdir$INODE64");
int  dirfd(DIR *);
int  scandir(const char *, struct dirent ***, int (*)(const struct dirent *),
             int (*)(const struct dirent **, const struct dirent **)) __asm("_scandir$INODE64");
int  alphasort(const struct dirent **, const struct dirent **) __asm("_alphasort$INODE64");
#endif
