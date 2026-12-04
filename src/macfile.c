/*
 * macfile.c — FILE с раскладкой Apple поверх FILE msvcrt.
 *
 * Программы macOS иногда читают поля FILE напрямую, через макросы Apple:
 * флаги ошибки и конца файла (ferror_unlocked, feof_unlocked), номер
 * дескриптора (fileno_unlocked), указатели буфера (__fpending в gnulib).
 * Поэтому наружу отдаём struct __sFILE Apple (152 байта), а настоящий
 * поток msvcrt храним в её поле _cookie. Буфера Apple нет (_r = _w = 0):
 * макросы getc/putc всегда уходят в __srget/__swbuf, т.е. к нам.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

typedef struct { unsigned char *base; int size; int pad; } mac_sbuf;
typedef struct {
    unsigned char *p;        /*   0 */
    int r, w;                /*   8, 12 */
    short flags, file;       /*  16, 18 */
    mac_sbuf bf;             /*  24 */
    int lbfsize, pad1;       /*  40 */
    void *cookie;            /*  48: наш FILE msvcrt */
    void *close, *read, *seek, *write;   /* 56..80 */
    mac_sbuf ub;             /*  88 */
    void *extra;             /* 104 */
    int ur;                  /* 112 */
    unsigned char ubuf[3], nbuf[1];      /* 116 */
    mac_sbuf lb;             /* 120 */
    int blksize, pad2;       /* 136 */
    long long offset;        /* 144 */
} mac_FILE;
_Static_assert(sizeof(mac_FILE) == 152, "struct __sFILE Apple");
_Static_assert(__builtin_offsetof(mac_FILE, flags) == 16, "_flags");
_Static_assert(__builtin_offsetof(mac_FILE, cookie) == 48, "_cookie");

#define SLBF 0x0001
#define SNBF 0x0002
#define SRD  0x0004
#define SWR  0x0008
#define SRW  0x0010
#define SEOF 0x0020
#define SERR 0x0040

static mac_FILE g_std[3];

FILE *mf_u(void *mf)
{
    return mf ? (FILE *)((mac_FILE *)mf)->cookie : NULL;
}

/* После операции: флаги EOF/ERR и fd — как у потока msvcrt */
void mf_sync(void *mf)
{
    mac_FILE *m = mf;
    if (!m || !m->cookie) return;
    FILE *u = m->cookie;
    m->p = NULL;
    m->r = m->w = 0;
    m->flags = (short)((m->flags & ~(SEOF | SERR)) | (feof(u) ? SEOF : 0) | (ferror(u) ? SERR : 0));
    m->file = (short)_fileno(u);
}

static short mode_flags(const char *mode)
{
    if (strchr(mode, '+')) return SRW;
    return mode[0] == 'r' ? SRD : SWR;
}

void *mf_wrap(FILE *u, const char *mode)
{
    if (!u) return NULL;
    mac_FILE *m = calloc(1, sizeof *m);
    if (!m) { fclose(u); return NULL; }
    m->cookie = u;
    m->flags = mode_flags(mode);
    m->blksize = 4096;
    m->file = (short)_fileno(u);
    return m;
}

/* Поток закрыт: обёртку освобождаем (стандартные — статические) */
void mf_release(void *mf)
{
    mac_FILE *m = mf;
    if (!m) return;
    if (m >= g_std && m < g_std + 3) { m->cookie = NULL; m->file = -1; return; }
    free(m);
}

void mf_set_cookie(void *mf, FILE *u)
{
    mac_FILE *m = mf;
    m->cookie = u;
    mf_sync(m);
}

void *mf_std(int i)
{
    FILE *u = i == 0 ? stdin : i == 1 ? stdout : stderr;
    mac_FILE *m = &g_std[i];
    memset(m, 0, sizeof *m);
    m->cookie = u;
    m->flags = (short)(i == 0 ? SRD : (SWR | (i == 2 ? SNBF : 0)));
    m->blksize = 4096;
    m->file = (short)i;
    return m;
}
