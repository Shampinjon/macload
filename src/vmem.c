/*
 * vmem.c — память процесса, которую можно скопировать при fork().
 *
 * fork() в стиле Cygwin: потомок — новый macload.exe, в который родитель
 * переписывает свою память по ТЕМ ЖЕ адресам. Поэтому всё, что живёт
 * дольше вызова (образы Mach-O, куча, стек программы, наши структуры),
 * должно лежать в известных местах:
 *
 *   - «арена» — большой регион, зарезервированный по фиксированному адресу
 *     в каждом процессе macload сразу при старте. Внутри неё — куча (наш
 *     malloc), стек программы, образы .dylib, заглушки;
 *   - отдельные регионы вне арены (главный образ на родном 0x100000000)
 *     перечислены в списке g_vm.extra;
 *   - глобальные переменные macload — секции .mldata/.mlbss нашего .exe
 *     (Makefile переименовывает .data/.bss наших объектных файлов).
 *
 * Куча msvcrt и состояние CRT не копируются: потомок получает свои,
 * свежие. Поэтому наш код выделяет память только через ml_malloc
 * (loader.h подменяет malloc/free/... макросами).
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "loader.h"

/* Переменные, которые у каждого процесса свои (не копируются при fork) */
NOFORK static void *(__cdecl *crt_malloc)(size_t);
NOFORK static void  (__cdecl *crt_free)(void *);
NOFORK static size_t (__cdecl *crt_msize)(void *);
NOFORK DWORD g_tls_index = TLS_OUT_OF_INDEXES;

#define VM_SIZE   (64ull << 30)          /* 64 ГБ адресного пространства — только резерв */
#define VM_GRAN   (64u << 10)            /* гранулярность VirtualAlloc */
#define MAX_EXTRA 256
#define MAX_FREE_BIG 512

static const uintptr_t vm_bases[] = {
    0x0000060000000000ull, 0x0000050000000000ull, 0x0000040000000000ull, 0x0000030000000000ull,
};

struct vm_state {
    uintptr_t base, top, end;            /* арена: [base, top) выдано, до end — резерв */
    int active;                          /* malloc уже работает через арену */
    SRWLOCK lock;
    struct { uintptr_t addr; size_t size; } extra[MAX_EXTRA];
    int nextra;
    /* освобождённые большие регионы: переиспользуем */
    struct { uintptr_t addr; size_t size; } freebig[MAX_FREE_BIG];
    int nfreebig;
    uint64_t committed, limit;           /* занято в арене / потолок (MACLOAD_MAX_MEM_MB, по умолчанию 12 ГБ) */
    int limit_reported;
};
static struct vm_state g_vm;

static void crt_resolve(void)
{
    if (crt_malloc) return;
    HMODULE m = GetModuleHandleA("msvcrt.dll");
    crt_malloc = (void *)GetProcAddress(m, "malloc");
    crt_free   = (void *)GetProcAddress(m, "free");
    crt_msize  = (void *)GetProcAddress(m, "_msize");
}

uintptr_t vm_base(void) { return g_vm.base; }

/* Резерв арены. want = 0 — выбрать адрес самим (родитель), иначе — точно
 * этот (потомок fork). Вызывается до любых ml_malloc. */
int vm_init(uintptr_t want)
{
    crt_resolve();
    if (g_tls_index == TLS_OUT_OF_INDEXES) g_tls_index = TlsAlloc();
    for (size_t i = 0; i < sizeof vm_bases / sizeof vm_bases[0]; i++) {
        uintptr_t b = want ? want : vm_bases[i];
        void *p = VirtualAlloc((void *)b, VM_SIZE, MEM_RESERVE, PAGE_NOACCESS);
        if (p == (void *)b) {
            g_vm.base = g_vm.top = b;
            g_vm.end = b + VM_SIZE;
            return 0;
        }
        if (p) VirtualFree(p, 0, MEM_RELEASE);
        if (want) return -1;
    }
    return -1;
}

void vm_activate(void) { if (g_vm.base) g_vm.active = 1; }

static size_t round_gran(size_t n) { return (n + VM_GRAN - 1) & ~(size_t)(VM_GRAN - 1); }

/* Регион из арены (или откуда дадут, если арены нет) */
void *vm_alloc(size_t size, DWORD prot)
{
    size = round_gran(size ? size : 1);
    if (!g_vm.base) return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, prot);
    AcquireSRWLockExclusive(&g_vm.lock);
    if (!g_vm.limit) {
        const char *e = getenv("MACLOAD_MAX_MEM_MB");
        g_vm.limit = (e && *e ? (uint64_t)atoll(e) : 12288ull) << 20;
    }
    if (g_vm.committed + size > g_vm.limit) {
        /* программа «зациклилась» на выделении памяти: останавливаем её, а не весь компьютер */
        if (!g_vm.limit_reported) {
            g_vm.limit_reported = 1;
            ReleaseSRWLockExclusive(&g_vm.lock);
            fprintf(stderr, "vdk: программа заняла больше %llu МБ памяти — отказ в выделении (лимит MACLOAD_MAX_MEM_MB)\n",
                    (unsigned long long)(g_vm.limit >> 20));
            memprof_dump(stderr);
            AcquireSRWLockExclusive(&g_vm.lock);
        }
        ReleaseSRWLockExclusive(&g_vm.lock);
        return NULL;
    }
    uintptr_t a = 0;
    for (int i = 0; i < g_vm.nfreebig; i++) {
        if (g_vm.freebig[i].size >= size && g_vm.freebig[i].size <= size * 2) {
            a = g_vm.freebig[i].addr;
            size = g_vm.freebig[i].size;
            g_vm.freebig[i] = g_vm.freebig[--g_vm.nfreebig];
            break;
        }
    }
    if (!a && g_vm.top + size <= g_vm.end) { a = g_vm.top; g_vm.top += size; }
    ReleaseSRWLockExclusive(&g_vm.lock);
    if (!a) return NULL;
    if (!VirtualAlloc((void *)a, size, MEM_COMMIT, prot)) return NULL;
    AcquireSRWLockExclusive(&g_vm.lock);
    g_vm.committed += size;
    ReleaseSRWLockExclusive(&g_vm.lock);
    return (void *)a;
}

void vm_free(void *p, size_t size)
{
    uintptr_t a = (uintptr_t)p;
    size = round_gran(size);
    if (a < g_vm.base || a >= g_vm.end) { VirtualFree(p, 0, MEM_RELEASE); return; }
    VirtualFree(p, size, MEM_DECOMMIT);
    AcquireSRWLockExclusive(&g_vm.lock);
    g_vm.committed = g_vm.committed > size ? g_vm.committed - size : 0;
    if (g_vm.nfreebig < MAX_FREE_BIG) {
        g_vm.freebig[g_vm.nfreebig].addr = a;
        g_vm.freebig[g_vm.nfreebig].size = size;
        g_vm.nfreebig++;
    }
    ReleaseSRWLockExclusive(&g_vm.lock);
}

/* Регион вне арены (главный образ на родном адресе) — запомнить для fork */
void vm_track(void *addr, size_t size)
{
    AcquireSRWLockExclusive(&g_vm.lock);
    if (g_vm.nextra < MAX_EXTRA) {
        g_vm.extra[g_vm.nextra].addr = (uintptr_t)addr;
        g_vm.extra[g_vm.nextra].size = size;
        g_vm.nextra++;
    }
    ReleaseSRWLockExclusive(&g_vm.lock);
}

/* ------------------------------------------------------------------ */
/* malloc                                                              */
/* ------------------------------------------------------------------ */
/*
 * Простой аллокатор с классами размеров. Перед каждым блоком — заголовок
 * 16 байт: полезный размер, метка и смещение до начала «настоящего» блока
 * (для выровненных выделений). Мелкие блоки (до 64 КБ) — списки свободных
 * по классам; крупные — отдельные регионы арены.
 */
#define MAGIC_SMALL 0x4D4C534Du    /* "MLSM" */
#define MAGIC_BIG   0x4D4C4247u    /* "MLBG" */
#define SMALL_MAX   (64u << 10)
#define NCLASS      64
#define POOL_SIZE   (1u << 20)

typedef struct { size_t size; uint32_t magic; uint32_t off; } hdr_t;
_Static_assert(sizeof(hdr_t) == 16, "hdr");

static struct {
    void *freel[NCLASS];
    uint8_t *pool, *pool_end;
    SRWLOCK lock;
} g_heap;

static size_t class_size[NCLASS];
static int nclass;

static void classes_init(void)
{
    if (nclass) return;
    size_t s = 16;
    while (s <= 128) { class_size[nclass++] = s; s += 16; }
    for (size_t p = 128; p < SMALL_MAX; p *= 2)
        for (int k = 1; k <= 4; k++) class_size[nclass++] = p + p / 4 * k;
}

static int class_of(size_t n)
{
    if (n <= 128) return n ? (int)((n + 15) / 16) - 1 : 0;
    int lo = 8, hi = nclass - 1;                 /* бинарный поиск */
    while (lo < hi) { int m = (lo + hi) / 2; if (class_size[m] >= n) hi = m; else lo = m + 1; }
    return lo;
}

static int in_arena(const void *p)
{
    return g_vm.base && (uintptr_t)p >= g_vm.base && (uintptr_t)p < g_vm.end;
}

static void *arena_malloc(size_t n)
{
    classes_init();
    if (n <= SMALL_MAX - 16) {
        int c = class_of(n);
        size_t cs = class_size[c];
        AcquireSRWLockExclusive(&g_heap.lock);
        hdr_t *h;
        if (g_heap.freel[c]) {
            void *u = g_heap.freel[c];
            g_heap.freel[c] = *(void **)u;
            h = (hdr_t *)u - 1;
        } else {
            if (!g_heap.pool || g_heap.pool + cs + 16 > g_heap.pool_end) {
                uint8_t *np = vm_alloc(POOL_SIZE, PAGE_READWRITE);
                if (!np) { ReleaseSRWLockExclusive(&g_heap.lock); return NULL; }
                g_heap.pool = np;
                g_heap.pool_end = np + POOL_SIZE;
            }
            h = (hdr_t *)g_heap.pool;
            g_heap.pool += cs + 16;
        }
        ReleaseSRWLockExclusive(&g_heap.lock);
        h->size = cs; h->magic = MAGIC_SMALL; h->off = 0;
        return h + 1;
    }
    size_t total = round_gran(n + 16);
    hdr_t *h = vm_alloc(total, PAGE_READWRITE);
    if (!h) return NULL;
    h->size = total - 16; h->magic = MAGIC_BIG; h->off = 0;
    return h + 1;
}

static hdr_t *hdr_of(void *p)
{
    hdr_t *h = (hdr_t *)p - 1;
    if (h->off) h = (hdr_t *)((uint8_t *)h - h->off);
    return h;
}

static void arena_free(void *p)
{
    hdr_t *h = hdr_of(p);
    if (h->magic == MAGIC_BIG) { h->magic = 0; vm_free(h, h->size + 16); return; }
    if (h->magic != MAGIC_SMALL) {
        fprintf(stderr, "vdk: free() испорченного или чужого блока %p\n", p);
        return;
    }
    int c = class_of(h->size);
    void *u = h + 1;
    AcquireSRWLockExclusive(&g_heap.lock);
    *(void **)u = g_heap.freel[c];
    g_heap.freel[c] = u;
    ReleaseSRWLockExclusive(&g_heap.lock);
}

void *ml_malloc(size_t n)
{
    if (!g_vm.active) { crt_resolve(); return crt_malloc(n ? n : 1); }
    return arena_malloc(n);
}

void ml_free(void *p)
{
    if (!p) return;
    if (in_arena(p)) arena_free(p);
    else { crt_resolve(); crt_free(p); }
}

size_t ml_usable_size(const void *p)
{
    if (!p) return 0;
    if (!in_arena(p)) { crt_resolve(); return crt_msize((void *)p); }
    hdr_t *u = (hdr_t *)p - 1, *h = hdr_of((void *)p);
    return h->size - ((uint8_t *)u - (uint8_t *)h);
}

void *ml_calloc(size_t a, size_t b)
{
    if (b && a > (size_t)-1 / b) return NULL;
    void *p = ml_malloc(a * b);
    if (p) memset(p, 0, a * b);
    return p;
}

void *ml_realloc(void *p, size_t n)
{
    if (!p) return ml_malloc(n);
    if (!n) { ml_free(p); return NULL; }
    size_t have = ml_usable_size(p);
    if (in_arena(p) && n <= have && n >= have / 4) return p;
    void *q = ml_malloc(n);
    if (!q) return NULL;
    memcpy(q, p, have < n ? have : n);
    ml_free(p);
    return q;
}

void *ml_memalign(size_t align, size_t n)
{
    if (align <= 16) return ml_malloc(n);
    uint8_t *raw = ml_malloc(n + align + 16);
    if (!raw) return NULL;
    if (!in_arena(raw)) return raw;           /* до активации арены — не бывает */
    uintptr_t u = ((uintptr_t)raw + 16 + align - 1) & ~(uintptr_t)(align - 1);
    if (u == (uintptr_t)raw) return raw;
    hdr_t *h = (hdr_t *)u - 1;
    hdr_t *real = (hdr_t *)raw - 1;
    h->magic = real->magic;
    h->size = 0;
    h->off = (uint32_t)((uint8_t *)h - (uint8_t *)real);
    return (void *)u;
}

char *ml_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = ml_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

wchar_t *ml_wcsdup(const wchar_t *s)
{
    size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t *d = ml_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ------------------------------------------------------------------ */
/* Состояние потока                                                    */
/* ------------------------------------------------------------------ */

tstate *ts_get(void)
{
    tstate *t = TlsGetValue(g_tls_index);
    if (!t) {
        t = ml_calloc(1, sizeof *t);
        TlsSetValue(g_tls_index, t);
    }
    return t;
}

void ts_set(tstate *t) { TlsSetValue(g_tls_index, t); }

void ts_release(void)
{
    tstate *t = TlsGetValue(g_tls_index);
    if (t) { TlsSetValue(g_tls_index, NULL); ml_free(t); }
}

/* ------------------------------------------------------------------ */
/* Копирование памяти в потомка fork()                                 */
/* ------------------------------------------------------------------ */

/* Секции нашего .exe с копируемыми глобальными переменными */
static void exe_section(const char *name, uintptr_t *addr, size_t *size)
{
    uint8_t *base = (uint8_t *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    *addr = 0; *size = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (!strncmp((const char *)s[i].Name, name, 8)) {
            *addr = (uintptr_t)base + s[i].VirtualAddress;
            *size = s[i].Misc.VirtualSize;
        }
}

int vm_fork_ready(void)
{
    uintptr_t a; size_t n;
    exe_section(".mlbss", &a, &n);
    return g_vm.active && a != 0;
}

/* Скопировать закоммиченные страницы [lo, hi) в процесс child.
 * reserve — регион вне арены: в потомке его ещё надо зарезервировать.
 * Из [skip_lo, skip_hi) только коммитим без копирования (неиспользуемый стек). */
static int copy_range(HANDLE child, uintptr_t lo, uintptr_t hi, int reserve,
                      uintptr_t skip_lo, uintptr_t skip_hi)
{
    if (reserve && !VirtualAllocEx(child, (void *)lo, hi - lo, MEM_RESERVE, PAGE_READWRITE))
        return -1;
    uintptr_t p = lo;
    while (p < hi) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void *)p, &mi, sizeof mi)) return -1;
        uintptr_t end = (uintptr_t)mi.BaseAddress + mi.RegionSize;
        if (end > hi) end = hi;
        if (mi.State == MEM_COMMIT) {
            size_t n = end - p;
            if (!VirtualAllocEx(child, (void *)p, n, MEM_COMMIT, PAGE_READWRITE)) return -1;
            int readable = !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            if (readable) {
                uintptr_t a = p, b = end;
                if (skip_lo < skip_hi && a < skip_hi && b > skip_lo) {
                    /* копируем только части вне [skip_lo, skip_hi) */
                    if (a < skip_lo && !WriteProcessMemory(child, (void *)a, (void *)a, skip_lo - a, NULL)) return -1;
                    if (b > skip_hi && !WriteProcessMemory(child, (void *)skip_hi, (void *)skip_hi, b - skip_hi, NULL)) return -1;
                } else if (!WriteProcessMemory(child, (void *)a, (void *)a, b - a, NULL)) return -1;
            }
            DWORD old;
            if (mi.Protect != PAGE_READWRITE)
                VirtualProtectEx(child, (void *)p, n, mi.Protect, &old);
        }
        p = end;
    }
    return 0;
}

int vm_copy_to(HANDLE child, uintptr_t skip_lo, uintptr_t skip_hi)
{
    AcquireSRWLockShared(&g_vm.lock);
    int r = copy_range(child, g_vm.base, g_vm.top, 0, skip_lo, skip_hi);
    for (int i = 0; r == 0 && i < g_vm.nextra; i++)
        r = copy_range(child, g_vm.extra[i].addr, g_vm.extra[i].addr + g_vm.extra[i].size, 1, 0, 0);
    ReleaseSRWLockShared(&g_vm.lock);
    if (r) return r;
    /* глобальные переменные — последними: в них уже записан контекст fork */
    static const char *const secs[] = { ".mldata", ".mlbss" };
    for (int i = 0; i < 2; i++) {
        uintptr_t a; size_t n;
        exe_section(secs[i], &a, &n);
        if (a && !WriteProcessMemory(child, (void *)a, (void *)a, n, NULL)) return -1;
    }
    return 0;
}
