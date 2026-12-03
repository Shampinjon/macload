#ifndef _MACLOAD_STDLIB_H
#define _MACLOAD_STDLIB_H
#include <stddef.h>
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 0x7fffffff
int  rand(void);
unsigned int arc4random(void);
void arc4random_buf(void *, size_t);
unsigned int arc4random_uniform(unsigned int);
void srand(unsigned);
char *realpath(const char *, char *) __asm("_realpath$DARWIN_EXTSN");
void  *malloc(size_t);
void  *calloc(size_t, size_t);
void  *realloc(void *, size_t);
void   free(void *);
void   exit(int) __attribute__((noreturn));
void   _exit(int) __attribute__((noreturn));
void   abort(void) __attribute__((noreturn));
int    atexit(void (*)(void));
char  *getenv(const char *);
int    setenv(const char *, const char *, int);
int    unsetenv(const char *);
int    atoi(const char *);
long   atol(const char *);
long long atoll(const char *);
double atof(const char *);
long   strtol(const char *, char **, int);
long long strtoll(const char *, char **, int);
unsigned long strtoul(const char *, char **, int);
unsigned long long strtoull(const char *, char **, int);
double strtod(const char *, char **);
int    abs(int);
long   labs(long);
long long llabs(long long);
void   qsort(void *, size_t, size_t, int (*)(const void *, const void *));
void  *bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));

int mkstemp(char *);
char *mkdtemp(char *);
int ___mb_cur_max(void);
#define MB_CUR_MAX ((size_t)___mb_cur_max())
#endif
