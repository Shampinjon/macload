/*
 * unix.c — разные POSIX-функции: временные файлы, лимиты, группы, деревья
 * поиска (tsearch), mmap, числа intmax/long double, заглушки сети.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <inttypes.h>
#include <time.h>
#include <math.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int *libsys_errno_ptr(void);
void libsys_set_errno_from_win32(DWORD e);
int  libsys_open(const char *path, int flags, int mode);

/* ------------------------------------------------------------------ */
/* Числа                                                               */
/* ------------------------------------------------------------------ */

SYSV static intmax_t m_strtoimax(const char *s, char **e, int b) { errno = 0; intmax_t r = strtoimax(s, e, b); if (errno == ERANGE) SET_ERRNO(34); return r; }
SYSV static uintmax_t m_strtoumax(const char *s, char **e, int b) { errno = 0; uintmax_t r = strtoumax(s, e, b); if (errno == ERANGE) SET_ERRNO(34); return r; }
SYSV static long double m_strtold(const char *s, char **e) { return strtold(s, e); }
SYSV static long double m_frexpl(long double x, int *e) { return frexpl(x, e); }
SYSV static long double m_ldexpl(long double x, int e) { return ldexpl(x, e); }
typedef struct { intmax_t quot, rem; } mac_imaxdiv;
SYSV static mac_imaxdiv m_imaxdiv(intmax_t a, intmax_t b) { mac_imaxdiv r = { a / b, a % b }; return r; }

/* ------------------------------------------------------------------ */
/* Строки                                                              */
/* ------------------------------------------------------------------ */

SYSV static char *m_strcasestr(const char *h, const char *n)
{
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (; *h; h++) if (!_strnicmp(h, n, nl)) return (char *)h;
    return NULL;
}
SYSV static int   m_strcoll(const char *a, const char *b) { return strcmp(a, b); }
SYSV static size_t m_strxfrm(char *d, const char *s, size_t n) { size_t l = strlen(s); if (n) { strncpy(d, s, n); d[n - 1] = 0; } return l; }
SYSV static char *m_stpcpy(char *d, const char *s) { size_t l = strlen(s); memcpy(d, s, l + 1); return d + l; }
SYSV static char *m_stpncpy(char *d, const char *s, size_t n)
{
    size_t l = strnlen(s, n);
    memcpy(d, s, l);
    memset(d + l, 0, n - l);
    return d + l;
}
SYSV static char *m___strncpy_chk(char *d, const char *s, size_t n, size_t dl)
{
    if (n > dl) { fprintf(stderr, "*** buffer overflow detected ***\n"); exit_signal(6); }
    return strncpy(d, s, n);
}
SYSV static char *m___stpcpy_chk(char *d, const char *s, size_t dl)
{
    size_t l = strlen(s);
    if (l + 1 > dl) { fprintf(stderr, "*** buffer overflow detected ***\n"); exit_signal(6); }
    memcpy(d, s, l + 1);
    return d + l;
}
SYSV static char *m___strncat_chk(char *d, const char *s, size_t n, size_t dl) { return strncat(d, s, n); }

/* ------------------------------------------------------------------ */
/* stdio: функции, которые зовут макросы Apple putc/getc               */
/* ------------------------------------------------------------------ */
/*
 * putc() в заголовках Apple — макрос, работающий с полями FILE Apple; на
 * нашем (msvcrt) FILE он всегда уходит в __swbuf. getc() — в __srget, причём
 * поля _r/_p Apple совпадают по смещениям с _cnt/_ptr msvcrt, так что
 * быстрый путь макроса и _filbuf msvcrt согласованы.
 */

SYSV static int m___swbuf(int c, void *f) { int r = fputc(c, mf_u(f)); mf_sync(f); return r; }
SYSV static int m___srget(void *f) { int r = fgetc(mf_u(f)); mf_sync(f); return r; }
SYSV static int m_fpurge(void *f) { FILE *u = mf_u(f); u->_cnt = 0; u->_ptr = u->_base; mf_sync(f); return 0; }

/* ------------------------------------------------------------------ */
/* Временные файлы                                                     */
/* ------------------------------------------------------------------ */

static void fill_template(char *x, size_t n)
{
    static const char abc[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    static unsigned long long seq;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    unsigned long long v = (unsigned long long)t.QuadPart ^ ((unsigned long long)GetCurrentProcessId() << 32) ^ (++seq * 0x9E3779B97F4A7C15ull);
    for (size_t i = 0; i < n; i++) {
        v = v * 6364136223846793005ull + 1442695040888963407ull;
        x[i] = abc[(v >> 33) % 62];
    }
}

static char *template_x(char *t, int suffix, size_t *n)
{
    size_t l = strlen(t);
    if ((size_t)suffix > l) return NULL;
    char *end = t + l - suffix, *p = end;
    while (p > t && p[-1] == 'X') p--;
    *n = (size_t)(end - p);
    return *n >= 1 ? p : NULL;
}

SYSV static int m_mkstemps(char *t, int suffix)
{
    size_t n;
    char *x = template_x(t, suffix, &n);
    if (!x) { SET_ERRNO(22); return -1; }
    for (int tries = 0; tries < 100; tries++) {
        fill_template(x, n);
        int fd = libsys_open(t, 0x2 | 0x200 | 0x800, 0600);   /* O_RDWR|O_CREAT|O_EXCL */
        if (fd >= 0 || *libsys_errno_ptr() != 17) return fd;
    }
    return -1;
}
SYSV static int m_mkstemp(char *t) { return m_mkstemps(t, 0); }
SYSV static int m_mkostemp(char *t, int flags) { return m_mkstemp(t); }

SYSV static char *m_mkdtemp(char *t)
{
    size_t n;
    char *x = template_x(t, 0, &n);
    if (!x) { SET_ERRNO(22); return NULL; }
    for (int tries = 0; tries < 100; tries++) {
        fill_template(x, n);
        wchar_t *w = path_to_win(t);
        if (!fs_may_modify(w, 0)) { free(w); return NULL; }
        BOOL ok = CreateDirectoryW(w, NULL);
        DWORD e = GetLastError();
        free(w);
        if (ok) return t;
        if (e != ERROR_ALREADY_EXISTS) { libsys_set_errno_from_win32(e); return NULL; }
    }
    return NULL;
}

SYSV static char *m_mktemp(char *t)
{
    size_t n;
    char *x = template_x(t, 0, &n);
    if (!x) { SET_ERRNO(22); return NULL; }
    for (int tries = 0; tries < 100; tries++) {
        fill_template(x, n);
        wchar_t *w = path_to_win(t);
        DWORD a = GetFileAttributesW(w);
        free(w);
        if (a == INVALID_FILE_ATTRIBUTES) return t;
    }
    t[0] = 0;
    return t;
}

/* ------------------------------------------------------------------ */
/* Права, ссылки                                                       */
/* ------------------------------------------------------------------ */

SYSV static int m_fchmod(int fd, int mode) { return 0; }
SYSV static int m_chown(const char *p, int u, int g) { return 0; }
SYSV static int m_fchown(int fd, int u, int g) { return 0; }
SYSV static int m_symlink(const char *target, const char *link) { SET_ERRNO(1); return -1; }   /* EPERM */
SYSV static int m_link(const char *a, const char *b)
{
    wchar_t *wa = path_to_win(a), *wb = path_to_win(b);
    /* новое имя пишет в тот же файл: оба должны быть в песочнице */
    if (!fs_may_modify(wa, FSM_FOLLOW) || !fs_may_modify(wb, 0)) { free(wa); free(wb); return -1; }
    BOOL ok = CreateHardLinkW(wb, wa, NULL);
    DWORD e = GetLastError();
    free(wa); free(wb);
    if (!ok) { libsys_set_errno_from_win32(e); return -1; }
    return 0;
}
SYSV static int m_fsync(int fd) { _commit(fd); return 0; }
SYSV static int m_ftruncate(int fd, long long len) { if (_chsize_s(fd, len)) { SET_ERRNO(22); return -1; } return 0; }
SYSV static int m_truncate(const char *p, long long len)
{
    int fd = libsys_open(p, 1, 0);
    if (fd < 0) return -1;
    int r = m_ftruncate(fd, len);
    _close(fd);
    return r;
}

/* ------------------------------------------------------------------ */
/* Лимиты, время процесса, система                                     */
/* ------------------------------------------------------------------ */

#define RLIM_INF 0x7fffffffffffffffull
typedef struct { uint64_t cur, max; } mac_rlimit;
static mac_rlimit g_rlim[16];
static int g_rlim_init;

static void rlim_init(void)
{
    if (g_rlim_init) return;
    for (int i = 0; i < 16; i++) g_rlim[i].cur = g_rlim[i].max = RLIM_INF;
    g_rlim[3].cur = 8 << 20;            /* RLIMIT_STACK */
    g_rlim[3].max = 64 << 20;
    g_rlim[8].cur = g_rlim[8].max = 2048;  /* RLIMIT_NOFILE */
    g_rlim[7].cur = g_rlim[7].max = 2048;  /* RLIMIT_NPROC */
    g_rlim[4].cur = 0;                  /* RLIMIT_CORE */
    g_rlim_init = 1;
}
SYSV static int m_getrlimit(int r, mac_rlimit *out)
{
    rlim_init();
    if (r < 0 || r >= 16) { SET_ERRNO(22); return -1; }
    *out = g_rlim[r];
    return 0;
}
SYSV static int m_setrlimit(int r, const mac_rlimit *in)
{
    rlim_init();
    if (r < 0 || r >= 16) { SET_ERRNO(22); return -1; }
    g_rlim[r] = *in;
    return 0;
}

typedef struct { int64_t sec; int32_t usec; int32_t pad; } mac_timeval;
typedef struct { mac_timeval utime, stime; int64_t rest[14]; } mac_rusage;

static void ft_to_tv(FILETIME f, mac_timeval *tv)
{
    ULONGLONG t = ((ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10;   /* мкс */
    tv->sec = (int64_t)(t / 1000000);
    tv->usec = (int32_t)(t % 1000000);
    tv->pad = 0;
}
SYSV static int m_getrusage(int who, mac_rusage *ru)
{
    memset(ru, 0, sizeof *ru);
    if (who == 0) {                     /* RUSAGE_SELF */
        FILETIME c, e, k, u;
        if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) { ft_to_tv(u, &ru->utime); ft_to_tv(k, &ru->stime); }
    }
    return 0;
}

typedef struct { int64_t utime, stime, cutime, cstime; } mac_tms;
SYSV static uint64_t m_times(mac_tms *t)
{
    FILETIME c, e, k, u;
    memset(t, 0, sizeof *t);
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        t->utime = (int64_t)(((ULONGLONG)u.dwHighDateTime << 32 | u.dwLowDateTime) / 100000);   /* 100 тиков/с */
        t->stime = (int64_t)(((ULONGLONG)k.dwHighDateTime << 32 | k.dwLowDateTime) / 100000);
    }
    return GetTickCount64() / 10;
}

SYSV static size_t m_confstr(int name, char *buf, size_t len)
{
    const char *v;
    switch (name) {
    case 1: v = "/usr/bin:/bin:/usr/sbin:/sbin"; break;   /* _CS_PATH */
    case 65537: v = "/tmp/"; break;                       /* _CS_DARWIN_USER_TEMP_DIR */
    default: SET_ERRNO(22); return 0;
    }
    size_t n = strlen(v) + 1;
    if (buf && len) { strncpy(buf, v, len); buf[len - 1] = 0; }
    return n;
}

SYSV static int m_gethostname(char *buf, size_t len)
{
    char name[256];
    DWORD n = sizeof name;
    if (!GetComputerNameExA(ComputerNameDnsHostname, name, &n)) strcpy(name, "localhost");
    for (char *p = name; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    if (strlen(name) + 1 > len) { SET_ERRNO(63); return -1; }
    strcpy(buf, name);
    return 0;
}

SYSV static int m_getdtablesize(void) { return 2048; }
SYSV static void m_tzset(void) { _tzset(); }

typedef struct { char sysname[256], nodename[256], release[256], version[256], machine[256]; } mac_utsname;
SYSV static int m_uname(mac_utsname *u)
{
    memset(u, 0, sizeof *u);
    strcpy(u->sysname, "Darwin");
    m_gethostname(u->nodename, sizeof u->nodename);
    strcpy(u->release, "25.0.0");
    strcpy(u->version, "Darwin Kernel Version 25.0.0 (vdk)");
    strcpy(u->machine, "x86_64");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Пользователи и группы: один пользователь, одна группа staff (20)    */
/* ------------------------------------------------------------------ */

typedef struct { char *name, *passwd; uint32_t gid; uint32_t pad; char **mem; } mac_group;
static char g_staff[] = "staff", g_star[] = "*";
static char *g_nomem[1];
static mac_group g_grp;
static int g_grent_pos;

static mac_group *group_for(uint32_t gid)
{
    g_grp.name = g_staff; g_grp.passwd = g_star; g_grp.gid = gid; g_grp.mem = g_nomem;
    return &g_grp;
}
SYSV static mac_group *m_getgrgid(uint32_t gid) { return group_for(gid); }
SYSV static mac_group *m_getgrnam(const char *n) { return !strcmp(n, "staff") ? group_for(20) : NULL; }
SYSV static int group_r(mac_group *src, mac_group *grp, char *buf, size_t len, mac_group **res)
{
    *res = NULL;
    if (!src) return 0;
    size_t nl = strlen(src->name) + 1, pl = strlen(src->passwd) + 1;
    if (nl + pl + sizeof(char *) + 8 > len) return 34;            /* ERANGE */
    char *p = buf;
    memcpy(p, src->name, nl); grp->name = p; p += nl;
    memcpy(p, src->passwd, pl); grp->passwd = p; p += pl;
    p = (char *)(((uintptr_t)p + 7) & ~(uintptr_t)7);
    if ((size_t)(p - buf) + sizeof(char *) > len) return 34;
    ((char **)p)[0] = NULL;
    grp->mem = (char **)p;
    grp->gid = src->gid;
    *res = grp;
    return 0;
}
SYSV static int m_getgrgid_r(uint32_t gid, mac_group *grp, char *buf, size_t len, mac_group **res)
{ return group_r(group_for(gid), grp, buf, len, res); }
SYSV static int m_getgrnam_r(const char *n, mac_group *grp, char *buf, size_t len, mac_group **res)
{ return group_r(!strcmp(n, "staff") ? group_for(20) : NULL, grp, buf, len, res); }
SYSV static mac_group *m_getgrent(void) { return g_grent_pos++ == 0 ? group_for(20) : NULL; }
SYSV static void m_setgrent(void) { g_grent_pos = 0; }
SYSV static void m_endgrent(void) { g_grent_pos = 0; }
SYSV static int m_getgroups(int n, uint32_t *list)
{
    if (n == 0) return 1;
    if (n < 1) { SET_ERRNO(22); return -1; }
    list[0] = 20;
    return 1;
}
SYSV static int m_setuid(uint32_t u) { return 0; }
SYSV static int m_setgid(uint32_t g) { return 0; }
SYSV static int m_seteuid(uint32_t u) { return 0; }
SYSV static int m_setegid(uint32_t g) { return 0; }
SYSV static int m_setreuid(uint32_t a, uint32_t b) { return 0; }
SYSV static int m_setregid(uint32_t a, uint32_t b) { return 0; }
SYSV static int m_initgroups(const char *n, int g) { return 0; }

/* ------------------------------------------------------------------ */
/* Сеть: пока нет (bash /dev/tcp, getaddrinfo — честные ошибки)        */
/* ------------------------------------------------------------------ */

SYSV static void *m_getservent(void) { return NULL; }
SYSV static void  m_setservent(int stay) { }
SYSV static void  m_endservent(void) { }
SYSV static void *m_getservbyname(const char *n, const char *p) { return NULL; }
SYSV static void *m_getservbyport(int port, const char *p) { return NULL; }

/* ------------------------------------------------------------------ */
/* tsearch / tfind / tdelete / twalk                                   */
/* ------------------------------------------------------------------ */

typedef struct tnode { const void *key; struct tnode *left, *right; } tnode;

SYSV static void *m_tsearch(const void *key, void **rootp, void *cmp)
{
    if (!rootp) return NULL;
    tnode **p = (tnode **)rootp;
    while (*p) {
        int c = sysv_call2(cmp, key, (*p)->key);
        if (!c) return *p;
        p = c < 0 ? &(*p)->left : &(*p)->right;
    }
    tnode *n = malloc(sizeof *n);
    if (!n) return NULL;
    n->key = key; n->left = n->right = NULL;
    *p = n;
    return n;
}

SYSV static void *m_tfind(const void *key, void *const *rootp, void *cmp)
{
    if (!rootp) return NULL;
    tnode *n = *(tnode *const *)rootp;
    while (n) {
        int c = sysv_call2(cmp, key, n->key);
        if (!c) return n;
        n = c < 0 ? n->left : n->right;
    }
    return NULL;
}

SYSV static void *m_tdelete(const void *key, void **rootp, void *cmp)
{
    if (!rootp || !*rootp) return NULL;
    tnode **p = (tnode **)rootp, *parent = NULL;
    while (*p) {
        int c = sysv_call2(cmp, key, (*p)->key);
        if (!c) break;
        parent = *p;
        p = c < 0 ? &(*p)->left : &(*p)->right;
    }
    if (!*p) return NULL;
    tnode *d = *p;
    if (!d->left) *p = d->right;
    else if (!d->right) *p = d->left;
    else {
        tnode **m = &d->right;                  /* наименьший в правом поддереве */
        while ((*m)->left) m = &(*m)->left;
        tnode *s = *m;
        *m = s->right;
        s->left = d->left;
        s->right = d->right;
        *p = s;
    }
    free(d);
    return parent ? (void *)parent : (void *)rootp;
}

static void walk(tnode *n, void *action, int level)
{
    if (!n) return;
    if (!n->left && !n->right) { sysv_call3(action, n, (void *)3, (void *)(intptr_t)level); return; }   /* leaf */
    sysv_call3(action, n, (void *)0, (void *)(intptr_t)level);   /* preorder */
    walk(n->left, action, level + 1);
    sysv_call3(action, n, (void *)1, (void *)(intptr_t)level);   /* postorder */
    walk(n->right, action, level + 1);
    sysv_call3(action, n, (void *)2, (void *)(intptr_t)level);   /* endorder */
}
SYSV static void m_twalk(const void *root, void *action) { walk((tnode *)root, action, 0); }

/* ------------------------------------------------------------------ */
/* mmap: анонимная память и чтение файла в память (MAP_SHARED не пишет) */
/* ------------------------------------------------------------------ */

#define MAP_FAILED_ ((void *)-1)
static struct { void *addr; size_t size; } g_maps[512];
static int g_nmaps;

static DWORD prot_win(int prot)
{
    switch (prot & 7) {
    case 0: return PAGE_NOACCESS;
    case 1: return PAGE_READONLY;
    case 2: case 3: return PAGE_READWRITE;
    case 4: case 5: return PAGE_EXECUTE_READ;
    default: return PAGE_EXECUTE_READWRITE;
    }
}

SYSV static void *m_mmap(void *addr, size_t len, int prot, int flags, int fd, long long off)
{
    if (!len) { SET_ERRNO(22); return MAP_FAILED_; }
    if (flags & 0x10) { SET_ERRNO(12); return MAP_FAILED_; }   /* MAP_FIXED не умеем */
    uint8_t *p = vm_alloc(len, PAGE_READWRITE);
    if (!p) { SET_ERRNO(12); return MAP_FAILED_; }
    if (!(flags & 0x1000) && fd >= 0) {          /* из файла */
        long long saved = _lseeki64(fd, 0, SEEK_CUR);
        if (_lseeki64(fd, off, SEEK_SET) < 0) { vm_free(p, len); SET_ERRNO(9); return MAP_FAILED_; }
        size_t done = 0;
        while (done < len) {
            int r = _read(fd, p + done, (unsigned)(len - done > 0x40000000 ? 0x40000000 : len - done));
            if (r <= 0) break;
            done += (size_t)r;
        }
        _lseeki64(fd, saved, SEEK_SET);
    }
    DWORD old;
    if ((prot & 7) != 3) VirtualProtect(p, len, prot_win(prot), &old);
    if (g_nmaps < 512) { g_maps[g_nmaps].addr = p; g_maps[g_nmaps].size = len; g_nmaps++; }
    return p;
}

SYSV static int m_munmap(void *addr, size_t len)
{
    for (int i = 0; i < g_nmaps; i++)
        if (g_maps[i].addr == addr) {
            vm_free(addr, g_maps[i].size);
            g_maps[i] = g_maps[--g_nmaps];
            return 0;
        }
    return 0;      /* часть отображения — оставляем как есть */
}
SYSV static int m_mprotect(void *addr, size_t len, int prot)
{
    DWORD old;
    if (!VirtualProtect(addr, len, prot_win(prot), &old)) { SET_ERRNO(22); return -1; }
    return 0;
}
SYSV static int m_msync(void *a, size_t l, int f) { return 0; }
SYSV static int m_madvise(void *a, size_t l, int f) { return 0; }

/* ------------------------------------------------------------------ */
/* Ещё понемногу: то, что зовёт git                                    */
/* ------------------------------------------------------------------ */

#include "mac_printf.h"

/* fscanf: читаем строку и разбираем её (для «%d %s»-форматов этого хватает) */
int impl_fscanf(uint64_t *regs, uint8_t *ovf)
{
    sysv_va va = { 2 * 8, 48, ovf, (uint8_t *)regs };
    char line[4096];
    char *g = fgets(line, sizeof line, mf_u((void *)regs[0]));
    mf_sync((void *)regs[0]);
    if (!g) return -1;
    return mac_vsscanf(line, (const char *)regs[1], &va);
}
int thunk_fscanf(void);
SYSV static int m_vfscanf(void *f, const char *fmt, sysv_va *ap)
{
    char line[4096];
    char *g = fgets(line, sizeof line, mf_u(f));
    mf_sync(f);
    if (!g) return -1;
    return mac_vsscanf(line, fmt, ap);
}

SYSV static long long m_getdelim(char **line, size_t *cap, int delim, void *mf)
{
    if (!line || !cap) { SET_ERRNO(22); return -1; }
    FILE *f = mf_u(mf);
    size_t n = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (n + 2 > *cap || !*line) {
            size_t nc = *cap ? *cap * 2 : 128;
            while (nc < n + 2) nc *= 2;
            char *p = realloc(*line, nc);
            if (!p) { SET_ERRNO(12); return -1; }
            *line = p; *cap = nc;
        }
        (*line)[n++] = (char)c;
        if (c == delim) break;
    }
    mf_sync(mf);
    if (!n) return -1;
    (*line)[n] = 0;
    return (long long)n;
}
SYSV static long long m_getline(char **line, size_t *cap, void *f) { return m_getdelim(line, cap, '\n', f); }

SYSV static long long m_pread(int fd, void *buf, size_t n, long long off)
{
    long long saved = _lseeki64(fd, 0, SEEK_CUR);
    if (saved < 0 || _lseeki64(fd, off, SEEK_SET) < 0) { SET_ERRNO(29); return -1; }   /* ESPIPE */
    int r = _read(fd, buf, (unsigned)(n > 0x7fffffff ? 0x7fffffff : n));
    _lseeki64(fd, saved, SEEK_SET);
    if (r < 0) SET_ERRNO(5);
    return r;
}
SYSV static long long m_pwrite(int fd, const void *buf, size_t n, long long off)
{
    long long saved = _lseeki64(fd, 0, SEEK_CUR);
    if (saved < 0 || _lseeki64(fd, off, SEEK_SET) < 0) { SET_ERRNO(29); return -1; }
    int r = _write(fd, buf, (unsigned)(n > 0x7fffffff ? 0x7fffffff : n));
    _lseeki64(fd, saved, SEEK_SET);
    if (r < 0) SET_ERRNO(5);
    return r;
}

SYSV static void *m_freopen(const char *path, const char *mode, void *mf)
{
    if (!path) return mf;
    FILE *f = mf_u(mf);
    wchar_t *w = path_to_win(path), *wm = u8_to_w(mode);
    if (strpbrk(mode, "wa+") && !fs_may_modify(w, FSM_FOLLOW)) { free(w); free(wm); return NULL; }
    size_t l = wcslen(wm);
    wchar_t m2[16];
    swprintf(m2, 16, L"%ls%ls", wm, wcschr(wm, L'b') ? L"" : L"b");
    (void)l;
    FILE *r = _wfreopen(w, m2, f);
    free(w); free(wm);
    if (!r) { SET_ERRNO(2); return NULL; }
    mf_set_cookie(mf, r);
    return mf;
}
SYSV static void m_setbuf(void *f, char *buf) { setvbuf(mf_u(f), buf, buf ? _IOFBF : _IONBF, 1024); }
SYSV static void m_setbuffer(void *f, char *buf, int size) { setvbuf(mf_u(f), buf, buf ? _IOFBF : _IONBF, size); }
SYSV static int m_setlinebuf(void *f) { return setvbuf(mf_u(f), NULL, _IOLBF, 1024); }
SYSV static void m_flockfile(void *f) { _lock_file(mf_u(f)); }
SYSV static void m_funlockfile(void *f) { _unlock_file(mf_u(f)); }
SYSV static int m_ftrylockfile(void *f) { _lock_file(mf_u(f)); return 0; }
SYSV static int m_getpagesize(void) { return 4096; }
SYSV static int m_pthread_setcancelstate(int st, int *old) { if (old) *old = 0; return 0; }
SYSV static int m_pthread_setcanceltype(int t, int *old) { if (old) *old = 0; return 0; }

SYSV static size_t m___strlcpy_chk(char *d, const char *s, size_t n, size_t dn)
{
    size_t l = strlen(s);
    if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; }
    return l;
}
SYSV static size_t m___strlcat_chk(char *d, const char *s, size_t n, size_t dn)
{
    size_t dl = strnlen(d, n), sl = strlen(s);
    if (dl < n) { size_t k = sl < n - dl - 1 ? sl : n - dl - 1; memcpy(d + dl, s, k); d[dl + k] = 0; }
    return dl + sl;
}

/* utime/utimes: время изменения файла */
typedef struct { int64_t actime, modtime; } mac_utimbuf;
static FILETIME unix_to_ft(int64_t sec, int64_t usec)
{
    ULONGLONG t = (ULONGLONG)(sec * 10000000LL + usec * 10 + 116444736000000000LL);
    FILETIME ft = { (DWORD)t, (DWORD)(t >> 32) };
    return ft;
}
static int set_times(const char *path, FILETIME *a, FILETIME *m)
{
    wchar_t *w = path_to_win(path);
    if (!fs_may_modify(w, FSM_FOLLOW)) { free(w); return -1; }
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    BOOL ok = SetFileTime(h, NULL, a, m);
    CloseHandle(h);
    if (!ok) { SET_ERRNO(1); return -1; }
    return 0;
}
SYSV static int m_utime(const char *path, const mac_utimbuf *t)
{
    FILETIME a, m;
    if (t) { a = unix_to_ft(t->actime, 0); m = unix_to_ft(t->modtime, 0); }
    else { GetSystemTimeAsFileTime(&a); m = a; }
    return set_times(path, &a, &m);
}
SYSV static int m_utimes(const char *path, const mac_timeval *tv)
{
    FILETIME a, m;
    if (tv) { a = unix_to_ft(tv[0].sec, tv[0].usec); m = unix_to_ft(tv[1].sec, tv[1].usec); }
    else { GetSystemTimeAsFileTime(&a); m = a; }
    return set_times(path, &a, &m);
}

/* statfs (вариант $INODE64) и statvfs */
typedef struct {
    uint32_t bsize; int32_t iosize;
    uint64_t blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    uint32_t owner, type, flags, fssubtype;
    char fstypename[16], mntonname[1024], mntfromname[1024];
    uint32_t flags_ext, reserved[7];
} mac_statfs;
typedef struct {
    uint64_t bsize, frsize;
    uint32_t blocks, bfree, bavail, files, ffree, favail;
    uint64_t fsid, flag, namemax;
} mac_statvfs;

static int disk_space(const char *path, uint64_t *total, uint64_t *freeb, uint64_t *avail)
{
    wchar_t *w = path_to_win(path);
    ULARGE_INTEGER a, t, f;
    BOOL ok = GetDiskFreeSpaceExW(w, &a, &t, &f);
    free(w);
    if (!ok) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    *total = t.QuadPart; *freeb = f.QuadPart; *avail = a.QuadPart;
    return 0;
}
SYSV static int m_statfs(const char *path, mac_statfs *s)
{
    uint64_t t, f, a;
    if (disk_space(path, &t, &f, &a)) return -1;
    memset(s, 0, sizeof *s);
    s->bsize = 4096; s->iosize = 1 << 20;
    s->blocks = t / 4096; s->bfree = f / 4096; s->bavail = a / 4096;
    s->files = 1 << 30; s->ffree = 1 << 29;
    s->owner = 501; s->type = 0x1a;
    strcpy(s->fstypename, "apfs");
    strcpy(s->mntonname, "/");
    strcpy(s->mntfromname, "/dev/disk1s1");
    return 0;
}
SYSV static int m_fstatfs(int fd, mac_statfs *s) { return m_statfs("/", s); }
SYSV static int m_statvfs(const char *path, mac_statvfs *s)
{
    uint64_t t, f, a;
    if (disk_space(path, &t, &f, &a)) return -1;
    memset(s, 0, sizeof *s);
    s->bsize = s->frsize = 4096;
    uint64_t bl = t / 4096, bf = f / 4096, ba = a / 4096;
    s->blocks = bl > 0xffffffffu ? 0xffffffffu : (uint32_t)bl;
    s->bfree = bf > 0xffffffffu ? 0xffffffffu : (uint32_t)bf;
    s->bavail = ba > 0xffffffffu ? 0xffffffffu : (uint32_t)ba;
    s->files = s->ffree = s->favail = 1u << 29;
    s->namemax = 255;
    return 0;
}
SYSV static int m_fstatvfs(int fd, mac_statvfs *s) { return m_statvfs("/", s); }

/* sysctl: несколько популярных вопросов о системе */
static int sysctl_out(void *old, size_t *oldlen, const void *val, size_t n)
{
    if (!oldlen) return 0;
    if (!old) { *oldlen = n; return 0; }
    if (*oldlen < n) { *oldlen = n; SET_ERRNO(12); return -1; }
    memcpy(old, val, n);
    *oldlen = n;
    return 0;
}
static int sysctl_query(const char *name, void *old, size_t *oldlen)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int32_t i32;
    int64_t i64;
    if (!strcmp(name, "hw.ncpu") || !strcmp(name, "hw.activecpu") || !strcmp(name, "hw.logicalcpu") ||
        !strcmp(name, "hw.physicalcpu")) { i32 = (int32_t)si.dwNumberOfProcessors; return sysctl_out(old, oldlen, &i32, 4); }
    if (!strcmp(name, "hw.memsize")) {
        MEMORYSTATUSEX ms;
        memset(&ms, 0, sizeof ms);
        ms.dwLength = sizeof ms;
        GlobalMemoryStatusEx(&ms);
        i64 = (int64_t)ms.ullTotalPhys;
        return sysctl_out(old, oldlen, &i64, 8);
    }
    if (!strcmp(name, "hw.pagesize")) { i32 = 4096; return sysctl_out(old, oldlen, &i32, 4); }
    if (!strcmp(name, "kern.argmax")) { i32 = 1 << 20; return sysctl_out(old, oldlen, &i32, 4); }
    if (!strcmp(name, "kern.osrelease")) return sysctl_out(old, oldlen, "25.0.0", 7);
    if (!strcmp(name, "kern.ostype")) return sysctl_out(old, oldlen, "Darwin", 7);
    if (!strcmp(name, "kern.osproductversion")) return sysctl_out(old, oldlen, "26.0", 5);
    if (!strcmp(name, "hw.machine")) return sysctl_out(old, oldlen, "x86_64", 7);
    if (!strcmp(name, "hw.model")) return sysctl_out(old, oldlen, "Macmini8,1", 11);
    if (!strcmp(name, "kern.osversion")) return sysctl_out(old, oldlen, "25A354", 7);
    if (!strcmp(name, "kern.version")) {
        static const char v[] = "Darwin Kernel Version 25.0.0 (vdk): x86_64";
        return sysctl_out(old, oldlen, v, sizeof v);
    }
    if (!strcmp(name, "hw.cputype")) { i32 = 7; return sysctl_out(old, oldlen, &i32, 4); }
    if (!strcmp(name, "hw.cpu64bit_capable")) { i32 = 1; return sysctl_out(old, oldlen, &i32, 4); }
    if (!strcmp(name, "machdep.cpu.brand_string")) return sysctl_out(old, oldlen, "Intel(R) Core(TM) (vdk)", 24);
    if (!strcmp(name, "kern.hostname")) {
        char h[256];
        m_gethostname(h, sizeof h);
        return sysctl_out(old, oldlen, h, strlen(h) + 1);
    }
    if (!strcmp(name, "sysctl.proc_translated")) { i32 = 0; return sysctl_out(old, oldlen, &i32, 4); }
    SET_ERRNO(2);
    return -1;
}
SYSV static int m_sysctlbyname(const char *name, void *old, size_t *oldlen, const void *nv, size_t nl)
{
    return sysctl_query(name, old, oldlen);
}
SYSV static int m_sysctl(const int *mib, unsigned n, void *old, size_t *oldlen, const void *nv, size_t nl)
{
    if (n < 2) { SET_ERRNO(22); return -1; }
    const char *name = NULL;
    if (mib[0] == 6) {          /* CTL_HW */
        switch (mib[1]) { case 3: name = "hw.ncpu"; break; case 24: name = "hw.memsize"; break;
                          case 7: name = "hw.pagesize"; break; case 1: name = "hw.machine"; break; }
    } else if (mib[0] == 1) {   /* CTL_KERN */
        switch (mib[1]) { case 1: name = "kern.ostype"; break; case 2: name = "kern.osrelease"; break;
                          case 8: name = "kern.argmax"; break; case 10: name = "kern.hostname"; break; }
    }
    if (!name) { SET_ERRNO(2); return -1; }
    return sysctl_query(name, old, oldlen);
}

/* CommonCrypto: openssl берёт отсюда случайные числа для ключей */
SYSV static int m_CCRandomGenerateBytes(void *buf, size_t n)
{
    return BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : -4302;
}
/* syslog — системного журнала нет, сообщения не нужны */
SYSV static void m_openlog(const char *id, int opt, int fac) { }
SYSV static void m_syslog(int pri, const char *fmt) { }
SYSV static void m_closelog(void) { }
SYSV static int m_setlogmask(int m) { return 0xff; }
SYSV static int m_mlock(const void *a, size_t n) { return 0; }
SYSV static double m_difftime(int64_t a, int64_t b) { return (double)(a - b); }

/* qsort_r в варианте BSD: compar(thunk, a, b). Сортировка слиянием. */
static void msort(char *a, char *tmp, size_t n, size_t sz, void *thunk, void *cmp)
{
    if (n < 2) return;
    size_t h = n / 2;
    msort(a, tmp, h, sz, thunk, cmp);
    msort(a + h * sz, tmp, n - h, sz, thunk, cmp);
    size_t i = 0, j = h, k = 0;
    while (i < h && j < n) {
        if ((int)sysv_call3(cmp, thunk, a + j * sz, a + i * sz) < 0) memcpy(tmp + k++ * sz, a + j++ * sz, sz);
        else memcpy(tmp + k++ * sz, a + i++ * sz, sz);
    }
    while (i < h) memcpy(tmp + k++ * sz, a + i++ * sz, sz);
    while (j < n) memcpy(tmp + k++ * sz, a + j++ * sz, sz);
    memcpy(a, tmp, n * sz);
}
SYSV static void m_qsort_r(void *base, size_t n, size_t sz, void *thunk, void *cmp)
{
    if (n < 2 || !sz) return;
    char *tmp = malloc(n * sz);
    if (!tmp) return;
    msort(base, tmp, n, sz, thunk, cmp);
    free(tmp);
}

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry unix_shims2[] = {
    F(_CCRandomGenerateBytes, m_CCRandomGenerateBytes),
    F(_openlog, m_openlog), F(_syslog, m_syslog), F(_closelog, m_closelog), F(_setlogmask, m_setlogmask),
    F(_mlock, m_mlock), F(_munlock, m_mlock), F(_difftime, m_difftime), F(_qsort_r, m_qsort_r),
    F(_fscanf, thunk_fscanf), F(_vfscanf, m_vfscanf), F(_getdelim, m_getdelim), F(_getline, m_getline),
    F(_pread, m_pread), F(_pwrite, m_pwrite), F(_freopen, m_freopen), F(_setbuf, m_setbuf),
    F(_setbuffer, m_setbuffer), F(_setlinebuf, m_setlinebuf),
    F(_flockfile, m_flockfile), F(_funlockfile, m_funlockfile), F(_ftrylockfile, m_ftrylockfile),
    F(_getpagesize, m_getpagesize), F(_pthread_setcancelstate, m_pthread_setcancelstate),
    F(_pthread_setcanceltype, m_pthread_setcanceltype),
    F(___strlcpy_chk, m___strlcpy_chk), F(___strlcat_chk, m___strlcat_chk),
    F(_utime, m_utime), F(_utimes, m_utimes),
    F(_statfs$INODE64, m_statfs), F(_fstatfs$INODE64, m_fstatfs), F(_statfs, m_statfs), F(_fstatfs, m_fstatfs),
    F(_statvfs, m_statvfs), F(_fstatvfs, m_fstatvfs),
    F(_sysctl, m_sysctl), F(_sysctlbyname, m_sysctlbyname),
    { NULL, NULL }
};

const struct shim_entry unix_shims[] = {
    F(_strtoimax, m_strtoimax), F(_strtoumax, m_strtoumax), F(_strtold, m_strtold),
    F(_frexpl, m_frexpl), F(_ldexpl, m_ldexpl), F(_imaxdiv, m_imaxdiv),
    F(_strcasestr, m_strcasestr), F(_strcoll, m_strcoll), F(_strxfrm, m_strxfrm),
    F(_stpcpy, m_stpcpy), F(_stpncpy, m_stpncpy), F(___strncpy_chk, m___strncpy_chk),
    F(___stpcpy_chk, m___stpcpy_chk), F(___strncat_chk, m___strncat_chk),
    F(___swbuf, m___swbuf), F(___srget, m___srget), F(_fpurge, m_fpurge),
    F(_mkstemp, m_mkstemp), F(_mkstemps, m_mkstemps), F(_mkostemp, m_mkostemp),
    F(_mkdtemp, m_mkdtemp), F(_mktemp, m_mktemp),
    F(_fchmod, m_fchmod), F(_chown, m_chown), F(_lchown, m_chown),
    F(_fchown, m_fchown), F(_symlink, m_symlink), F(_link, m_link), F(_fsync, m_fsync),
    F(_ftruncate, m_ftruncate), F(_truncate, m_truncate),
    F(_getrlimit, m_getrlimit), F(_setrlimit, m_setrlimit), F(_getrusage, m_getrusage),
    F(_times, m_times), F(_confstr, m_confstr), F(_gethostname, m_gethostname),
    F(_getdtablesize, m_getdtablesize), F(_tzset, m_tzset), F(_uname, m_uname),
    F(_getgrgid_r, m_getgrgid_r), F(_getgrnam_r, m_getgrnam_r), F(_getgrgid, m_getgrgid), F(_getgrnam, m_getgrnam), F(_getgrent, m_getgrent),
    F(_setgrent, m_setgrent), F(_endgrent, m_endgrent), F(_getgroups, m_getgroups),
    F(_setuid, m_setuid), F(_setgid, m_setgid), F(_seteuid, m_seteuid), F(_setegid, m_setegid),
    F(_setreuid, m_setreuid), F(_setregid, m_setregid), F(_initgroups, m_initgroups),
    F(_getservent, m_getservent), F(_setservent, m_setservent), F(_endservent, m_endservent),
    F(_getservbyname, m_getservbyname), F(_getservbyport, m_getservbyport),
    F(_tsearch, m_tsearch), F(_tfind, m_tfind), F(_tdelete, m_tdelete), F(_twalk, m_twalk),
    F(_mmap, m_mmap), F(_munmap, m_munmap), F(_mprotect, m_mprotect), F(_msync, m_msync),
    F(_madvise, m_madvise), F(_posix_madvise, m_madvise),
    { NULL, NULL }
};
