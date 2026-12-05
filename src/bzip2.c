/*
 * bzip2.c — распаковка bzip2 (архивы MacPorts .tbz2). Только распаковка,
 * с проверкой CRC блоков и потока. Несколько потоков подряд поддерживаются.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

typedef struct {
    const uint8_t *p;
    size_t n, pos;       /* позиция в байтах */
    uint32_t buf;
    int cnt;             /* бит в buf */
    int err;
} bz_t;

static uint32_t bz_bits(bz_t *s, int n)
{
    while (s->cnt < n) {
        if (s->pos >= s->n) { s->err = 1; s->buf <<= 8; s->cnt += 8; continue; }
        s->buf = (s->buf << 8) | s->p[s->pos++];
        s->cnt += 8;
    }
    s->cnt -= n;
    return (s->buf >> s->cnt) & ((1u << n) - 1);
}

static uint32_t crc_tab[256];
static void crc_init(void)
{
    if (crc_tab[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; k++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04c11db7u : c << 1;
        crc_tab[i] = c;
    }
}

#define MAXLEN 20
typedef struct { int limit[MAXLEN + 2], base[MAXLEN + 2], perm[258], minlen, maxlen; } hdec_t;

static void hdec_make(hdec_t *h, const uint8_t *len, int alpha)
{
    int mn = 32, mx = 0;
    for (int i = 0; i < alpha; i++) { if (len[i] > mx) mx = len[i]; if (len[i] < mn) mn = len[i]; }
    h->minlen = mn; h->maxlen = mx;
    int pp = 0;
    for (int l = mn; l <= mx; l++) for (int i = 0; i < alpha; i++) if (len[i] == l) h->perm[pp++] = i;
    int count[MAXLEN + 2] = {0};
    for (int i = 0; i < alpha; i++) count[len[i]]++;
    int code = 0, idx = 0;
    for (int l = mn; l <= mx; l++) {
        h->base[l] = idx - code;           /* perm index = code + base */
        code += count[l];
        idx += count[l];
        h->limit[l] = code - 1;
        code <<= 1;
    }
}

static int hdec_sym(bz_t *s, const hdec_t *h)
{
    int len = h->minlen;
    int code = (int)bz_bits(s, len);
    while (len <= h->maxlen) {
        if (code <= h->limit[len]) {
            int i = code + h->base[len];
            return i >= 0 && i < 258 ? h->perm[i] : -1;
        }
        len++;
        code = (code << 1) | (int)bz_bits(s, 1);
        if (s->err) return -1;
    }
    return -1;
}

/* Распаковать один блок в tt[]; вернуть число символов (до RLE1), -1 — ошибка */
static int bz_block(bz_t *s, uint32_t *tt, int blocksize, int *origptr)
{
    if (bz_bits(s, 1)) return -1;                        /* randomised не поддерживаем */
    *origptr = (int)bz_bits(s, 24);
    uint8_t used[256], seq[256];
    int nused = 0;
    uint32_t big = bz_bits(s, 16);
    memset(used, 0, sizeof used);
    for (int i = 0; i < 16; i++)
        if (big & (0x8000u >> i)) {
            uint32_t sm = bz_bits(s, 16);
            for (int j = 0; j < 16; j++) if (sm & (0x8000u >> j)) used[i * 16 + j] = 1;
        }
    for (int i = 0; i < 256; i++) if (used[i]) seq[nused++] = (uint8_t)i;
    if (!nused) return -1;
    int alpha = nused + 2;
    int ngroups = (int)bz_bits(s, 3);
    if (ngroups < 2 || ngroups > 6) return -1;
    int nsel = (int)bz_bits(s, 15);
    if (nsel < 1) return -1;
    uint8_t *sel = malloc((size_t)nsel);
    uint8_t mtf[6] = {0, 1, 2, 3, 4, 5};
    for (int i = 0; i < nsel; i++) {
        int j = 0;
        while (bz_bits(s, 1)) { if (++j >= ngroups) { free(sel); return -1; } }
        uint8_t v = mtf[j];
        for (; j > 0; j--) mtf[j] = mtf[j - 1];
        mtf[0] = v;
        sel[i] = v;
    }
    uint8_t len[6][258];
    for (int g = 0; g < ngroups; g++) {
        int cur = (int)bz_bits(s, 5);
        for (int i = 0; i < alpha; i++) {
            for (;;) {
                if (cur < 1 || cur > 20 || s->err) { free(sel); return -1; }
                if (!bz_bits(s, 1)) break;
                cur += bz_bits(s, 1) ? -1 : 1;
            }
            len[g][i] = (uint8_t)cur;
        }
    }
    hdec_t *hd = malloc(sizeof(hdec_t) * 6);
    for (int g = 0; g < ngroups; g++) hdec_make(&hd[g], len[g], alpha);

    int eob = nused + 1, n = 0, groupno = -1, gleft = 0;
    uint8_t order[256];
    for (int i = 0; i < nused; i++) order[i] = seq[i];
    int count[256] = {0};
    int run = 0, runbit = 1;
    hdec_t *cur = NULL;
    for (;;) {
        if (gleft == 0) {
            if (++groupno >= nsel) goto bad;
            gleft = 50;
            cur = &hd[sel[groupno]];
        }
        gleft--;
        int sym = hdec_sym(s, cur);
        if (sym < 0 || s->err) goto bad;
        if (sym <= 1) {                                  /* RUNA / RUNB */
            run += runbit << sym;
            runbit <<= 1;
            if (run > blocksize) goto bad;
            continue;
        }
        if (run) {
            uint8_t b = order[0];
            if (n + run > blocksize) goto bad;
            count[b] += run;
            while (run--) tt[n++] = b;
            run = 0; runbit = 1;
        }
        if (sym == eob) break;
        int k = sym - 1;
        uint8_t b = order[k];
        memmove(order + 1, order, (size_t)k);
        order[0] = b;
        if (n >= blocksize) goto bad;
        count[b]++;
        tt[n++] = b;
    }
    free(sel); free(hd);
    if (*origptr >= n && n) return -1;
    /* обратное BWT */
    int cum[256], sum = 0;
    for (int i = 0; i < 256; i++) { cum[i] = sum; sum += count[i]; }
    for (int i = 0; i < n; i++) { uint8_t b = (uint8_t)tt[i]; tt[cum[b]++] |= (uint32_t)i << 8; }
    return n;
bad:
    free(sel); free(hd);
    return -1;
}

uint8_t *bunzip2(const uint8_t *in, size_t inlen, size_t *outlen)
{
    crc_init();
    bz_t s = { in, inlen, 0, 0, 0, 0 };
    size_t cap = inlen * 4 + 65536, olen = 0;
    uint8_t *out = ml_malloc(cap);
    uint32_t *tt = NULL;
    int streams = 0;
    while (s.pos + 4 <= inlen) {
        s.buf = 0; s.cnt = 0;
        if (bz_bits(&s, 8) != 'B' || bz_bits(&s, 8) != 'Z' || bz_bits(&s, 8) != 'h') break;
        int level = (int)bz_bits(&s, 8) - '0';
        if (level < 1 || level > 9) goto fail;
        int bsz = level * 100000;
        if (!tt) tt = ml_malloc((size_t)bsz * sizeof *tt);
        uint32_t total_crc = 0;
        for (;;) {
            uint32_t m1 = bz_bits(&s, 24), m2 = bz_bits(&s, 24);
            if (s.err) goto fail;
            if (m1 == 0x177245 && m2 == 0x385090) {                  /* конец потока */
                uint32_t want = bz_bits(&s, 16) << 16;
                want |= bz_bits(&s, 16);
                if (want != total_crc) goto fail;
                s.cnt -= s.cnt % 8;                                  /* выравнивание */
                break;
            }
            if (m1 != 0x314159 || m2 != 0x265359) goto fail;
            uint32_t bcrc = bz_bits(&s, 16) << 16;
            bcrc |= bz_bits(&s, 16);
            int orig;
            int n = bz_block(&s, tt, bsz, &orig);
            if (n < 0 || s.err) goto fail;
            uint32_t crc = 0xffffffffu;
            if (n) {
                uint32_t t = tt[orig] >> 8;
                int left = n, last = -1, rep = 0;
                while (left--) {
                    t = tt[t];
                    uint8_t b = (uint8_t)t;
                    t >>= 8;
                    if (rep == 4) {                                 /* после 4 одинаковых — счётчик */
                        while (b--) {
                            if (olen + 1 > cap) { cap *= 2; out = ml_realloc(out, cap); }
                            out[olen++] = (uint8_t)last;
                            crc = (crc << 8) ^ crc_tab[(crc >> 24) ^ (uint8_t)last];
                        }
                        rep = 0; last = -1;
                        continue;
                    }
                    if (b == last) rep++; else { rep = 1; last = b; }
                    if (olen + 1 > cap) { cap *= 2; out = ml_realloc(out, cap); }
                    out[olen++] = b;
                    crc = (crc << 8) ^ crc_tab[(crc >> 24) ^ b];
                }
            }
            crc = ~crc;
            if (crc != bcrc) goto fail;
            total_crc = ((total_crc << 1) | (total_crc >> 31)) ^ crc;
        }
        streams++;
        /* следующий поток начинается с байта s.pos - (s.cnt / 8) */
        s.pos -= (size_t)(s.cnt / 8);
        s.cnt = 0; s.buf = 0;
    }
    if (!streams) goto fail;
    ml_free(tt);
    *outlen = olen;
    return out;
fail:
    ml_free(tt);
    ml_free(out);
    return NULL;
}
