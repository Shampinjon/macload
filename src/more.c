/*
 * more.c — недостающие функции libSystem, найденные по импортам программ MacPorts
 * (python, curl, git, gawk, ffmpeg, cmake...): математика float, строки и время,
 * Mach (время, порты), минимальный dispatch и Blocks, CommonCrypto (хеши),
 * заглушки редких системных вызовов (shm, sem, pty, kqueue...), которые на Windows
 * недоступны: они честно возвращают ошибку, а не роняют программу.
 */
#define __USE_MINGW_ANSI_STDIO 1
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <fenv.h>
#include <io.h>
#include "loader.h"

int *libsys_errno_ptr(void);
#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int libsys_open(const char *path, int oflag, int mode);
int libsys_setenv(const char *name, const char *value);
const char *libsys_getenv(const char *name);

enum { E_PERM = 1, E_NOENT = 2, E_SRCH = 3, E_NOMEM = 12, E_INVAL = 22, E_NOTSUP = 45, E_NOSYS = 78 };
#define KERN_FAILURE 5

/* ---------- математика float ---------- */
#define F1(n) SYSV static float m_##n##f(float x) { return n##f(x); }
#define F2(n) SYSV static float m_##n##f(float x, float y) { return n##f(x, y); }
F1(sin) F1(cos) F1(tan) F1(atan) F1(asin) F1(acos) F1(exp) F1(log) F1(exp2) F1(log2) F1(log10)
F1(cbrt) F1(tanh) F1(sinh) F1(asinh) F1(erf) F1(log1p)
F2(pow) F2(atan2) F2(fmod) F2(hypot) F2(fmax)
#undef F1
#undef F2
SYSV static float m_ldexpf(float x, int e) { return ldexpf(x, e); }
SYSV static float m_frexpf(float x, int *e) { return frexpf(x, e); }
SYSV static float m_scalbnf(float x, int e) { return scalbnf(x, e); }
SYSV static long long m_lroundf(float x) { return llroundf(x); }
SYSV static long double m_floorl(long double x) { return floorl(x); }
SYSV static int m_ilogb(double x) { return ilogb(x); }
SYSV static double m_remquo(double x, double y, int *q) { return remquo(x, y, q); }
SYSV static float m___exp10f(float x) { return powf(10.0f, x); }
typedef struct { float s, c; } sincosf_t;
SYSV static sincosf_t m___sincosf_stret(float x) { sincosf_t r = { sinf(x), cosf(x) }; return r; }
SYSV static int m___fpclassifyd(double x) { switch (fpclassify(x)) { case FP_NAN: return 1; case FP_INFINITE: return 2; case FP_ZERO: return 3; case FP_SUBNORMAL: return 5; default: return 4; } }
SYSV static int m___fpclassifyf(float x) { return m___fpclassifyd((double)x); }
SYSV static int m___isfinited(double x) { return isfinite(x); }
SYSV static int m___isnanf(float x) { return isnan(x); }
SYSV static int m_feclearexcept(int e) { return 0; }
SYSV static int m_fetestexcept(int e) { return 0; }
SYSV static int m_fegetround(void) { return 0; }
SYSV static int m_fesetround(int r) { return r == 0 ? 0 : 1; }
/* 128-битная арифметика компилятора */
SYSV static unsigned __int128 m___udivti3(unsigned __int128 a, unsigned __int128 b) { return b ? a / b : 0; }
SYSV static unsigned __int128 m___umodti3(unsigned __int128 a, unsigned __int128 b) { return b ? a % b : 0; }
SYSV static __int128 m___divti3(__int128 a, __int128 b) { return b ? a / b : 0; }
SYSV static __int128 m___modti3(__int128 a, __int128 b) { return b ? a % b : 0; }

/* ---------- строки, числа, время ---------- */
SYSV static char *m_strtok_r(char *s, const char *delim, char **save)
{
    if (!s) s = *save;
    if (!s) return NULL;
    s += strspn(s, delim);
    if (!*s) { *save = NULL; return NULL; }
    char *e = s + strcspn(s, delim);
    if (*e) { *e = 0; *save = e + 1; } else *save = NULL;
    return s;
}
SYSV static char *m_strsep(char **sp, const char *delim)
{
    char *s = *sp;
    if (!s) return NULL;
    char *e = s + strcspn(s, delim);
    if (*e) { *e = 0; *sp = e + 1; } else *sp = NULL;
    return s;
}
SYSV static char *m_strchrnul(const char *s, int c) { while (*s && *s != (char)c) s++; return (char *)s; }
SYSV static char *m_strnstr(const char *h, const char *n, size_t len)
{
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (size_t i = 0; i + nl <= len && h[i]; i++) if (!strncmp(h + i, n, nl)) return (char *)h + i;
    return NULL;
}
SYSV static int m_rpmatch(const char *r) { return (r[0] == 'y' || r[0] == 'Y') ? 1 : (r[0] == 'n' || r[0] == 'N') ? 0 : -1; }
SYSV static char *m_rindex(const char *s, int c) { return strrchr(s, c); }
typedef struct { int quot, rem; } mdiv_t;
typedef struct { long long quot, rem; } mlldiv_t;
SYSV static mdiv_t m_div(int a, int b) { mdiv_t r = { b ? a / b : 0, b ? a % b : 0 }; return r; }
SYSV static mlldiv_t m_lldiv(long long a, long long b) { mlldiv_t r = { b ? a / b : 0, b ? a % b : 0 }; return r; }
SYSV static int m_rand_r(unsigned *seed)
{
    *seed = *seed * 1103515245u + 12345u;
    return (int)((*seed >> 16) & 0x7fff);
}
SYSV static int m_putenv(char *s)
{
    char *eq = strchr(s, '=');
    if (!eq) return 0;
    size_t n = (size_t)(eq - s);
    char *name = malloc(n + 1);
    memcpy(name, s, n); name[n] = 0;
    int r = libsys_setenv(name, eq + 1);
    free(name);
    return r;
}
SYSV static int m_creat(const char *path, int mode) { return libsys_open(path, 1 | 0x200 | 0x400, mode); }
SYSV static int m_getlogin_r(char *buf, size_t n)
{
    const char *u = libsys_getenv("USER");
    snprintf(buf, n, "%s", u && *u ? u : "user");
    return 0;
}
SYSV static char *m_ctermid_r(char *buf) { strcpy(buf ? buf : (buf = "/dev/tty"), "/dev/tty"); return buf; }
SYSV static void m_srandomdev(void) {}
SYSV static void m_arc4random_addrandom(unsigned char *d, int n) {}
SYSV static const char *m_fmtcheck(const char *f, const char *d) { return f; }

static const char *const wdays[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const mons[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
/* struct tm начинается с девяти int: sec, min, hour, mday, mon, year, wday, yday, isdst */
SYSV static char *m_asctime_r(const int *tm, char *buf)
{
    int wd = tm[6], mo = tm[4];
    snprintf(buf, 26, "%s %s %2d %02d:%02d:%02d %d\n", wdays[wd >= 0 && wd < 7 ? wd : 0],
             mons[mo >= 0 && mo < 12 ? mo : 0], tm[3], tm[2], tm[1], tm[0], tm[5] + 1900);
    return buf;
}
SYSV static char *m_ctime_r(const long long *t, char *buf)
{
    __time64_t tt = (__time64_t)*t;
    struct tm lt;
    if (_localtime64_s(&lt, &tt)) { SET_ERRNO(75); return NULL; }
    int tm[9] = { lt.tm_sec, lt.tm_min, lt.tm_hour, lt.tm_mday, lt.tm_mon, lt.tm_year, lt.tm_wday, lt.tm_yday, lt.tm_isdst };
    return m_asctime_r(tm, buf);
}
SYSV static char *m_ctime(const long long *t) { static char b[32]; return m_ctime_r(t, b); }
static char g_tz0[8] = "UTC", g_tz1[8] = "UTC";
static char *g_tzname[2] = { g_tz0, g_tz1 };
static long g_timezone;
static int g_daylight;
SYSV static unsigned long long m_mach_absolute_time(void)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (unsigned long long)(c.QuadPart / f.QuadPart) * 1000000000ull +
           (unsigned long long)(c.QuadPart % f.QuadPart) * 1000000000ull / (unsigned long long)f.QuadPart;
}
SYSV static unsigned long long m_clock_gettime_nsec_np(int clk) { return m_mach_absolute_time(); }
SYSV static int m_mach_timebase_info(unsigned *info) { info[0] = 1; info[1] = 1; return 0; }

/* ---------- Mach ---------- */
static unsigned g_mach_task_self = 0x103;
SYSV static unsigned m_mach_host_self(void) { return 0x203; }
SYSV static int m_mach_port_deallocate(unsigned t, unsigned n) { return 0; }
SYSV static int m_pthread_threadid_np(void *t, unsigned long long *id) { if (id) *id = GetCurrentThreadId(); return 0; }
SYSV static int m_kern_fail0(void) { return KERN_FAILURE; }
SYSV static int m_mach_wait_until(unsigned long long t)
{
    unsigned long long now = m_mach_absolute_time();
    if (t > now) Sleep((DWORD)((t - now) / 1000000));
    return 0;
}
SYSV static int m_getloadavg(double *l, int n) { for (int i = 0; i < n && i < 3; i++) l[i] = 0.0; return n < 3 ? n : 3; }
SYSV static int m_backtrace(void **b, int n) { return 0; }
SYSV static char **m_backtrace_symbols(void *const *b, int n) { return NULL; }
SYSV static void m_backtrace_symbols_fd(void *const *b, int n, int fd) {}

/* ---------- malloc ---------- */
static char g_zone[64];
SYSV static void *m_malloc_default_zone(void) { return g_zone; }
SYSV static size_t m_malloc_size(const void *p) { return p ? ml_usable_size(p) : 0; }
SYSV static size_t m_malloc_good_size(size_t n) { return (n + 15) & ~(size_t)15; }
SYSV static void *m_malloc_zone_malloc(void *z, size_t n) { return malloc(n); }
SYSV static void *m_malloc_zone_realloc(void *z, void *p, size_t n) { return realloc(p, n); }
SYSV static void m_malloc_zone_free(void *z, void *p) { free(p); }
SYSV static void *m_malloc_create_zone(size_t a, unsigned b) { return g_zone; }
SYSV static void m_malloc_noop(void) {}
SYSV static int m_malloc_get_all_zones(unsigned t, void *r, void ***zones, unsigned *count)
{
    static void *list[1];
    list[0] = g_zone;
    if (zones) *zones = list;
    if (count) *count = 1;
    return 0;
}

/* ---------- блокировки и логи ---------- */
SYSV static void m_os_unfair_lock_lock(volatile LONG *l) { while (InterlockedCompareExchange(l, 1, 0)) Sleep(0); }
SYSV static int m_os_unfair_lock_trylock(volatile LONG *l) { return InterlockedCompareExchange(l, 1, 0) == 0; }
SYSV static void m_os_unfair_lock_unlock(volatile LONG *l) { InterlockedExchange(l, 0); }
static char g_os_log[64];
SYSV static void m_os_log_impl(void) {}
SYSV static int m_os_log_type_enabled(void *l, int t) { return 0; }

/* ---------- Blocks и dispatch (очереди выполняются на месте, в вызывающем потоке) ---------- */
static void *g_block_stack[32], *g_block_global[32];
static char g_main_q[128];
static void block_call(void *blk) { void *inv = *(void **)((char *)blk + 16); sysv_call2(inv, blk, NULL); }
SYSV static void m__Block_object_assign(void **dst, const void *src, int flags) { *dst = (void *)src; }
SYSV static void m__Block_object_dispose(const void *p, int flags) {}
SYSV static void *m_dispatch_queue_create(const char *label, void *attr) { return calloc(1, 64); }
SYSV static void *m_dispatch_get_global_queue(long id, unsigned long flags) { static char q[64]; return q; }
SYSV static void m_dispatch_release(void *o) {}
SYSV static void m_dispatch_async(void *q, void *blk) { block_call(blk); }
SYSV static void m_dispatch_sync(void *q, void *blk) { block_call(blk); }
SYSV static void m_dispatch_data_noop(void) {}
SYSV static unsigned long long m_dispatch_time(unsigned long long when, long long delta)
{
    return when == ~0ull ? when : (when ? when : 0) + (unsigned long long)delta;
}
SYSV static void *m_dispatch_semaphore_create(long v) { return CreateSemaphoreW(NULL, (LONG)v, 0x7fffffff, NULL); }
SYSV static long m_dispatch_semaphore_signal(void *s) { LONG prev = 0; ReleaseSemaphore(s, 1, &prev); return prev; }
SYSV static long m_dispatch_semaphore_wait(void *s, unsigned long long t)
{
    DWORD ms = t == ~0ull ? INFINITE : (DWORD)(t / 1000000);
    return WaitForSingleObject(s, ms) == WAIT_OBJECT_0 ? 0 : 1;
}
SYSV static void *m_dispatch_source_create(void *type, unsigned long h, unsigned long m, void *q) { return calloc(1, 64); }

/* ---------- CommonCrypto: хеши через BCrypt ---------- */
typedef struct { LPCWSTR id; int len; BCRYPT_ALG_HANDLE h; } cc_alg;
static cc_alg g_md5 = { L"MD5", 16 }, g_sha1 = { L"SHA1", 20 }, g_sha256 = { L"SHA256", 32 },
              g_sha384 = { L"SHA384", 48 }, g_sha512 = { L"SHA512", 64 };
static int cc_init(cc_alg *a, void *ctx)
{
    if (!a->h && BCryptOpenAlgorithmProvider(&a->h, a->id, NULL, 0)) return 0;
    BCRYPT_HASH_HANDLE h = NULL;
    if (BCryptCreateHash(a->h, &h, NULL, 0, NULL, 0, 0)) return 0;
    memcpy(ctx, &h, sizeof h);
    return 1;
}
static int cc_update(void *ctx, const void *d, unsigned long n)
{
    BCRYPT_HASH_HANDLE h;
    memcpy(&h, ctx, sizeof h);
    return h && !BCryptHashData(h, (PUCHAR)d, (ULONG)n, 0);
}
static int cc_final(cc_alg *a, unsigned char *out, void *ctx)
{
    BCRYPT_HASH_HANDLE h;
    memcpy(&h, ctx, sizeof h);
    if (!h) return 0;
    int ok = !BCryptFinishHash(h, out, (ULONG)a->len, 0);
    BCryptDestroyHash(h);
    memset(ctx, 0, sizeof h);
    return ok;
}
#define CC(name, alg) \
    SYSV static int m_CC_##name##_Init(void *c) { return cc_init(&alg, c); } \
    SYSV static int m_CC_##name##_Update(void *c, const void *d, unsigned n) { return cc_update(c, d, n); } \
    SYSV static int m_CC_##name##_Final(unsigned char *md, void *c) { return cc_final(&alg, md, c); } \
    SYSV static unsigned char *m_CC_##name(const void *d, unsigned n, unsigned char *md) { \
        unsigned char ctx[16]; if (cc_init(&alg, ctx)) { cc_update(ctx, d, n); cc_final(&alg, md, ctx); } return md; }
CC(MD5, g_md5) CC(SHA1, g_sha1) CC(SHA256, g_sha256) CC(SHA384, g_sha384) CC(SHA512, g_sha512)

/* ---------- то, чего на Windows нет: честная ошибка ---------- */
SYSV static int m_enosys(void) { SET_ERRNO(E_NOSYS); return -1; }
SYSV static int m_enotsup(void) { SET_ERRNO(E_NOTSUP); return -1; }
SYSV static void *m_enosys_null(void) { SET_ERRNO(E_NOSYS); return NULL; }
SYSV static int m_zero(void) { return 0; }
SYSV static int m_flock(int fd, int op) { return 0; }
SYSV static int m_lockf(int fd, int cmd, long long len) { return 0; }
SYSV static int m_nice(int inc) { return 0; }
SYSV static int m_sigwait(const void *set, int *sig) { return E_NOSYS; }
typedef struct { void *base; size_t len; } miovec;
SYSV static long long m_readv(int fd, const miovec *v, int n)
{
    long long tot = 0;
    for (int i = 0; i < n; i++) {
        int r = _read(fd, v[i].base, (unsigned)v[i].len);
        if (r < 0) return tot ? tot : -1;
        tot += r;
        if ((size_t)r < v[i].len) break;
    }
    return tot;
}
SYSV static long long m_writev(int fd, const miovec *v, int n)
{
    long long tot = 0;
    for (int i = 0; i < n; i++) {
        int r = _write(fd, v[i].base, (unsigned)v[i].len);
        if (r < 0) return tot ? tot : -1;
        tot += r;
        if ((size_t)r < v[i].len) break;
    }
    return tot;
}
SYSV static int m_getpeereid(int fd, unsigned *uid, unsigned *gid) { if (uid) *uid = 501; if (gid) *gid = 20; return 0; }
SYSV static int m_pthread_cond_noop(void *a) { return 0; }
SYSV static int m_pthread_attr_noop(void *a, int v) { return 0; }
SYSV static int m_pthread_atfork(void *a, void *b, void *c) { return 0; }
SYSV static int m_pthread_kill(void *t, int sig) { return 0; }
SYSV static int m_pthread_getname_np(void *t, char *buf, size_t n) { if (n) buf[0] = 0; return 0; }
SYSV static void *m_pthread_get_stackaddr_np(void *t) { return ((NT_TIB *)NtCurrentTeb())->StackBase; }
SYSV static size_t m_pthread_get_stacksize_np(void *t)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    return (size_t)((char *)tib->StackBase - (char *)tib->StackLimit);
}
SYSV static int m_pthread_getschedparam(void *t, int *pol, int *prio) { if (pol) *pol = 1; if (prio) *prio = 0; return 0; }
SYSV static int m_pthread_attr_getschedparam(void *a, int *prio) { if (prio) *prio = 0; return 0; }
SYSV static int m_sched_get_priority_min(int p) { return 15; }
SYSV static int m_sched_get_priority_max(int p) { return 47; }
SYSV static int m_catclose_neg(void) { return -1; }
SYSV static const char *m_catgets(void *c, int s, int m, const char *def) { return def; }
SYSV static const char *m_hstrerror(int e)
{
    static const char *const t[] = { "Resolver Error 0 (no error)", "Unknown host", "Host name lookup failure",
                                     "Unknown server error", "No address associated with name" };
    return e >= 0 && e < 5 ? t[e] : "Unknown resolver error";
}
typedef struct { char *name; char **aliases; int proto; } mprotoent;
static mprotoent *proto_for(int n)
{
    static char *none[1] = { NULL };
    static mprotoent tcp = { "tcp", none, 6 }, udp = { "udp", none, 17 }, icmp = { "icmp", none, 1 };
    return n == 6 ? &tcp : n == 17 ? &udp : n == 1 ? &icmp : NULL;
}
SYSV static mprotoent *m_getprotobyname(const char *n)
{
    return !strcmp(n, "tcp") ? proto_for(6) : !strcmp(n, "udp") ? proto_for(17) : !strcmp(n, "icmp") ? proto_for(1) : NULL;
}
SYSV static mprotoent *m_getprotobynumber(int n) { return proto_for(n); }
SYSV static int m_glob(const char *pat, int flags, void *errf, void *pglob) { return -3; }   /* GLOB_NOMATCH */
SYSV static void m_globfree(void *pglob) {}
static const unsigned char g_in6_any[16], g_in6_loop[16] = { [15] = 1 };

/* ---------- 32-битные wchar_t macOS ---------- */
typedef unsigned int mwc;
SYSV static size_t m_wcslcpy(mwc *d, const mwc *s, size_t n)
{
    size_t l = 0;
    while (s[l]) l++;
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c * 4); d[c] = 0; }
    return l;
}
SYSV static size_t m_wcslcat(mwc *d, const mwc *s, size_t n)
{
    size_t dl = 0;
    while (dl < n && d[dl]) dl++;
    if (dl == n) { size_t sl = 0; while (s[sl]) sl++; return n + sl; }
    return dl + m_wcslcpy(d + dl, s, n - dl);
}
static mwc wlow(mwc c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
SYSV static int m_wcscasecmp(const mwc *a, const mwc *b)
{
    while (*a && wlow(*a) == wlow(*b)) a++, b++;
    return (int)wlow(*a) - (int)wlow(*b);
}
SYSV static int m_wcsncasecmp(const mwc *a, const mwc *b, size_t n)
{
    while (n && *a && wlow(*a) == wlow(*b)) a++, b++, n--;
    return n ? (int)wlow(*a) - (int)wlow(*b) : 0;
}


/* ---------- пароль без эха ---------- */
static char *read_noecho(const char *prompt, char *buf, size_t n)
{
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    int con = GetConsoleMode(in, &mode);
    if (prompt) { fputs(prompt, stderr); fflush(stderr); }
    if (con) SetConsoleMode(in, mode & ~(DWORD)ENABLE_ECHO_INPUT);
    size_t i = 0;
    char c;
    DWORD got;
    while (ReadFile(in, &c, 1, &got, NULL) && got == 1) {
        if (c == '\n') break;
        if (c == '\r') continue;
        if (i + 1 < n) buf[i++] = c;
    }
    buf[i] = 0;
    if (con) { SetConsoleMode(in, mode); fputc('\n', stderr); fflush(stderr); }
    return buf;
}
SYSV static char *m_getpass(const char *prompt) { static char b[128]; return read_noecho(prompt, b, sizeof b); }
SYSV static char *m_readpassphrase(const char *prompt, char *buf, size_t n, int flags) { return n ? read_noecho(prompt, buf, n) : NULL; }

/* ---------- HMAC и PBKDF2 (CommonCrypto через BCrypt) ---------- */
static BCRYPT_ALG_HANDLE g_hmac_alg[6];
static LPCWSTR const hmac_ids[6] = { L"SHA1", L"MD5", L"SHA256", L"SHA384", L"SHA512", L"SHA256" };   /* kCCHmacAlg* */
static const int hmac_len[6] = { 20, 16, 32, 48, 64, 28 };
static BCRYPT_ALG_HANDLE hmac_alg(int a)
{
    if (a < 0 || a > 5) return NULL;
    if (!g_hmac_alg[a] && BCryptOpenAlgorithmProvider(&g_hmac_alg[a], hmac_ids[a], NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG)) return NULL;
    return g_hmac_alg[a];
}
SYSV static void m_CCHmacInit(void *ctx, unsigned alg, const void *key, size_t klen)
{
    BCRYPT_HASH_HANDLE h = NULL;
    BCRYPT_ALG_HANDLE a = hmac_alg((int)alg);
    if (a) BCryptCreateHash(a, &h, NULL, 0, (PUCHAR)key, (ULONG)klen, 0);
    memcpy(ctx, &h, sizeof h);
    ((unsigned *)ctx)[2] = alg;
}
SYSV static void m_CCHmacUpdate(void *ctx, const void *d, size_t n) { cc_update(ctx, d, (unsigned long)n); }
SYSV static void m_CCHmacFinal(void *ctx, void *out)
{
    BCRYPT_HASH_HANDLE h;
    memcpy(&h, ctx, sizeof h);
    unsigned alg = ((unsigned *)ctx)[2];
    if (!h || alg > 5) return;
    unsigned char full[64];
    BCryptFinishHash(h, full, (ULONG)(alg == 5 ? 32 : hmac_len[alg]), 0);
    BCryptDestroyHash(h);
    memset(ctx, 0, sizeof h);
    memcpy(out, full, (size_t)hmac_len[alg]);
}
SYSV static int m_CCKeyDerivationPBKDF(unsigned algo, const char *pw, size_t pwl, const unsigned char *salt, size_t sl,
                                       unsigned prf, unsigned rounds, unsigned char *dk, size_t dkl)
{
    static const int prf2alg[] = { -1, 0, 5, 2, 3, 4 };            /* kCCPRFHmacAlgSHA1=1 ... SHA512=5 */
    if (algo != 2 || prf < 1 || prf > 5) return -4300;                /* kCCParamError */
    BCRYPT_ALG_HANDLE a = hmac_alg(prf2alg[prf]);
    if (!a) return -4305;
    return BCryptDeriveKeyPBKDF2(a, (PUCHAR)pw, (ULONG)pwl, (PUCHAR)salt, (ULONG)sl, rounds, dk, (ULONG)dkl, 0) ? -4305 : 0;
}

/* ---------- ещё мелочи ---------- */
SYSV static long long m_strtonum(const char *s, long long lo, long long hi, const char **err)
{
    char *e;
    errno = 0;
    long long v = strtoll(s, &e, 10);
    if (*s == 0 || *e) { if (err) *err = "invalid"; SET_ERRNO(E_INVAL); return 0; }
    if (v < lo) { if (err) *err = "too small"; SET_ERRNO(34); return 0; }
    if (v > hi) { if (err) *err = "too large"; SET_ERRNO(34); return 0; }
    if (err) *err = NULL;
    return v;
}
SYSV static long long m_strtoll_l(const char *s, char **e, int b, void *loc) { return strtoll(s, e, b); }
SYSV static unsigned long long m_strtoull_l(const char *s, char **e, int b, void *loc) { return strtoull(s, e, b); }
SYSV static size_t m_strxfrm_l(char *d, const char *s, size_t n, void *loc)
{
    size_t l = strlen(s);
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; }
    return l;
}
SYSV static void m_uuid_generate_time(unsigned char *out)
{
    BCryptGenRandom(NULL, out, 16, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    out[6] = (out[6] & 0x0f) | 0x10;
    out[8] = (out[8] & 0x3f) | 0x80;
}
SYSV static char *m_initstate(unsigned seed, char *state, size_t n) { srand(seed); return state; }
SYSV static const char *m_macho_arch_name_for_cpu_type(int cpu, int sub) { return cpu == 7 || cpu == 0x1000007 ? "x86_64" : NULL; }
SYSV static void *m_dbm_open(const char *f, int fl, int mode) { SET_ERRNO(E_NOSYS); return NULL; }
SYSV static void m__Unwind_Resume(void *ex)
{
    fputs("vdk: исключения C++ пока не поддерживаются (вызван _Unwind_Resume)\n", stderr);
    fflush(stderr);
    ExitProcess(134);
}
SYSV static int m__Unwind_RaiseException(void *ex) { return 5; }     /* _URC_END_OF_STACK: __cxa_throw вызовет terminate */
static unsigned long long g_vm_page_size = 4096;
static unsigned g_bootstrap_port;

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry more_shims[] = {
    /* float */
    F(_sinf, m_sinf), F(_cosf, m_cosf), F(_tanf, m_tanf), F(_atanf, m_atanf), F(_asinf, m_asinf), F(_acosf, m_acosf),
    F(_expf, m_expf), F(_logf, m_logf), F(_exp2f, m_exp2f), F(_log2f, m_log2f), F(_log10f, m_log10f),
    F(_cbrtf, m_cbrtf), F(_tanhf, m_tanhf), F(_sinhf, m_sinhf), F(_asinhf, m_asinhf), F(_erff, m_erff),
    F(_log1pf, m_log1pf), F(_powf, m_powf), F(_atan2f, m_atan2f), F(_fmodf, m_fmodf), F(_hypotf, m_hypotf),
    F(_fmaxf, m_fmaxf), F(_ldexpf, m_ldexpf), F(_frexpf, m_frexpf), F(_scalbnf, m_scalbnf), F(_lroundf, m_lroundf),
    F(_floorl, m_floorl), F(_ilogb, m_ilogb), F(_remquo, m_remquo), F(___exp10f, m___exp10f),
    F(___sincosf_stret, m___sincosf_stret), F(___fpclassifyd, m___fpclassifyd), F(___fpclassifyf, m___fpclassifyf),
    F(___isfinited, m___isfinited), F(___isnanf, m___isnanf), F(_feclearexcept, m_feclearexcept),
    F(_fetestexcept, m_fetestexcept), F(_fegetround, m_fegetround), F(_fesetround, m_fesetround),
    F(___udivti3, m___udivti3), F(___umodti3, m___umodti3), F(___divti3, m___divti3), F(___modti3, m___modti3),
    /* строки, числа, время */
    F(_strtok_r, m_strtok_r), F(_strsep, m_strsep), F(_strchrnul, m_strchrnul), F(_strnstr, m_strnstr),
    F(_rpmatch, m_rpmatch), F(_rindex, m_rindex), F(_div, m_div), F(_lldiv, m_lldiv), F(_rand_r, m_rand_r),
    F(_putenv, m_putenv), F(_creat, m_creat), F(_getlogin_r, m_getlogin_r), F(_ctermid_r, m_ctermid_r),
    F(_srandomdev, m_srandomdev), F(_arc4random_addrandom, m_arc4random_addrandom), F(_fmtcheck, m_fmtcheck),
    F(_asctime_r, m_asctime_r), F(_ctime_r, m_ctime_r), F(_ctime, m_ctime),
    F(_tzname, g_tzname), F(_timezone, &g_timezone), F(_daylight, &g_daylight),
    F(_mach_absolute_time, m_mach_absolute_time), F(_clock_gettime_nsec_np, m_clock_gettime_nsec_np),
    F(_mach_timebase_info, m_mach_timebase_info),
    /* Mach */
    F(_mach_task_self_, &g_mach_task_self), F(_mach_host_self, m_mach_host_self),
    F(_mach_port_deallocate, m_mach_port_deallocate), F(_pthread_threadid_np, m_pthread_threadid_np),
    F(_host_statistics64, m_kern_fail0), F(_host_statistics, m_kern_fail0), F(_host_info, m_kern_fail0),
    F(_host_processor_info, m_kern_fail0), F(_host_get_clock_service, m_kern_fail0), F(_clock_get_time, m_kern_fail0),
    F(_task_info, m_kern_fail0), F(_task_for_pid, m_kern_fail0), F(_task_threads, m_kern_fail0),
    F(_task_policy_set, m_kern_fail0), F(_vm_deallocate, m_kern_fail0), F(_vm_region_64, m_kern_fail0),
    F(_mach_vm_read_overwrite, m_kern_fail0), F(_mach_vm_region, m_kern_fail0), F(_mach_vm_write, m_kern_fail0),
    F(_mach_msg, m_kern_fail0), F(_semaphore_create, m_kern_fail0), F(_semaphore_destroy, m_kern_fail0),
    F(_semaphore_signal, m_kern_fail0), F(_semaphore_wait, m_kern_fail0), F(_semaphore_timedwait, m_kern_fail0),
    F(_mach_wait_until, m_mach_wait_until), F(_getloadavg, m_getloadavg),
    F(_backtrace, m_backtrace), F(_backtrace_symbols, m_backtrace_symbols), F(_backtrace_symbols_fd, m_backtrace_symbols_fd),
    F(_proc_pidinfo, m_zero), F(_proc_pidpath, m_zero), F(_proc_regionfilename, m_zero),
    /* malloc */
    F(_malloc_default_zone, m_malloc_default_zone), F(_malloc_size, m_malloc_size), F(_malloc_good_size, m_malloc_good_size),
    F(_malloc_zone_malloc, m_malloc_zone_malloc), F(_malloc_zone_realloc, m_malloc_zone_realloc),
    F(_malloc_zone_free, m_malloc_zone_free), F(_malloc_create_zone, m_malloc_create_zone),
    F(_malloc_set_zone_name, m_malloc_noop), F(_malloc_zone_register, m_malloc_noop),
    F(_malloc_zone_unregister, m_malloc_noop), F(_malloc_get_all_zones, m_malloc_get_all_zones),
    /* блокировки, логи */
    F(_os_unfair_lock_lock, m_os_unfair_lock_lock), F(_os_unfair_lock_trylock, m_os_unfair_lock_trylock),
    F(_os_unfair_lock_unlock, m_os_unfair_lock_unlock), F(__os_log_default, g_os_log),
    F(__os_log_impl, m_os_log_impl), F(_os_log_type_enabled, m_os_log_type_enabled),
    /* Blocks, dispatch */
    F(__NSConcreteStackBlock, g_block_stack), F(__NSConcreteGlobalBlock, g_block_global),
    F(__Block_object_assign, m__Block_object_assign), F(__Block_object_dispose, m__Block_object_dispose),
    F(__dispatch_main_q, g_main_q), F(_dispatch_queue_create, m_dispatch_queue_create),
    F(_dispatch_get_global_queue, m_dispatch_get_global_queue), F(_dispatch_release, m_dispatch_release),
    F(_dispatch_async, m_dispatch_async), F(_dispatch_sync, m_dispatch_sync), F(_dispatch_time, m_dispatch_time),
    F(_dispatch_semaphore_create, m_dispatch_semaphore_create), F(_dispatch_semaphore_signal, m_dispatch_semaphore_signal),
    F(_dispatch_semaphore_wait, m_dispatch_semaphore_wait), F(_dispatch_source_create, m_dispatch_source_create),
    F(_dispatch_resume, m_dispatch_data_noop), F(_dispatch_set_context, m_dispatch_data_noop),
    F(_dispatch_source_cancel, m_dispatch_data_noop), F(_dispatch_source_set_cancel_handler_f, m_dispatch_data_noop),
    F(_dispatch_source_set_event_handler_f, m_dispatch_data_noop), F(_dispatch_source_set_timer, m_dispatch_data_noop),
    F(__dispatch_source_type_timer, g_main_q), F(_dispatch_data_create, m_enosys_null),
    /* CommonCrypto */
    F(_CC_MD5_Init, m_CC_MD5_Init), F(_CC_MD5_Update, m_CC_MD5_Update), F(_CC_MD5_Final, m_CC_MD5_Final), F(_CC_MD5, m_CC_MD5),
    F(_CC_SHA1_Init, m_CC_SHA1_Init), F(_CC_SHA1_Update, m_CC_SHA1_Update), F(_CC_SHA1_Final, m_CC_SHA1_Final), F(_CC_SHA1, m_CC_SHA1),
    F(_CC_SHA256_Init, m_CC_SHA256_Init), F(_CC_SHA256_Update, m_CC_SHA256_Update), F(_CC_SHA256_Final, m_CC_SHA256_Final), F(_CC_SHA256, m_CC_SHA256),
    F(_CC_SHA384_Init, m_CC_SHA384_Init), F(_CC_SHA384_Update, m_CC_SHA384_Update), F(_CC_SHA384_Final, m_CC_SHA384_Final), F(_CC_SHA384, m_CC_SHA384),
    F(_CC_SHA512_Init, m_CC_SHA512_Init), F(_CC_SHA512_Update, m_CC_SHA512_Update), F(_CC_SHA512_Final, m_CC_SHA512_Final), F(_CC_SHA512, m_CC_SHA512),
    /* недоступное на Windows */
    F(_flock, m_flock), F(_lockf, m_lockf), F(_nice, m_nice), F(_sigwait, m_sigwait),
    F(_readv, m_readv), F(_writev, m_writev), F(_getpeereid, m_getpeereid), F(_sendfile, m_enosys),
    F(_shmget, m_enosys), F(_shmat, m_enosys_null), F(_shmdt, m_enosys), F(_shmctl, m_enosys),
    F(_semget, m_enosys), F(_semop, m_enosys), F(_semctl, m_enosys),
    F(_msgget, m_enosys), F(_msgsnd, m_enosys), F(_msgrcv, m_enosys), F(_msgctl, m_enosys), F(_ftok, m_enosys),
    F(_sem_open, m_enosys_null), F(_sem_close, m_enosys), F(_sem_unlink, m_enosys), F(_sem_post, m_enosys),
    F(_sem_wait, m_enosys), F(_sem_trywait, m_enosys), F(_shm_open, m_enosys), F(_shm_unlink, m_enosys),
    F(_kqueue, m_enosys), F(_kevent, m_enosys),
    F(_posix_openpt, m_enosys), F(_grantpt, m_enosys), F(_unlockpt, m_enosys), F(_ptsname, m_enosys_null),
    F(_ptsname_r, m_enosys), F(_openpty, m_enosys), F(_forkpty, m_enosys), F(_login_tty, m_enosys),
    F(_copyfile, m_enosys), F(_fcopyfile, m_enosys), F(_getattrlist, m_enotsup), F(_setattrlist, m_enotsup),
    F(_chflags, m_zero), F(_lchflags, m_zero), F(_fchflags, m_zero), F(_lutimes, m_zero),
    F(_fremovexattr, m_enotsup), F(_flistxattr, m_enotsup), F(_acl_delete_def_file, m_enotsup),
    F(_getcontext, m_enosys), F(_setcontext, m_enosys), F(_makecontext, m_enosys), F(_syscall, m_enosys),
    F(_connectx, m_enosys), F(_sethostname, m_enosys), F(_gethostuuid, m_enosys),
    F(_if_nameindex, m_enosys_null), F(_if_freenameindex, m_zero), F(_sockatmark, m_zero),
    F(_mbr_uid_to_uuid, m_enosys), F(_mbr_gid_to_uuid, m_enosys), F(_mbr_uuid_to_id, m_enosys),
    F(_sysctlnametomib, m_enosys), F(_pthread_cancel, m_zero),
    F(_pthread_condattr_init, m_pthread_cond_noop), F(_pthread_condattr_destroy, m_pthread_cond_noop),
    F(_pthread_condattr_setpshared, m_pthread_attr_noop), F(_pthread_mutexattr_setpshared, m_pthread_attr_noop),
    F(_pthread_atfork, m_pthread_atfork), F(_pthread_kill, m_pthread_kill), F(_pthread_getname_np, m_pthread_getname_np),
    F(_pthread_get_stackaddr_np, m_pthread_get_stackaddr_np), F(_pthread_get_stacksize_np, m_pthread_get_stacksize_np),
    F(_pthread_getschedparam, m_pthread_getschedparam), F(_pthread_setschedparam, m_zero),
    F(_pthread_attr_getschedparam, m_pthread_attr_getschedparam), F(_pthread_attr_setschedparam, m_zero),
    F(_pthread_attr_setscope, m_pthread_attr_noop), F(_pthread_attr_setinheritsched, m_pthread_attr_noop),
    F(_sched_get_priority_min, m_sched_get_priority_min), F(_sched_get_priority_max, m_sched_get_priority_max),
    F(_catopen, m_catclose_neg), F(_catgets, m_catgets), F(_hstrerror, m_hstrerror),
    F(_getprotobyname, m_getprotobyname), F(_getprotobynumber, m_getprotobynumber),
    F(_glob$INODE64, m_glob), F(_globfree, m_globfree),
    F(_in6addr_any, g_in6_any), F(_in6addr_loopback, g_in6_loop),
    F(_wcslcpy, m_wcslcpy), F(_wcslcat, m_wcslcat), F(_wcscasecmp, m_wcscasecmp), F(_wcsncasecmp, m_wcsncasecmp),
    /* вторая партия */
    F(_getpass, m_getpass), F(_readpassphrase, m_readpassphrase),
    F(_CCHmacInit, m_CCHmacInit), F(_CCHmacUpdate, m_CCHmacUpdate), F(_CCHmacFinal, m_CCHmacFinal),
    F(_CCKeyDerivationPBKDF, m_CCKeyDerivationPBKDF),
    F(_strtonum, m_strtonum), F(_strtoll_l, m_strtoll_l), F(_strtoull_l, m_strtoull_l), F(_strxfrm_l, m_strxfrm_l),
    F(_uuid_generate_time, m_uuid_generate_time), F(_initstate, m_initstate), F(_setstate, m_initstate),
    F(_macho_arch_name_for_cpu_type, m_macho_arch_name_for_cpu_type),
    F(_dbm_open, m_dbm_open), F(_dbm_close, m_zero), F(_dbm_clearerr, m_zero), F(_dbm_error, m_zero),
    F(_dbm_delete, m_enosys), F(_dbm_fetch, m_enosys), F(_dbm_firstkey, m_enosys), F(_dbm_nextkey, m_enosys), F(_dbm_store, m_enosys),
    F(__Unwind_Resume, m__Unwind_Resume), F(__Unwind_RaiseException, m__Unwind_RaiseException),
    F(__Unwind_DeleteException, m_zero), F(__Unwind_Backtrace, m_zero), F(__Unwind_GetIP, m_zero),
    F(__Unwind_GetIPInfo, m_zero), F(__Unwind_GetLanguageSpecificData, m_zero), F(__Unwind_GetRegionStart, m_zero),
    F(__Unwind_GetDataRelBase, m_zero), F(__Unwind_GetTextRelBase, m_zero), F(__Unwind_SetGR, m_zero), F(__Unwind_SetIP, m_zero),
    F(_preadv, m_enosys), F(_pwritev, m_enosys), F(_setpgrp, m_zero), F(_waitid, m_enosys),
    F(_posix_spawnattr_setbinpref_np, m_zero), F(_fsctl, m_enotsup), F(_crypt, m_enosys_null), F(_getttynam, m_enosys_null),
    F(_vsyslog, m_zero), F(_setrgid, m_zero), F(_setruid, m_zero), F(_innetgr, m_zero),
    F(_endfsent, m_zero), F(_setfsent, m_zero), F(_getfsent, m_enosys_null),
    F(_endhostent, m_zero), F(_sethostent, m_zero), F(_gethostent, m_enosys_null),
    F(_endnetent, m_zero), F(_setnetent, m_zero), F(_getnetent, m_enosys_null),
    F(_getnetbyname, m_enosys_null), F(_getnetbyaddr, m_enosys_null),
    F(_endprotoent, m_zero), F(_setprotoent, m_zero), F(_getprotoent, m_enosys_null),
    F(_acl_dup, m_enosys_null), F(_acl_from_text, m_enosys_null), F(_acl_to_text, m_enosys_null), F(_acl_valid, m_enotsup),
    F(_NSLookupAndBindSymbol, m_enosys_null), F(_NSModuleForSymbol, m_enosys_null), F(_NSLibraryNameForModule, m_enosys_null),
    F(__dyld_shared_cache_contains_path, m_zero),
    F(_thread_info, m_kern_fail0), F(_task_set_special_port, m_kern_fail0), F(_bootstrap_look_up_per_user, m_kern_fail0),
    F(_bootstrap_get_root, m_kern_fail0), F(_vm_page_size, &g_vm_page_size), F(_bootstrap_port, &g_bootstrap_port),
    { NULL, NULL }
};
