/* Мини-SDK macload: объявления в стиле macOS (LP64: long = 64 бита). */
#ifndef _MACLOAD_STDIO_H
#define _MACLOAD_STDIO_H
#include <stddef.h>
#include <stdarg.h>

typedef struct __sFILE FILE;          /* непрозрачный, как и положено */
typedef long long fpos_t;

extern FILE *__stdinp, *__stdoutp, *__stderrp;
#define stdin  __stdinp
#define stdout __stdoutp
#define stderr __stderrp

#define EOF      (-1)
#define BUFSIZ   1024
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define _IOFBF   0
#define _IOLBF   1
#define _IONBF   2

FILE  *fopen(const char *, const char *) __asm("_fopen$DARWIN_EXTSN");
FILE  *fdopen(int, const char *) __asm("_fdopen$DARWIN_EXTSN");
int    fclose(FILE *);
int    fflush(FILE *);
int    fputs(const char *, FILE *);
int    puts(const char *);
int    fputc(int, FILE *);
int    putc(int, FILE *);
int    putchar(int);
int    fgetc(FILE *);
int    getc(FILE *);
int    getchar(void);
int    ungetc(int, FILE *);
char  *fgets(char *, int, FILE *);
size_t fwrite(const void *, size_t, size_t, FILE *);
size_t fread(void *, size_t, size_t, FILE *);
int    feof(FILE *);
int    ferror(FILE *);
void   clearerr(FILE *);
int    fileno(FILE *);
int    fseek(FILE *, long, int);
long   ftell(FILE *);
void   rewind(FILE *);
int    remove(const char *);
int    rename(const char *, const char *);
int    setvbuf(FILE *, char *, int, size_t);
void   perror(const char *);

int printf(const char *, ...)                     __attribute__((format(printf, 1, 2)));
int fprintf(FILE *, const char *, ...)            __attribute__((format(printf, 2, 3)));
int sprintf(char *, const char *, ...)            __attribute__((format(printf, 2, 3)));
int snprintf(char *, size_t, const char *, ...)   __attribute__((format(printf, 3, 4)));
int dprintf(int, const char *, ...)               __attribute__((format(printf, 2, 3)));
int vprintf(const char *, va_list);
int vfprintf(FILE *, const char *, va_list);
int vsprintf(char *, const char *, va_list);
int vsnprintf(char *, size_t, const char *, va_list);
int vasprintf(char **, const char *, va_list);
int sscanf(const char *, const char *, ...);
int vsscanf(const char *, const char *, va_list);
#endif
