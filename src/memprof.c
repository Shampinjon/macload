/*
 * memprof.c — профилировщик выделений памяти: MACLOAD_MEMPROF=1.
 *
 * При каждом malloc/calloc/realloc запоминает стек вызовов программы (по цепочке rbp: у macOS-кода
 * кадры всегда с указателями) и накапливает число и объём выделений на каждый стек. Таблицу
 * печатаем, когда процесс останавливает аварийный тормоз или упирается в потолок памяти, —
 * так видно, какой код «сорит» памятью.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "loader.h"

#define MP_DEPTH 7
#define MP_SLOTS 8192

typedef struct { uint64_t pc[MP_DEPTH]; uint64_t count, bytes; } mp_slot;
static mp_slot g_slots[MP_SLOTS];
int g_memprof;

void memprof_init(void)
{
    const char *e = getenv("MACLOAD_MEMPROF");
    g_memprof = e && *e && *e != '0';
}

__attribute__((noinline, optimize("no-omit-frame-pointer")))
void memprof_record(size_t n)
{
    uint64_t pc[MP_DEPTH] = { 0 };
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    /* fp[0] — rbp вызывающей (shim malloc), fp[1] — возврат в shim; дальше кадры программы */
    int k = 0;
    for (int depth = 0; depth < MP_DEPTH + 2 && fp && k < MP_DEPTH; depth++) {
        if ((uintptr_t)fp < 0x10000 || ((uintptr_t)fp & 7) || IsBadReadPtr(fp, 16)) break;
        uintptr_t ret = fp[1];
        if (depth >= 1 && ret > 0x10000) pc[k++] = ret;
        uintptr_t *next = (uintptr_t *)fp[0];
        if (next <= fp) break;
        fp = next;
    }
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < MP_DEPTH; i++) h = (h ^ pc[i]) * 1099511628211ull;
    for (unsigned probe = 0; probe < 32; probe++) {
        mp_slot *s = &g_slots[(h + probe * 2654435761u) % MP_SLOTS];
        if (!s->count) { memcpy(s->pc, pc, sizeof pc); }
        if (!memcmp(s->pc, pc, sizeof pc)) { s->count++; s->bytes += n; return; }
    }
}

static int cmp_bytes(const void *a, const void *b)
{
    const mp_slot *x = *(mp_slot *const *)a, *y = *(mp_slot *const *)b;
    return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

void memprof_dump(FILE *out)
{
    if (!g_memprof) return;
    static mp_slot *top[MP_SLOTS];
    int n = 0;
    for (int i = 0; i < MP_SLOTS; i++) if (g_slots[i].count) top[n++] = &g_slots[i];
    qsort(top, (size_t)n, sizeof top[0], cmp_bytes);
    fprintf(out, "vdk: профиль выделений памяти (стеки, больше всего байт):\n");
    for (int i = 0; i < n && i < 6; i++) {
        fprintf(out, "  #%d: %llu выделений, %llu МБ\n", i + 1, (unsigned long long)top[i]->count,
                (unsigned long long)(top[i]->bytes >> 20));
        for (int f = 0; f < MP_DEPTH && top[i]->pc[f]; f++) {
            uint64_t off = 0;
            const char *im = NULL;
            const char *sym = dyld_symbolize(top[i]->pc[f], &off, &im);
            if (sym) fprintf(out, "       %s+0x%llx (%s)\n", sym, (unsigned long long)off, im ? im : "?");
            else fprintf(out, "       %p (%s)\n", (void *)(uintptr_t)top[i]->pc[f], im ? im : "?");
        }
    }
    fflush(out);
}
