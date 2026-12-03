/*
 * mac_printf.c — printf-семейство для macOS-кода.
 *
 * Аргументы приходят в виде va_list System V:
 *   struct { uint32 gp_offset; uint32 fp_offset; void *overflow; void *reg_save; }
 * Этот же формат приложение передаёт в vprintf/vfprintf, так что
 * одна реализация обслуживает и вариадические, и v-версии.
 *
 * Каждый спецификатор разбираем сами, достаём аргумент нужного типа
 * и форматируем его нативным snprintf — с поправками на LP64 vs LLP64
 * (на macOS long = 64 бита, на Windows — 32!).
 */
#define __USE_MINGW_ANSI_STDIO 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "mac_printf.h"
#include "loader.h"

static uint64_t va_gp(sysv_va *ap)
{
    uint64_t v;
    if (ap->gp_offset < 48) { memcpy(&v, ap->reg_save_area + ap->gp_offset, 8); ap->gp_offset += 8; }
    else { memcpy(&v, ap->overflow_arg_area, 8); ap->overflow_arg_area += 8; }
    return v;
}

static double va_fp(sysv_va *ap)
{
    double v;
    if (ap->fp_offset < 176) { memcpy(&v, ap->reg_save_area + ap->fp_offset, 8); ap->fp_offset += 16; }
    else { memcpy(&v, ap->overflow_arg_area, 8); ap->overflow_arg_area += 8; }
    return v;
}

static long double va_ld(sysv_va *ap)
{
    /* long double (x87, 80 бит) всегда идёт через стек, выровнен по 16 */
    uintptr_t p = ((uintptr_t)ap->overflow_arg_area + 15) & ~(uintptr_t)15;
    long double v;
    memcpy(&v, (void *)p, 10);
    ap->overflow_arg_area = (uint8_t *)p + 16;
    return v;
}

typedef struct { char *p; size_t n, cap; } sbuf;

static void sb_put(sbuf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 128;
        while (c < b->n + n + 1) c *= 2;
        b->p = realloc(b->p, c);
        b->cap = c;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

/* val вычисляется ровно один раз: туда часто передают va_fp(ap)! */
#define SB_FMT(b, spec, val) do { \
        __auto_type _v = (val); \
        int _l = snprintf(NULL, 0, spec, _v); \
        if (_l > 0) { char *_t = malloc(_l + 1); snprintf(_t, _l + 1, spec, _v); sb_put(b, _t, _l); free(_t); } \
    } while (0)

enum { L_NONE, L_HH, L_H, L_L, L_LL, L_J, L_Z, L_T, L_BIGL };

char *mac_vformat(const char *fmt, sysv_va *ap, size_t *out_len)
{
    sbuf b = {0};
    sb_put(&b, "", 0);

    const char *p = fmt;
    while (*p) {
        const char *pct = strchr(p, '%');
        if (!pct) { sb_put(&b, p, strlen(p)); break; }
        sb_put(&b, p, pct - p);
        p = pct + 1;

        char flags[8]; int nf = 0;
        while (*p && strchr("-+ #0'", *p)) { if (*p != '\'' && nf < 7) flags[nf++] = *p; p++; }
        flags[nf] = 0;

        int width = -1, prec = -1;
        if (*p == '*') {
            width = (int)va_gp(ap); p++;
            if (width < 0) { width = -width; if (nf < 7) { flags[nf++] = '-'; flags[nf] = 0; } }
        } else if (*p >= '0' && *p <= '9') {
            width = (int)strtol(p, (char **)&p, 10);
        }
        if (*p == '.') {
            p++;
            if (*p == '*') { prec = (int)va_gp(ap); p++; if (prec < 0) prec = -1; }
            else prec = (int)strtol(p, (char **)&p, 10);
        }

        int len = L_NONE;
        switch (*p) {
        case 'h': p++; if (*p == 'h') { p++; len = L_HH; } else len = L_H; break;
        case 'l': p++; if (*p == 'l') { p++; len = L_LL; } else len = L_L; break;
        case 'q': p++; len = L_LL; break;
        case 'j': p++; len = L_J; break;
        case 'z': p++; len = L_Z; break;
        case 't': p++; len = L_T; break;
        case 'L': p++; len = L_BIGL; break;
        }

        char conv = *p;
        if (!conv) break;
        p++;

        /* нативный спецификатор: флаги, ширина и точность уже числами */
        char spec[64], *s = spec;
        *s++ = '%';
        strcpy(s, flags); s += strlen(flags);
        if (width >= 0) s += sprintf(s, "%d", width);
        if (prec >= 0) s += sprintf(s, ".%d", prec);

        switch (conv) {
        case 'd': case 'i': {
            int64_t v = (int64_t)va_gp(ap);
            switch (len) {
            case L_HH: v = (signed char)v; break;
            case L_H:  v = (short)v; break;
            case L_NONE: v = (int)v; break;
            default: break;          /* l, ll, j, z, t — 64 бита на macOS */
            }
            sprintf(s, "ll%c", conv);
            SB_FMT(&b, spec, (long long)v);
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            uint64_t v = va_gp(ap);
            switch (len) {
            case L_HH: v = (unsigned char)v; break;
            case L_H:  v = (unsigned short)v; break;
            case L_NONE: v = (unsigned int)v; break;
            default: break;
            }
            sprintf(s, "ll%c", conv);
            SB_FMT(&b, spec, (unsigned long long)v);
            break;
        }
        case 'c': {
            int v = (int)va_gp(ap);
            strcpy(s, "c");
            SB_FMT(&b, spec, v);
            break;
        }
        case 's': {
            const char *v = (const char *)(uintptr_t)va_gp(ap);
            if (len == L_L) { const char *m = "(%ls unsupported)"; sb_put(&b, m, strlen(m)); break; }
            strcpy(s, "s");
            SB_FMT(&b, spec, v ? v : "(null)");
            break;
        }
        case 'p': {
            /* macOS: "0x" + шестнадцатеричное без ведущих нулей, NULL -> "0x0" */
            char tmp[32];
            snprintf(tmp, sizeof tmp, "0x%llx", (unsigned long long)va_gp(ap));
            strcpy(s, "s");
            SB_FMT(&b, spec, tmp);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            if (len == L_BIGL) {
                sprintf(s, "L%c", conv);
                SB_FMT(&b, spec, va_ld(ap));
            } else {
                sprintf(s, "%c", conv);
                SB_FMT(&b, spec, va_fp(ap));
            }
            break;
        case 'n': {
            void *ptr = (void *)(uintptr_t)va_gp(ap);
            switch (len) {
            case L_HH: *(signed char *)ptr = (signed char)b.n; break;
            case L_H:  *(short *)ptr = (short)b.n; break;
            case L_NONE: *(int *)ptr = (int)b.n; break;
            default:   *(int64_t *)ptr = (int64_t)b.n; break;
            }
            break;
        }
        case '%':
            sb_put(&b, "%", 1);
            break;
        default:
            /* неизвестный спецификатор — выводим как есть */
            sb_put(&b, pct, p - pct);
            break;
        }
    }
    if (out_len) *out_len = b.n;
    return b.p;
}

/*
 * sscanf: на Win64 нативный va_list — это просто указатель на массив
 * 8-байтных слотов. У scanf все аргументы — указатели (GPR), поэтому
 * можно переложить их из SysV va_list в такой массив и вызвать vsscanf.
 * Плюс переписываем формат: macOS %ld пишет 64 бита, Windows — 32.
 */
int mac_vsscanf(const char *str, const char *fmt, sysv_va *ap)
{
    size_t fl = strlen(fmt);
    char *nf = malloc(fl * 2 + 1), *o = nf;
    int nargs = 0;
    for (const char *p = fmt; *p; ) {
        if (*p != '%') { *o++ = *p++; continue; }
        *o++ = *p++;
        if (*p == '%') { *o++ = *p++; continue; }
        int suppress = 0;
        if (*p == '*') { suppress = 1; *o++ = *p++; }
        while (*p >= '0' && *p <= '9') *o++ = *p++;
        if (*p == 'l' && p[1] != 'l') {
            p++;
            if (strchr("diouxXn", *p)) { *o++ = 'l'; *o++ = 'l'; }   /* long -> long long */
            else *o++ = 'l';                                        /* %lf остаётся       */
        } else {
            while (*p && strchr("hlLqjzt", *p)) *o++ = *p++;
        }
        if (*p == '[') {
            *o++ = *p++;
            if (*p == '^') *o++ = *p++;
            if (*p == ']') *o++ = *p++;
            while (*p && *p != ']') *o++ = *p++;
        }
        if (*p) *o++ = *p++;
        if (!suppress) nargs++;
    }
    *o = 0;

    uint64_t slots[64];
    if (nargs > 64) nargs = 64;
    for (int i = 0; i < nargs; i++) slots[i] = va_gp(ap);
    int r = vsscanf(str, nf, (va_list)(void *)slots);
    free(nf);
    return r;
}
