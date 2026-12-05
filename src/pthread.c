/*
 * pthread.c — pthread и TLS (thread-local variables) для macOS-кода.
 *
 * Типы pthread_* у Apple — непрозрачные структуры { long __sig; char __opaque[N]; }.
 * Мы держим нативные объекты Windows прямо внутри __opaque:
 *   SRWLOCK, CONDITION_VARIABLE и INIT_ONCE занимают по 8 байт и
 *   «статически инициализируются» нулём — ровно как PTHREAD_*_INITIALIZER,
 *   у которых всё, кроме __sig, нулевое. Поэтому ничего не надо выделять.
 *
 * Коды ошибок возвращаются в нумерации macOS (ETIMEDOUT = 60, а не 138).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "loader.h"
int *libsys_errno_ptr(void);

#define M_EPERM      1
#define M_ESRCH      3
#define M_EDEADLK    11
#define M_ENOMEM     12
#define M_EBUSY      16
#define M_EINVAL     22
#define M_EAGAIN     35
#define M_ETIMEDOUT  60

/* __sig из заголовков Apple */
#define SIG_MUTEX            0x4D555458   /* "MUTX" — после pthread_mutex_init */
#define SIG_MUTEX_INIT       0x32AAABA7   /* PTHREAD_MUTEX_INITIALIZER */
#define SIG_MUTEX_ERRCHK     0x32AAABA1   /* PTHREAD_ERRORCHECK_MUTEX_INITIALIZER */
#define SIG_MUTEX_RECURSIVE  0x32AAABA2   /* PTHREAD_RECURSIVE_MUTEX_INITIALIZER */
#define SIG_COND             0x434F4E44   /* "COND" */
#define SIG_ATTR             0x54484141   /* "THAA" */
#define SIG_MUTEXATTR        0x4D545841   /* "MTXA" */
#define SIG_RWLOCK           0x52574C4B   /* "RWLK" */

enum { MTX_NORMAL = 0, MTX_ERRORCHECK = 1, MTX_RECURSIVE = 2 };

/* Раскладки внутри непрозрачных структур Apple (размеры в комментариях — из SDK) */
typedef struct { int64_t sig; SRWLOCK lock; DWORD owner; uint32_t count; int32_t type; } mac_mutex;     /* 64 */
typedef struct { int64_t sig; int32_t type; } mac_mutexattr;                                            /* 16 */
typedef struct { int64_t sig; CONDITION_VARIABLE cv; } mac_cond;                                         /* 48 */
typedef struct { int64_t sig; INIT_ONCE once; } mac_once;                                                /* 16 */
typedef struct { int64_t sig; int32_t detach; int32_t pad; uint64_t stacksize; } mac_attr;              /* 64 */
typedef struct { int64_t sig; SRWLOCK lock; DWORD writer; } mac_rwlock;                                  /* 200 */
typedef struct { int64_t tv_sec; int64_t tv_nsec; } mac_timespec;

_Static_assert(sizeof(mac_mutex) <= 64, "pthread_mutex_t");
_Static_assert(sizeof(mac_cond) <= 48, "pthread_cond_t");
_Static_assert(sizeof(mac_once) <= 16, "pthread_once_t");
_Static_assert(sizeof(mac_attr) <= 64, "pthread_attr_t");

typedef void *(SYSV *mac_start_fn)(void *);
typedef void  (SYSV *mac_dtor_fn)(void *);
typedef void  (SYSV *mac_void_fn)(void);

/* ------------------------------------------------------------------ */
/* Потоки                                                              */
/* ------------------------------------------------------------------ */

typedef struct mthread {
    HANDLE        h;
    DWORD         tid;
    mac_start_fn  start;
    void         *arg;
    void         *ret;
    volatile LONG refs;     /* поток + (join или detach); освобождаем на нуле */
} mthread;

#define cur_thread (*(mthread **)&ts_get()->self)

#define MAX_KEYS 512
static struct { volatile LONG used; mac_dtor_fn dtor; } keys[MAX_KEYS];
#define tsd (ts_get()->tsd)

static void tsd_run_destructors(void)
{
    if (!tsd) return;
    for (int round = 0; round < 4; round++) {          /* PTHREAD_DESTRUCTOR_ITERATIONS */
        int any = 0;
        for (int k = 0; k < MAX_KEYS; k++) {
            void *v = tsd[k];
            if (v && keys[k].used && keys[k].dtor) {
                tsd[k] = NULL;
                keys[k].dtor(v);
                any = 1;
            }
        }
        if (!any) break;
    }
    free(tsd);
    tsd = NULL;
}

void tlv_thread_exit(void);

static void thread_release(mthread *t)
{
    if (InterlockedDecrement(&t->refs) == 0) {
        if (t->h) CloseHandle(t->h);
        free(t);
    }
}

static void thread_finish(mthread *t)
{
    tsd_run_destructors();
    tlv_thread_exit();
    thread_release(t);
    ts_release();
}

/* Потомок fork: тот же mthread, но поток Windows уже другой */
void pthread_after_fork_child(void)
{
    mthread *t = cur_thread;
    if (t) { t->tid = GetCurrentThreadId(); t->h = NULL; }
}

static DWORD WINAPI thread_entry(void *p)
{
    mthread *t = p;
    cur_thread = t;
    t->ret = t->start(t->arg);
    thread_finish(t);
    return 0;
}

static mthread *self_thread(void)
{
    if (!cur_thread) {          /* поток, созданный не нами (например, главный) */
        mthread *t = calloc(1, sizeof *t);
        t->tid = GetCurrentThreadId();
        t->refs = 1;            /* никогда не освобождается */
        cur_thread = t;
    }
    return cur_thread;
}

SYSV static int m_pthread_create(mthread **out, const mac_attr *attr, mac_start_fn start, void *arg)
{
    mthread *t = calloc(1, sizeof *t);
    if (!t) return M_EAGAIN;
    t->start = start;
    t->arg = arg;
    int detached = attr && attr->sig == SIG_ATTR && attr->detach == 2;
    t->refs = detached ? 1 : 2;
    /* 512 КБ — размер стека вторичных потоков на macOS; выделяем сразу целиком */
    SIZE_T stack = (attr && attr->sig == SIG_ATTR && attr->stacksize) ? attr->stacksize : 512 * 1024;
    t->h = CreateThread(NULL, stack, thread_entry, t, CREATE_SUSPENDED, &t->tid);
    if (!t->h) { free(t); return M_EAGAIN; }
    *out = t;
    ResumeThread(t->h);
    return 0;
}

SYSV static int m_pthread_join(mthread *t, void **ret)
{
    if (!t || !t->h) return M_ESRCH;
    if (t == cur_thread) return M_EDEADLK;
    WaitForSingleObject(t->h, INFINITE);
    if (ret) *ret = t->ret;
    thread_release(t);
    return 0;
}

SYSV static int m_pthread_detach(mthread *t)
{
    if (!t) return M_ESRCH;
    thread_release(t);
    return 0;
}

SYSV static void m_pthread_exit(void *ret)
{
    mthread *t = self_thread();
    t->ret = ret;
    thread_finish(t);
    ExitThread(0);
}

SYSV static mthread *m_pthread_self(void) { return self_thread(); }
SYSV static int m_pthread_equal(mthread *a, mthread *b) { return a == b; }

SYSV static int m_pthread_setname_np(const char *name)
{
    /* SetThreadDescription есть только в Windows 10 1607+, ищем динамически */
    static HRESULT (WINAPI *set_desc)(HANDLE, PCWSTR);
    static int looked;
    if (!looked) {
        set_desc = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadDescription");
        looked = 1;
    }
    if (set_desc) {
        wchar_t *w = u8_to_w(name);
        set_desc(GetCurrentThread(), w);
        free(w);
    }
    return 0;
}

SYSV static int m_sched_yield(void) { SwitchToThread(); return 0; }

/* --- атрибуты потока --- */

SYSV static int m_pthread_attr_init(mac_attr *a) { memset(a, 0, sizeof *a); a->sig = SIG_ATTR; a->detach = 1; return 0; }
SYSV static int m_pthread_attr_destroy(mac_attr *a) { a->sig = 0; return 0; }
SYSV static int m_pthread_attr_setdetachstate(mac_attr *a, int s)
{
    if (s != 1 && s != 2) return M_EINVAL;
    a->detach = s;
    return 0;
}
SYSV static int m_pthread_attr_getdetachstate(const mac_attr *a, int *s) { *s = a->detach; return 0; }
SYSV static int m_pthread_attr_setstacksize(mac_attr *a, size_t sz)
{
    if (sz < 16384) return M_EINVAL;   /* PTHREAD_STACK_MIN на macOS */
    a->stacksize = sz;
    return 0;
}
SYSV static int m_pthread_attr_getstacksize(const mac_attr *a, size_t *sz) { *sz = a->stacksize ? a->stacksize : 512 * 1024; return 0; }

/* ------------------------------------------------------------------ */
/* Мьютексы                                                            */
/* ------------------------------------------------------------------ */

static int mutex_type(mac_mutex *m)
{
    /* статические инициализаторы различаются только __sig */
    if (m->sig == SIG_MUTEX_RECURSIVE) { m->type = MTX_RECURSIVE; m->sig = SIG_MUTEX; }
    else if (m->sig == SIG_MUTEX_ERRCHK) { m->type = MTX_ERRORCHECK; m->sig = SIG_MUTEX; }
    return m->type;
}

SYSV static int m_pthread_mutexattr_init(mac_mutexattr *a) { a->sig = SIG_MUTEXATTR; a->type = MTX_NORMAL; return 0; }
SYSV static int m_pthread_mutexattr_destroy(mac_mutexattr *a) { a->sig = 0; return 0; }
SYSV static int m_pthread_mutexattr_settype(mac_mutexattr *a, int t)
{
    if (t < 0 || t > 2) return M_EINVAL;
    a->type = t;
    return 0;
}
SYSV static int m_pthread_mutexattr_gettype(const mac_mutexattr *a, int *t) { *t = a->type; return 0; }

SYSV static int m_pthread_mutex_init(mac_mutex *m, const mac_mutexattr *a)
{
    memset(m, 0, sizeof *m);
    m->sig = SIG_MUTEX;
    m->type = (a && a->sig == SIG_MUTEXATTR) ? a->type : MTX_NORMAL;
    InitializeSRWLock(&m->lock);
    return 0;
}

SYSV static int m_pthread_mutex_destroy(mac_mutex *m)
{
    if (m->owner) return M_EBUSY;
    m->sig = 0;
    return 0;
}

SYSV static int m_pthread_mutex_lock(mac_mutex *m)
{
    int type = mutex_type(m);
    DWORD me = GetCurrentThreadId();
    if (m->owner == me) {                  /* owner == me может записать только этот же поток */
        if (type == MTX_RECURSIVE) { m->count++; return 0; }
        if (type == MTX_ERRORCHECK) return M_EDEADLK;
    }
    AcquireSRWLockExclusive(&m->lock);
    m->owner = me;
    m->count = 1;
    return 0;
}

SYSV static int m_pthread_mutex_trylock(mac_mutex *m)
{
    int type = mutex_type(m);
    DWORD me = GetCurrentThreadId();
    if (m->owner == me && type == MTX_RECURSIVE) { m->count++; return 0; }
    if (!TryAcquireSRWLockExclusive(&m->lock)) return M_EBUSY;
    m->owner = me;
    m->count = 1;
    return 0;
}

SYSV static int m_pthread_mutex_unlock(mac_mutex *m)
{
    int type = mutex_type(m);
    if (m->owner != GetCurrentThreadId()) {
        if (type != MTX_NORMAL) return M_EPERM;
    }
    if (type == MTX_RECURSIVE && --m->count > 0) return 0;
    m->owner = 0;
    m->count = 0;
    ReleaseSRWLockExclusive(&m->lock);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Условные переменные                                                 */
/* ------------------------------------------------------------------ */

SYSV static int m_pthread_cond_init(mac_cond *c, const void *attr)
{
    (void)attr;
    c->sig = SIG_COND;
    InitializeConditionVariable(&c->cv);
    return 0;
}
SYSV static int m_pthread_cond_destroy(mac_cond *c) { c->sig = 0; return 0; }
SYSV static int m_pthread_cond_signal(mac_cond *c) { WakeConditionVariable(&c->cv); return 0; }
SYSV static int m_pthread_cond_broadcast(mac_cond *c) { WakeAllConditionVariable(&c->cv); return 0; }

static int cond_wait_ms(mac_cond *c, mac_mutex *m, DWORD ms)
{
    uint32_t saved = m->count;
    DWORD me = GetCurrentThreadId();
    m->owner = 0;                          /* на время ожидания мьютекс не наш */
    BOOL ok = SleepConditionVariableSRW(&c->cv, &m->lock, ms, 0);
    DWORD err = ok ? 0 : GetLastError();
    m->owner = me;
    m->count = saved;
    return (!ok && err == ERROR_TIMEOUT) ? M_ETIMEDOUT : 0;
}

SYSV static int m_pthread_cond_wait(mac_cond *c, mac_mutex *m) { return cond_wait_ms(c, m, INFINITE); }

static int64_t now_realtime_ns(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    int64_t t = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;   /* 100 нс от 1601 */
    return (t - 116444736000000000LL) * 100;
}

SYSV static int m_pthread_cond_timedwait(mac_cond *c, mac_mutex *m, const mac_timespec *abs)
{
    int64_t deadline = abs->tv_sec * 1000000000LL + abs->tv_nsec;
    int64_t left = deadline - now_realtime_ns();
    DWORD ms = left <= 0 ? 0 : (DWORD)((left + 999999) / 1000000);
    return cond_wait_ms(c, m, ms);
}

SYSV static int m_pthread_cond_timedwait_relative_np(mac_cond *c, mac_mutex *m, const mac_timespec *rel)
{
    int64_t ns = rel->tv_sec * 1000000000LL + rel->tv_nsec;
    DWORD ms = ns <= 0 ? 0 : (DWORD)((ns + 999999) / 1000000);
    return cond_wait_ms(c, m, ms);
}

/* ------------------------------------------------------------------ */
/* rwlock                                                              */
/* ------------------------------------------------------------------ */

SYSV static int m_pthread_rwlock_init(mac_rwlock *l, const void *attr)
{
    (void)attr;
    memset(l, 0, sizeof *l);
    l->sig = SIG_RWLOCK;
    return 0;
}
SYSV static int m_pthread_rwlock_destroy(mac_rwlock *l) { l->sig = 0; return 0; }
SYSV static int m_pthread_rwlock_rdlock(mac_rwlock *l) { AcquireSRWLockShared(&l->lock); return 0; }
SYSV static int m_pthread_rwlock_tryrdlock(mac_rwlock *l) { return TryAcquireSRWLockShared(&l->lock) ? 0 : M_EBUSY; }
SYSV static int m_pthread_rwlock_wrlock(mac_rwlock *l)
{
    AcquireSRWLockExclusive(&l->lock);
    l->writer = GetCurrentThreadId();
    return 0;
}
SYSV static int m_pthread_rwlock_trywrlock(mac_rwlock *l)
{
    if (!TryAcquireSRWLockExclusive(&l->lock)) return M_EBUSY;
    l->writer = GetCurrentThreadId();
    return 0;
}
SYSV static int m_pthread_rwlock_unlock(mac_rwlock *l)
{
    /* SRWLOCK требует знать, каким способом его взяли */
    if (l->writer == GetCurrentThreadId()) {
        l->writer = 0;
        ReleaseSRWLockExclusive(&l->lock);
    } else {
        ReleaseSRWLockShared(&l->lock);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* once и ключи                                                        */
/* ------------------------------------------------------------------ */

static BOOL CALLBACK once_tramp(PINIT_ONCE o, PVOID param, PVOID *ctx)
{
    (void)o; (void)ctx;
    ((mac_void_fn)param)();
    return TRUE;
}

SYSV static int m_pthread_once(mac_once *o, mac_void_fn fn)
{
    InitOnceExecuteOnce(&o->once, once_tramp, (PVOID)fn, NULL);
    return 0;
}

SYSV static int m_pthread_key_create(uint64_t *key, mac_dtor_fn dtor)
{
    for (int k = 0; k < MAX_KEYS; k++) {
        if (InterlockedCompareExchange(&keys[k].used, 1, 0) == 0) {
            keys[k].dtor = dtor;
            *key = k;
            return 0;
        }
    }
    return M_EAGAIN;
}

SYSV static int m_pthread_key_delete(uint64_t key)
{
    if (key >= MAX_KEYS || !keys[key].used) return M_EINVAL;
    keys[key].dtor = NULL;
    InterlockedExchange(&keys[key].used, 0);
    return 0;
}

SYSV static void *m_pthread_getspecific(uint64_t key)
{
    return (tsd && key < MAX_KEYS) ? tsd[key] : NULL;
}

SYSV static int m_pthread_setspecific(uint64_t key, const void *v)
{
    if (key >= MAX_KEYS || !keys[key].used) return M_EINVAL;
    if (!tsd && !(tsd = calloc(MAX_KEYS, sizeof(void *)))) return M_ENOMEM;
    tsd[key] = (void *)v;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Время, нужное потоковому коду                                       */
/* ------------------------------------------------------------------ */

SYSV static int m_clock_gettime(int clk, mac_timespec *ts)
{
    if (clk == 0) {                        /* CLOCK_REALTIME */
        int64_t ns = now_realtime_ns();
        ts->tv_sec = ns / 1000000000LL; ts->tv_nsec = ns % 1000000000LL;
        return 0;
    }
    /* CLOCK_MONOTONIC (6), CLOCK_MONOTONIC_RAW (4), CLOCK_UPTIME_RAW (8) */
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    ts->tv_sec = c.QuadPart / f.QuadPart;
    ts->tv_nsec = (int64_t)((c.QuadPart % f.QuadPart) * 1000000000LL / f.QuadPart);
    return 0;
}

typedef struct { int64_t tv_sec; int32_t tv_usec; } mac_timeval;   /* suseconds_t — 32 бита */

SYSV static int m_gettimeofday(mac_timeval *tv, void *tz)
{
    (void)tz;
    int64_t ns = now_realtime_ns();
    tv->tv_sec = ns / 1000000000LL;
    tv->tv_usec = (int32_t)(ns % 1000000000LL / 1000);
    return 0;
}

SYSV static int m_nanosleep(const mac_timespec *req, mac_timespec *rem)
{
    ULONGLONG ms = (ULONGLONG)req->tv_sec * 1000 + (ULONGLONG)(req->tv_nsec + 999999) / 1000000;
    ULONGLONG end = GetTickCount64() + ms;
    if (sig_wait(0, NULL, (DWORD)ms) == (DWORD)-1) {      /* прервал сигнал */
        ULONGLONG now = GetTickCount64(), left = now < end ? end - now : 0;
        if (rem) { rem->tv_sec = (int64_t)(left / 1000); rem->tv_nsec = (int64_t)(left % 1000) * 1000000; }
        *libsys_errno_ptr() = 4;
        return -1;
    }
    if (rem) rem->tv_sec = rem->tv_nsec = 0;
    return 0;
}

SYSV static long long m_sysconf(int name)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    switch (name) {
    case 29: return si.dwPageSize;                 /* _SC_PAGESIZE */
    case 57: case 58: return si.dwNumberOfProcessors;   /* _SC_NPROCESSORS_CONF / _ONLN */
    default: return -1;
    }
}

/* ------------------------------------------------------------------ */
/* TLS: __thread / _Thread_local в Mach-O                              */
/* ------------------------------------------------------------------ */
/*
 * Каждая TLS-переменная описана дескриптором в секции __thread_vars:
 *     struct { void *(*thunk)(desc *); unsigned long key; unsigned long offset; }
 * Код обращается к переменной так:  movq _var@TLVP(%rip), %rdi ; call *(%rdi)
 * и получает в rax её адрес в текущем потоке. Линковщик кладёт в thunk
 * адрес _tlv_bootstrap, а dyld при загрузке подменяет его на tlv_get_addr.
 * Начальные значения — шаблон из секций __thread_data + __thread_bss.
 */

#define MAX_TLV_IMAGES 8
static struct { const uint8_t *tmpl; size_t size, align; } tlv_images[MAX_TLV_IMAGES];
static int n_tlv_images;
#define tlv_blocks (ts_get()->tlv_blocks)

int tlv_register(const void *tmpl, size_t size, size_t align)
{
    if (n_tlv_images >= MAX_TLV_IMAGES) return -1;
    tlv_images[n_tlv_images].tmpl = tmpl;
    tlv_images[n_tlv_images].size = size;
    tlv_images[n_tlv_images].align = align < 16 ? 16 : align;
    return n_tlv_images++;
}

typedef struct { void *thunk; uint64_t key; uint64_t offset; } tlv_desc;

/* Вызывается из ассемблерного m_tlv_get_addr (thunks.S) */
void *tlv_lookup(tlv_desc *d)
{
    uint8_t *b = tlv_blocks[d->key];
    if (!b) {
        size_t sz = tlv_images[d->key].size ? tlv_images[d->key].size : 1;
        b = ml_memalign(tlv_images[d->key].align, sz);
        if (!b) { fprintf(stderr, "vdk: нет памяти под TLS\n"); macload_exit_process(134); }
        memcpy(b, tlv_images[d->key].tmpl, tlv_images[d->key].size);
        tlv_blocks[d->key] = b;
    }
    return b + d->offset;
}

void tlv_thread_exit(void)
{
    for (int i = 0; i < n_tlv_images; i++) {
        ml_free(tlv_blocks[i]);
        tlv_blocks[i] = NULL;
    }
}

SYSV static void m_tlv_bootstrap(void)
{
    fprintf(stderr, "vdk: TLS-переменная не инициализирована загрузчиком\n");
    macload_exit_process(134);
}

/* ------------------------------------------------------------------ */
/* Таблица экспорта (подключается в libsystem.c)                      */
/* ------------------------------------------------------------------ */

void m_tlv_get_addr(void);

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry pthread_shims[] = {
    F(_pthread_create, m_pthread_create),
    F(_pthread_join, m_pthread_join),
    F(_pthread_detach, m_pthread_detach),
    F(_pthread_exit, m_pthread_exit),
    F(_pthread_self, m_pthread_self),
    F(_pthread_equal, m_pthread_equal),
    F(_pthread_setname_np, m_pthread_setname_np),
    F(_pthread_attr_init, m_pthread_attr_init),
    F(_pthread_attr_destroy, m_pthread_attr_destroy),
    F(_pthread_attr_setdetachstate, m_pthread_attr_setdetachstate),
    F(_pthread_attr_getdetachstate, m_pthread_attr_getdetachstate),
    F(_pthread_attr_setstacksize, m_pthread_attr_setstacksize),
    F(_pthread_attr_getstacksize, m_pthread_attr_getstacksize),
    F(_pthread_mutexattr_init, m_pthread_mutexattr_init),
    F(_pthread_mutexattr_destroy, m_pthread_mutexattr_destroy),
    F(_pthread_mutexattr_settype, m_pthread_mutexattr_settype),
    F(_pthread_mutexattr_gettype, m_pthread_mutexattr_gettype),
    F(_pthread_mutex_init, m_pthread_mutex_init),
    F(_pthread_mutex_destroy, m_pthread_mutex_destroy),
    F(_pthread_mutex_lock, m_pthread_mutex_lock),
    F(_pthread_mutex_trylock, m_pthread_mutex_trylock),
    F(_pthread_mutex_unlock, m_pthread_mutex_unlock),
    F(_pthread_cond_init, m_pthread_cond_init),
    F(_pthread_cond_destroy, m_pthread_cond_destroy),
    F(_pthread_cond_signal, m_pthread_cond_signal),
    F(_pthread_cond_broadcast, m_pthread_cond_broadcast),
    F(_pthread_cond_wait, m_pthread_cond_wait),
    F(_pthread_cond_timedwait, m_pthread_cond_timedwait),
    F(_pthread_cond_timedwait_relative_np, m_pthread_cond_timedwait_relative_np),
    F(_pthread_rwlock_init, m_pthread_rwlock_init),
    F(_pthread_rwlock_destroy, m_pthread_rwlock_destroy),
    F(_pthread_rwlock_rdlock, m_pthread_rwlock_rdlock),
    F(_pthread_rwlock_tryrdlock, m_pthread_rwlock_tryrdlock),
    F(_pthread_rwlock_wrlock, m_pthread_rwlock_wrlock),
    F(_pthread_rwlock_trywrlock, m_pthread_rwlock_trywrlock),
    F(_pthread_rwlock_unlock, m_pthread_rwlock_unlock),
    F(_pthread_once, m_pthread_once),
    F(_pthread_key_create, m_pthread_key_create),
    F(_pthread_key_delete, m_pthread_key_delete),
    F(_pthread_getspecific, m_pthread_getspecific),
    F(_pthread_setspecific, m_pthread_setspecific),
    F(_sched_yield, m_sched_yield),
    F(_clock_gettime, m_clock_gettime),
    F(_gettimeofday, m_gettimeofday),
    F(_nanosleep, m_nanosleep),
    F(_sysconf, m_sysconf),
    F(__tlv_bootstrap, m_tlv_bootstrap),
    { NULL, NULL }
};
