/*
 * brew.c — macload --brew <пакет>: установка сборки Homebrew для Intel Mac
 * в песочницу (root\usr\local\opt\<пакет>, программы — в root\usr\local\bin).
 *
 * Сборки («бутылки») лежат в реестре ghcr.io/homebrew/core (анонимный доступ
 * по токену). Новые версии Homebrew собирает только для Apple Silicon,
 * поэтому перебираем версии от новых к старым и берём первую, у которой
 * есть сборка amd64/darwin. Зависимости ставим тех версий, с которыми она
 * собрана (они записаны в аннотации sh.brew.tab).
 *
 * Бутылка — tar.gz. Распаковываем сами: gzip (inflate по RFC 1951) и tar
 * (ustar, pax, GNU longname). Символические ссылки Windows без особых прав
 * не создаёт, поэтому ссылки превращаются в копии файлов и каталогов.
 *
 * MACLOAD_BREW_REGISTRY — другой адрес реестра (для тестов).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "loader.h"
#include "net.h"

/* ------------------------------------------------------------------ */
/* inflate (RFC 1951)                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *src, *end;
    uint32_t bitbuf;
    int bitcnt, err;
    uint8_t *out;
    size_t olen, ocap;
} inf_t;

typedef struct { uint16_t count[16], symbol[320]; } huff_t;

static uint32_t bits(inf_t *s, int n)
{
    while (s->bitcnt < n) {
        if (s->src >= s->end) { s->err = 1; return 0; }
        s->bitbuf |= (uint32_t)*s->src++ << s->bitcnt;
        s->bitcnt += 8;
    }
    uint32_t v = s->bitbuf & ((1u << n) - 1);
    s->bitbuf >>= n;
    s->bitcnt -= n;
    return v;
}

static int out_reserve(inf_t *s, size_t n)
{
    if (s->olen + n <= s->ocap) return 0;
    size_t cap = s->ocap ? s->ocap : 1 << 20;
    while (cap < s->olen + n) cap *= 2;
    uint8_t *p = realloc(s->out, cap);
    if (!p) { s->err = 1; return -1; }
    s->out = p;
    s->ocap = cap;
    return 0;
}

static int huff_build(huff_t *h, const uint8_t *len, int n)
{
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) if (len[i]) h->symbol[offs[len[i]]++] = (uint16_t)i;
    return 0;
}

static int huff_decode(inf_t *s, const huff_t *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= (int)bits(s, 1);
        if (s->err) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = 1;
    return -1;
}

static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                    67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int inflate_codes(inf_t *s, const huff_t *lc, const huff_t *dc)
{
    for (;;) {
        int sym = huff_decode(s, lc);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (out_reserve(s, 1)) return -1;
            s->out[s->olen++] = (uint8_t)sym;
        } else if (sym == 256) return 0;
        else {
            sym -= 257;
            if (sym >= 29) return -1;
            size_t len = lbase[sym] + bits(s, lext[sym]);
            int d = huff_decode(s, dc);
            if (d < 0 || d >= 30) return -1;
            size_t dist = dbase[d] + bits(s, dext[d]);
            if (s->err || dist > s->olen) return -1;
            if (out_reserve(s, len)) return -1;
            for (size_t i = 0; i < len; i++) { s->out[s->olen] = s->out[s->olen - dist]; s->olen++; }
        }
    }
}

static int inflate_block_dynamic(inf_t *s)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int nlen = (int)bits(s, 5) + 257, ndist = (int)bits(s, 5) + 1, ncode = (int)bits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) return -1;
    uint8_t lengths[320];
    memset(lengths, 0, sizeof lengths);
    for (int i = 0; i < ncode; i++) lengths[order[i]] = (uint8_t)bits(s, 3);
    huff_t lc, dc;
    huff_build(&lc, lengths, 19);
    int idx = 0;
    while (idx < nlen + ndist) {
        int sym = huff_decode(s, &lc);
        if (sym < 0) return -1;
        if (sym < 16) lengths[idx++] = (uint8_t)sym;
        else {
            int len = 0, rep;
            if (sym == 16) { if (!idx) return -1; len = lengths[idx - 1]; rep = 3 + (int)bits(s, 2); }
            else if (sym == 17) rep = 3 + (int)bits(s, 3);
            else rep = 11 + (int)bits(s, 7);
            if (idx + rep > nlen + ndist) return -1;
            while (rep--) lengths[idx++] = (uint8_t)len;
        }
    }
    if (s->err) return -1;
    huff_build(&lc, lengths, nlen);
    huff_build(&dc, lengths + nlen, ndist);
    return inflate_codes(s, &lc, &dc);
}

static int inflate_raw(inf_t *s)
{
    int last;
    do {
        last = (int)bits(s, 1);
        int type = (int)bits(s, 2);
        if (s->err) return -1;
        if (type == 0) {                         /* без сжатия */
            s->bitbuf = 0; s->bitcnt = 0;
            if (s->end - s->src < 4) return -1;
            unsigned len = s->src[0] | s->src[1] << 8, nlen = s->src[2] | s->src[3] << 8;
            s->src += 4;
            if ((len ^ 0xFFFF) != nlen || (size_t)(s->end - s->src) < len) return -1;
            if (out_reserve(s, len)) return -1;
            memcpy(s->out + s->olen, s->src, len);
            s->olen += len;
            s->src += len;
        } else if (type == 1) {                  /* фиксированные коды */
            static huff_t lc, dc;
            static int ready;
            if (!ready) {
                uint8_t l[320];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                huff_build(&lc, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                huff_build(&dc, l, 30);
                ready = 1;
            }
            if (inflate_codes(s, &lc, &dc)) return -1;
        } else if (type == 2) {
            if (inflate_block_dynamic(s)) return -1;
        } else return -1;
    } while (!last);
    return 0;
}

/* gzip -> данные (malloc). NULL — не gzip или испорчен */
static uint8_t *gunzip(const uint8_t *p, size_t n, size_t *out_len)
{
    if (n < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8) return NULL;
    int flg = p[3];
    size_t i = 10;
    if (flg & 4) { if (i + 2 > n) return NULL; i += 2 + (p[i] | p[i + 1] << 8); }
    if (flg & 8) { while (i < n && p[i]) i++; i++; }
    if (flg & 16) { while (i < n && p[i]) i++; i++; }
    if (flg & 2) i += 2;
    if (i >= n) return NULL;
    inf_t s;
    memset(&s, 0, sizeof s);
    s.src = p + i;
    s.end = p + n;
    if (inflate_raw(&s) || s.err) { free(s.out); return NULL; }
    *out_len = s.olen;
    return s.out;
}

/* ------------------------------------------------------------------ */
/* Файлы                                                               */
/* ------------------------------------------------------------------ */

static wchar_t *wjoin(const wchar_t *a, const char *rel_utf8)
{
    wchar_t *r = u8_to_w(rel_utf8);
    for (wchar_t *q = r; *q; q++) if (*q == L'/') *q = L'\\';
    size_t la = wcslen(a), lr = wcslen(r);
    wchar_t *o = malloc((la + lr + 2) * sizeof(wchar_t));
    memcpy(o, a, la * sizeof(wchar_t));
    o[la] = L'\\';
    memcpy(o + la + 1, r, (lr + 1) * sizeof(wchar_t));
    free(r);
    return o;
}

static void make_parents(const wchar_t *path)
{
    wchar_t *b = _wcsdup(path);
    for (wchar_t *q = b + 3; *q; q++)
        if (*q == L'\\') { *q = 0; CreateDirectoryW(b, NULL); *q = L'\\'; }
    free(b);
}

static int write_file(const wchar_t *path, const uint8_t *data, size_t n)
{
    make_parents(path);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DWORD w;
    int ok = n == 0 || (WriteFile(h, data, (DWORD)n, &w, NULL) && w == n);
    CloseHandle(h);
    return ok ? 0 : -1;
}

static void delete_tree(const wchar_t *dir)
{
    wchar_t pat[MAX_PATH * 2];
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t p[MAX_PATH * 2];
            swprintf(p, MAX_PATH * 2, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_tree(p);
            else { SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL); DeleteFileW(p); }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(dir);
}

static int g_noclobber;     /* copy_tree: не перезаписывать существующие файлы */

static int copy_tree(const wchar_t *src, const wchar_t *dst)
{
    DWORD a = GetFileAttributesW(src);
    if (a == INVALID_FILE_ATTRIBUTES) return -1;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        make_parents(dst);
        if (g_noclobber && GetFileAttributesW(dst) != INVALID_FILE_ATTRIBUTES) return 0;
        return CopyFileW(src, dst, FALSE) ? 0 : -1;
    }
    make_parents(dst);
    CreateDirectoryW(dst, NULL);
    wchar_t pat[MAX_PATH * 2];
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", src);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wchar_t s[MAX_PATH * 2], d[MAX_PATH * 2];
        swprintf(s, MAX_PATH * 2, L"%ls\\%ls", src, fd.cFileName);
        swprintf(d, MAX_PATH * 2, L"%ls\\%ls", dst, fd.cFileName);
        copy_tree(s, d);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* tar                                                                 */
/* ------------------------------------------------------------------ */

typedef struct { char *path, *target; int hard; } link_t;

/* Режим пути в архиве: 0 — Homebrew («имя/версия/остаток»), 1 — MacPorts (путь от корня, «./opt/local/...») */
static int g_tar_mode;

/* Выборочная распаковка: только перечисленные файлы (по концу пути) в заданные места песочницы */
typedef struct { const char *suffix, *dst1, *dst2; } extract_t;
static const extract_t *g_extract;
static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

static uint64_t tar_num(const uint8_t *p, int n)
{
    if (p[0] & 0x80) {                       /* base-256 (GNU) */
        uint64_t v = p[0] & 0x7f;
        for (int i = 1; i < n; i++) v = v << 8 | p[i];
        return v;
    }
    uint64_t v = 0;
    for (int i = 0; i < n && p[i]; i++)
        if (p[i] >= '0' && p[i] <= '7') v = v * 8 + (uint64_t)(p[i] - '0');
    return v;
}

/* «имя/версия/остаток» -> «остаток»; NULL — пропустить. Отбрасываем опасные пути. */
static const char *strip2(const char *p)
{
    if (p[0] == '/' || strstr(p, "../") || !strcmp(p, "..")) return NULL;
    for (int k = 0; k < 2; k++) {
        const char *s = strchr(p, '/');
        if (!s) return NULL;
        p = s + 1;
    }
    while (*p == '/') p++;
    return *p ? p : NULL;
}

/* MacPorts: «./opt/local/x» -> «opt/local/x»; служебные «+CONTENTS» и т.п. и опасные пути — NULL */
static const char *strip_mp(const char *p)
{
    while (p[0] == '.' && p[1] == '/') p += 2;
    while (*p == '/') p++;
    if (!*p || !strcmp(p, ".") || p[0] == '+' || strstr(p, "../") || !strcmp(p, "..")) return NULL;
    return p;
}
static const char *strip_any(const char *p) { return g_tar_mode ? strip_mp(p) : strip2(p); }

/* Нормализовать «каталог ссылки + цель» в путь внутри пакета (NULL — выходит наружу) */
static char *resolve_link(const char *linkpath, const char *target)
{
    char *buf = malloc(strlen(linkpath) + strlen(target) + 2);
    strcpy(buf, linkpath);
    char *sl = strrchr(buf, '/');
    if (sl) sl[1] = 0; else buf[0] = 0;
    if (target[0] == '/') {                    /* MacPorts: абсолютная цель /opt/local/... — внутри корня */
        if (!g_tar_mode) { free(buf); return NULL; }
        buf[0] = 0;
        while (*target == '/') target++;
    }
    strcat(buf, target);
    /* разбор компонентов */
    char *parts[256];
    int n = 0;
    for (char *tok = strtok(buf, "/"); tok; tok = strtok(NULL, "/")) {
        if (!strcmp(tok, ".")) continue;
        if (!strcmp(tok, "..")) { if (!n) { free(buf); return NULL; } n--; continue; }
        if (n < 256) parts[n++] = tok;
    }
    size_t len = 1;
    for (int i = 0; i < n; i++) len += strlen(parts[i]) + 1;
    char *r = malloc(len);
    r[0] = 0;
    for (int i = 0; i < n; i++) { if (i) strcat(r, "/"); strcat(r, parts[i]); }
    free(buf);
    return r;
}

/* MacPorts: ссылки на файлы пакета, который ставится позже (или ещё не поставлен), ждём в списке */
static wchar_t *pending_path(const wchar_t *dest)
{
    wchar_t *p = malloc(MAX_PATH * 2 * sizeof(wchar_t));
    swprintf(p, MAX_PATH * 2, L"%ls\\opt\\local\\var\\vdk\\pending-links.txt", dest);
    return p;
}

static void pending_add(const wchar_t *dest, const char *path, const char *target)
{
    wchar_t *pp = pending_path(dest);
    make_parents(pp);
    FILE *f = _wfopen(pp, L"ab");
    if (f) { fprintf(f, "%s\t%s\n", path, target); fclose(f); }
    free(pp);
}

static void pending_retry(const wchar_t *dest)
{
    wchar_t *pp = pending_path(dest);
    FILE *f = _wfopen(pp, L"rb");
    if (!f) { free(pp); return; }
    char line[1200], *keep[4096];
    int nk = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        wchar_t *src = wjoin(dest, tab + 1), *dst = wjoin(dest, line);
        int done = !_wcsicmp(src, dst) || (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES && copy_tree(src, dst) == 0);
        free(src); free(dst);
        if (!done && nk < 4096) {
            size_t l = strlen(line) + strlen(tab + 1) + 3;
            keep[nk] = malloc(l);
            snprintf(keep[nk++], l, "%s\t%s", line, tab + 1);
        }
    }
    fclose(f);
    if (!nk) DeleteFileW(pp);
    else if ((f = _wfopen(pp, L"wb"))) {
        for (int i = 0; i < nk; i++) fprintf(f, "%s\n", keep[i]);
        fclose(f);
    }
    for (int i = 0; i < nk; i++) free(keep[i]);
    free(pp);
}

static int untar(const uint8_t *t, size_t n, const wchar_t *dest, int *nfiles, int *nlinks_failed)
{
    link_t *links = NULL;
    int nl = 0, cap = 0;
    char *pax_path = NULL, *pax_link = NULL, *gnu_long = NULL, *gnu_link = NULL;
    size_t off = 0;
    *nfiles = 0;
    *nlinks_failed = 0;
    while (off + 512 <= n) {
        const uint8_t *h = t + off;
        int zero = 1;
        for (int i = 0; i < 512; i++) if (h[i]) { zero = 0; break; }
        if (zero) break;
        uint64_t size = tar_num(h + 124, 12);
        char type = (char)h[156];
        const uint8_t *data = h + 512;
        if (off + 512 + size > n) return -1;
        off += 512 + ((size + 511) & ~(uint64_t)511);

        if (type == 'x' || type == 'g') {        /* pax: «длина ключ=значение\n» */
            if (type == 'x') {
                const char *p = (const char *)data, *e = p + size;
                while (p < e) {
                    long len = strtol(p, NULL, 10);
                    if (len <= 0 || p + len > e) break;
                    const char *kv = memchr(p, ' ', (size_t)len);
                    if (kv) {
                        kv++;
                        const char *eq = memchr(kv, '=', (size_t)(p + len - kv));
                        if (eq) {
                            size_t vl = (size_t)(p + len - eq - 2);
                            char *v = malloc(vl + 1);
                            memcpy(v, eq + 1, vl); v[vl] = 0;
                            if (!strncmp(kv, "path=", 5)) { free(pax_path); pax_path = v; }
                            else if (!strncmp(kv, "linkpath=", 9)) { free(pax_link); pax_link = v; }
                            else free(v);
                        }
                    }
                    p += len;
                }
            }
            continue;
        }
        if (type == 'L' || type == 'K') {        /* GNU: длинное имя следующей записи */
            char *v = malloc(size + 1);
            memcpy(v, data, size); v[size] = 0;
            if (type == 'L') { free(gnu_long); gnu_long = v; } else { free(gnu_link); gnu_link = v; }
            continue;
        }

        char name[260], lname[101];
        if (!memcmp(h + 257, "ustar", 5) && h[345]) snprintf(name, sizeof name, "%.155s/%.100s", h + 345, h);
        else snprintf(name, sizeof name, "%.100s", h);
        snprintf(lname, sizeof lname, "%.100s", h + 157);
        const char *path = pax_path ? pax_path : gnu_long ? gnu_long : name;
        const char *target = pax_link ? pax_link : gnu_link ? gnu_link : lname;

        const char *rel = strip_any(path);
        if (rel && g_extract) {
            if (type == '0' || type == '\0' || type == '7')
                for (const extract_t *e = g_extract; e->suffix; e++)
                    if (ends_with(rel, e->suffix)) {
                        wchar_t *w = wjoin(dest, e->dst1);
                        if (write_file(w, data, (size_t)size) == 0) (*nfiles)++;
                        free(w);
                        if (e->dst2) { w = wjoin(dest, e->dst2); write_file(w, data, (size_t)size); free(w); }
                    }
            rel = NULL;
        }
        if (rel) {
            if (type == '0' || type == '\0' || type == '7') {
                wchar_t *w = wjoin(dest, rel);
                if (write_file(w, data, (size_t)size) == 0) (*nfiles)++;
                free(w);
            } else if (type == '5') {
                wchar_t *w = wjoin(dest, rel);
                make_parents(w);
                CreateDirectoryW(w, NULL);
                free(w);
            } else if (type == '2' || type == '1') {
                if (nl == cap) links = realloc(links, (cap = cap ? cap * 2 : 64) * sizeof *links);
                links[nl].path = strdup(rel);
                links[nl].hard = type == '1';
                if (type == '1') { const char *tr = strip_any(target); links[nl].target = tr ? strdup(tr) : NULL; }
                else links[nl].target = resolve_link(rel, target);
                nl++;
            }
        }
        free(pax_path); free(pax_link); free(gnu_long); free(gnu_link);
        pax_path = pax_link = gnu_long = gnu_link = NULL;
    }
    /* Ссылки — копиями. Цепочки ссылок: несколько проходов. */
    for (int pass = 0; pass < 6; pass++) {
        int progress = 0;
        for (int i = 0; i < nl; i++) {
            if (!links[i].path || !links[i].target) continue;
            wchar_t *src = wjoin(dest, links[i].target), *dst = wjoin(dest, links[i].path);
            if (!_wcsicmp(src, dst) || (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES && copy_tree(src, dst) == 0)) {
                free(links[i].path);
                links[i].path = NULL;
                progress = 1;
            }
            free(src); free(dst);
        }
        if (!progress) break;
    }
    for (int i = 0; i < nl; i++) {
        if (links[i].path && *nlinks_failed < 3)
            fprintf(stderr, "   ссылка не заменена: %s -> %s\n", links[i].path, links[i].target ? links[i].target : "(вне пакета)");
        if (links[i].path) {
            (*nlinks_failed)++;
            if (g_tar_mode && links[i].target) pending_add(dest, links[i].path, links[i].target);
        }
        free(links[i].path); free(links[i].target);
    }
    free(links);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Реестр                                                              */
/* ------------------------------------------------------------------ */

static const char *registry(void)
{
    const char *r = getenv("MACLOAD_BREW_REGISTRY");
    return r && *r ? r : "https://ghcr.io";
}

static long get_u8(const char *url, const char *token, const char *accept, int follow,
                   char **body, size_t *len, wchar_t *loc, int loclen)
{
    wchar_t *wurl = u8_to_w(url);
    wchar_t hdr[4096];
    hdr[0] = 0;
    if (token && *token) swprintf(hdr, 4096, L"Authorization: Bearer %hs\r\n", token);
    if (accept) {
        size_t k = wcslen(hdr);
        swprintf(hdr + k, 4096 - k, L"Accept: %hs\r\n", accept);
    }
    long r = http_request(wurl, hdr[0] ? hdr : NULL, follow, body, len, loc, loclen);
    free(wurl);
    return r;
}

static char *get_token(const char *repo)
{
    char url[512], *body = NULL;
    size_t len;
    snprintf(url, sizeof url, "%s/token?scope=repository:homebrew/core/%s:pull", registry(), repo);
    long st = get_u8(url, NULL, NULL, 1, &body, &len, NULL, 0);
    char *tok = NULL;
    if (st == 200 && body) {
        jval *j = json_parse(body);
        const char *t = json_str(j, "token");
        if (t) tok = strdup(t);
    }
    free(body);
    return tok ? tok : strdup("");
}

static jval *get_json(const char *url, const char *token, const char *accept)
{
    char *body = NULL;
    size_t len;
    long st = get_u8(url, token, accept, 1, &body, &len, NULL, 0);
    jval *j = st == 200 && body ? json_parse(body) : NULL;
    free(body);
    return j;
}

/* Ключ сортировки версии: числа по 8 цифр */
static void ver_key(const char *tag, char *key, size_t n)
{
    key[0] = 0;
    size_t k = 0;
    for (const char *p = tag; *p && k + 10 < n;) {
        if (*p >= '0' && *p <= '9') {
            unsigned long v = strtoul(p, (char **)&p, 10);
            k += (size_t)snprintf(key + k, n - k, "%08lu.", v);
        } else p++;
    }
}

static int cmp_tags_desc(const void *a, const void *b)
{
    char ka[128], kb[128];
    ver_key(*(const char *const *)a, ka, sizeof ka);
    ver_key(*(const char *const *)b, kb, sizeof kb);
    return strcmp(kb, ka);
}

typedef struct { char tag[64]; char digest[72]; char *tab; char osver[64]; } bottle_t;

static double os_ver_num(const char *s)       /* «macOS 14.8» -> 14.8 */
{
    while (*s && (*s < '0' || *s > '9')) s++;
    return atof(s);
}

static int try_tag(const char *repo, const char *tag, const char *token, bottle_t *b)
{
    char url[768];
    snprintf(url, sizeof url, "%s/v2/homebrew/core/%s/manifests/%s", registry(), repo, tag);
    jval *idx = get_json(url, token, "application/vnd.oci.image.index.v1+json");
    jval *ms = json_get(idx, "manifests");
    int found = 0;
    for (int i = 0; ms && ms->t == J_ARR && i < ms->n; i++) {
        jval *m = ms->items[i], *pl = json_get(m, "platform"), *an = json_get(m, "annotations");
        const char *arch = json_str(pl, "architecture"), *os = json_str(pl, "os");
        const char *osv = json_str(pl, "os.version"), *dig = json_str(an, "sh.brew.bottle.digest");
        const char *ref = json_str(an, "org.opencontainers.image.ref.name");
        size_t rl = ref ? strlen(ref) : 0;
        int all = !pl && dig && rl > 4 && !strcmp(ref + rl - 4, ".all");   /* для любой платформы */
        if (all) { arch = "amd64"; os = "darwin"; osv = "любая macOS"; }
        if (!arch || !os || !dig || strcmp(arch, "amd64") || strcmp(os, "darwin")) continue;
        /* берём сборку под самую старую macOS: она зовёт меньше новых функций */
        if (found && osv && os_ver_num(osv) >= os_ver_num(b->osver)) continue;
        snprintf(b->tag, sizeof b->tag, "%s", tag);
        snprintf(b->digest, sizeof b->digest, "%s", dig);
        snprintf(b->osver, sizeof b->osver, "%s", osv ? osv : "macOS");
        const char *tab = json_str(an, "sh.brew.tab");
        free(b->tab);
        b->tab = tab ? strdup(tab) : NULL;
        found = 1;
    }
    return found;
}

static int find_bottle(const char *repo, const char *version, const char *token, bottle_t *b)
{
    memset(b, 0, sizeof *b);
    if (version && try_tag(repo, version, token, b)) return 1;
    char url[512];
    snprintf(url, sizeof url, "%s/v2/homebrew/core/%s/tags/list?n=10000", registry(), repo);
    jval *tl = get_json(url, token, NULL);
    jval *tags = json_get(tl, "tags");
    if (!tags || tags->t != J_ARR) return 0;
    const char **list = malloc(sizeof(char *) * (size_t)(tags->n + 1));
    int n = 0;
    for (int i = 0; i < tags->n; i++)
        if (tags->items[i]->t == J_STR && tags->items[i]->s[0] >= '0' && tags->items[i]->s[0] <= '9')
            list[n++] = tags->items[i]->s;
    qsort(list, (size_t)n, sizeof *list, cmp_tags_desc);
    int found = 0;
    for (int i = 0; i < n && i < 40 && !found; i++) found = try_tag(repo, list[i], token, b);
    free(list);
    return found;
}

/* ------------------------------------------------------------------ */
/* Системные библиотеки macOS, которых нет в песочнице                 */
/* ------------------------------------------------------------------ */
/*
 * Сборки Homebrew ссылаются на библиотеки самой macOS: /usr/lib/libz.1.dylib,
 * libcurl, libexpat… Homebrew их не ставит — на Mac они есть всегда. Ищем
 * такие ссылки во всех Mach-O пакета и ставим пакеты-замены (dyld.c их найдёт).
 */
static void scan_macho(const wchar_t *path, char ***names, int *n)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    uint8_t head[32];
    DWORD got = 0;
    ReadFile(h, head, 32, &got, NULL);
    uint32_t magic = got >= 32 ? *(uint32_t *)head : 0;
    if (magic != 0xfeedfacf) { CloseHandle(h); return; }
    uint32_t ncmds = *(uint32_t *)(head + 16), sizeofcmds = *(uint32_t *)(head + 20);
    if (sizeofcmds > (1u << 20)) { CloseHandle(h); return; }
    uint8_t *lc = malloc(sizeofcmds);
    ReadFile(h, lc, sizeofcmds, &got, NULL);
    CloseHandle(h);
    uint32_t off = 0;
    for (uint32_t i = 0; i < ncmds && off + 8 <= got; i++) {
        uint32_t cmd = *(uint32_t *)(lc + off), sz = *(uint32_t *)(lc + off + 4);
        if (sz < 8 || off + sz > got) break;
        if (cmd == 0xc || cmd == 0x80000018 || cmd == 0x8000001f || cmd == 0x20 || cmd == 0x80000023) {
            uint32_t no = *(uint32_t *)(lc + off + 8);
            if (no < sz) {
                char name[512];
                snprintf(name, sizeof name, "%.*s", (int)(sz - no), (const char *)lc + off + no);
                if (dyld_alias_package(name)) {
                    int dup = 0;
                    for (int k = 0; k < *n; k++) if (!strcmp((*names)[k], name)) dup = 1;
                    if (!dup) { *names = realloc(*names, sizeof(char *) * (size_t)(*n + 1)); (*names)[(*n)++] = strdup(name); }
                }
            }
        }
        off += sz;
    }
    free(lc);
}

static void scan_tree(const wchar_t *dir, char ***names, int *n, int depth)
{
    if (depth > 8) return;
    wchar_t pat[MAX_PATH * 2];
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wchar_t p[MAX_PATH * 2];
        swprintf(p, MAX_PATH * 2, L"%ls\\%ls", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (wcscmp(fd.cFileName, L"share") && wcscmp(fd.cFileName, L"include")) scan_tree(p, names, n, depth + 1);
        } else if (fd.nFileSizeLow >= 4096 || fd.nFileSizeHigh) scan_macho(p, names, n);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

/* ------------------------------------------------------------------ */
/* Установка                                                           */
/* ------------------------------------------------------------------ */

/* Что Homebrew делает после установки (post_install), без запуска brew:
 * файлы настроек из .bottle/etc -> /usr/local/etc (не затирая свои),
 * сертификаты для openssl (без них HTTPS не проверить). */
static void copy_file_w(const wchar_t *src, const wchar_t *dst)
{
    make_parents(dst);
    CopyFileW(src, dst, FALSE);
}

static void post_install(const char *name, const wchar_t *dest, const wchar_t *root)
{
    wchar_t src[MAX_PATH * 2], dst[MAX_PATH * 2], etc[MAX_PATH * 2];
    swprintf(etc, MAX_PATH * 2, L"%ls\\usr\\local\\etc", root);
    swprintf(src, MAX_PATH * 2, L"%ls\\.bottle\\etc", dest);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES) {
        g_noclobber = 1;
        copy_tree(src, etc);
        g_noclobber = 0;
    }
    wchar_t ca[MAX_PATH * 2];
    swprintf(ca, MAX_PATH * 2, L"%ls\\ca-certificates\\cert.pem", etc);
    if (!strcmp(name, "ca-certificates")) {
        swprintf(src, MAX_PATH * 2, L"%ls\\share\\ca-certificates\\cacert.pem", dest);
        copy_file_w(src, ca);
    }
    /* openssl@3 (и openssl@1.1) читает /usr/local/etc/openssl@N/cert.pem */
    if (GetFileAttributesW(ca) != INVALID_FILE_ATTRIBUTES) {
        static const wchar_t *const dirs[] = { L"openssl@3", L"openssl@1.1", L"openssl" };
        for (int i = 0; i < 3; i++) {
            swprintf(dst, MAX_PATH * 2, L"%ls\\%ls", etc, dirs[i]);
            int wanted = GetFileAttributesW(dst) != INVALID_FILE_ATTRIBUTES ||
                         (!strncmp(name, "openssl", 7) && i == 0);
            if (!wanted) continue;
            swprintf(dst, MAX_PATH * 2, L"%ls\\%ls\\cert.pem", etc, dirs[i]);
            copy_file_w(ca, dst);
        }
    }
}

static char *g_done[256];
static int g_ndone, g_errors, g_dep_errors;   /* ошибки в самих пакетах и в зависимостях */

static int install_one(const char *name, const char *version, int top)
{
    for (int i = 0; i < g_ndone; i++) if (!strcmp(g_done[i], name)) return 0;
    if (g_ndone < 256) g_done[g_ndone++] = strdup(name);

    char repo[128];
    snprintf(repo, sizeof repo, "%s", name);
    for (char *p = repo; *p; p++) if (*p == '@') *p = '/';
    printf("== %s: ищу сборку для Intel Mac...\n", name);
    fflush(stdout);
    char *token = get_token(repo);
    bottle_t b;
    if (!find_bottle(repo, version, token, &b)) {
        fprintf(stderr, "   %s: сборки для x86_64 macOS не нашлось\n", name);
        free(token);
        (top ? g_errors++ : g_dep_errors++);
        return -1;
    }
    printf("   версия %s (%s), загрузка...\n", b.tag, b.osver);
    fflush(stdout);

    char url[768], *body = NULL;
    size_t len = 0;
    wchar_t loc[4096];
    snprintf(url, sizeof url, "%s/v2/homebrew/core/%s/blobs/sha256:%s", registry(), repo, b.digest);
    long st = get_u8(url, token, NULL, 0, &body, &len, loc, 4096);
    if (st >= 300 && st < 400 && loc[0]) {        /* хранилище — уже без токена */
        free(body);
        body = NULL;
        st = http_request(loc, NULL, 1, &body, &len, NULL, 0);
    }
    free(token);
    if (st != 200 || !body) {
        fprintf(stderr, "   %s: не удалось скачать (HTTP %ld)\n", name, st);
        free(body);
        (top ? g_errors++ : g_dep_errors++);
        return -1;
    }
    char hex[65];
    if (sha256_hex(body, len, hex) || strcmp(hex, b.digest)) {
        fprintf(stderr, "   %s: контрольная сумма не совпала\n", name);
        free(body);
        (top ? g_errors++ : g_dep_errors++);
        return -1;
    }
    size_t tlen = 0;
    uint8_t *tar = gunzip((const uint8_t *)body, len, &tlen);
    free(body);
    if (!tar) { fprintf(stderr, "   %s: архив повреждён\n", name); (top ? g_errors++ : g_dep_errors++); return -1; }

    const wchar_t *root = posixfs_root();
    wchar_t opt[MAX_PATH * 2], dest[MAX_PATH * 2], tmp[MAX_PATH * 2];
    swprintf(opt, MAX_PATH * 2, L"%ls\\usr\\local\\opt", root);
    wchar_t *wname = u8_to_w(name);
    swprintf(dest, MAX_PATH * 2, L"%ls\\%ls", opt, wname);
    swprintf(tmp, MAX_PATH * 2, L"%ls\\.%ls.new", opt, wname);
    free(wname);
    delete_tree(tmp);
    make_parents(tmp);
    CreateDirectoryW(tmp, NULL);
    int nfiles, nbad;
    int r = untar(tar, tlen, tmp, &nfiles, &nbad);
    free(tar);
    if (r) { fprintf(stderr, "   %s: ошибка в tar\n", name); delete_tree(tmp); (top ? g_errors++ : g_dep_errors++); return -1; }
    delete_tree(dest);
    if (!MoveFileW(tmp, dest)) {
        fprintf(stderr, "   %s: не удалось переместить в %ls (%lu)\n", name, dest, GetLastError());
        (top ? g_errors++ : g_dep_errors++);
        return -1;
    }
    post_install(name, dest, root);

    /* программы — в /usr/local/bin */
    wchar_t bin[MAX_PATH * 2], lbin[MAX_PATH * 2];
    swprintf(bin, MAX_PATH * 2, L"%ls\\bin", dest);
    swprintf(lbin, MAX_PATH * 2, L"%ls\\usr\\local\\bin", root);
    int nbin = 0;
    if (GetFileAttributesW(bin) != INVALID_FILE_ATTRIBUTES) {
        wchar_t pat[MAX_PATH * 2];
        swprintf(pat, MAX_PATH * 2, L"%ls\\*", bin);
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW(pat, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                wchar_t s[MAX_PATH * 2], d[MAX_PATH * 2];
                swprintf(s, MAX_PATH * 2, L"%ls\\%ls", bin, fd.cFileName);
                swprintf(d, MAX_PATH * 2, L"%ls\\%ls", lbin, fd.cFileName);
                if (copy_tree(s, d) == 0) nbin++;
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
    }
    printf("   установлено: %d файлов -> /usr/local/opt/%s", nfiles, name);
    if (nbin) printf(", программ в /usr/local/bin: %d", nbin);
    if (nbad) printf(" (ссылок, указывающих наружу пакета: %d — пропущены)", nbad);
    printf("\n");
    fflush(stdout);

    /* зависимости */
    jval *tab = b.tab ? json_parse(b.tab) : NULL;
    jval *deps = json_get(tab, "runtime_dependencies");
    for (int i = 0; deps && deps->t == J_ARR && i < deps->n; i++) {
        const char *dn = json_str(deps->items[i], "full_name");
        const char *dv = json_str(deps->items[i], "pkg_version");
        if (dn) install_one(dn, dv, 0);
    }
    free(b.tab);

    /* замены системных библиотек macOS */
    char **sys = NULL;
    int nsys = 0;
    if (top) scan_tree(dest, &sys, &nsys, 0);         /* сам пакет — целиком */
    else {                                           /* зависимость — только её библиотеки */
        wchar_t lib[MAX_PATH * 2];
        swprintf(lib, MAX_PATH * 2, L"%ls\\lib", dest);
        scan_tree(lib, &sys, &nsys, 7);
    }
    for (int i = 0; i < nsys; i++) {
        const char *pkg = dyld_alias_package(sys[i]);
        int have = 0;
        for (int k = 0; k < g_ndone; k++) if (!strcmp(g_done[k], pkg)) have = 1;
        if (!have) printf("   %s нужна %s — в песочнице её заменит пакет %s\n", name, sys[i], pkg);
        install_one(pkg, NULL, 0);
        free(sys[i]);
    }
    free(sys);
    return 0;
}

/* Базовый набор: bash, основные команды (coreutils без префикса g),
 * /bin/bash и /bin/sh для скриптов с #! */
int brew_setup(void)
{
    g_errors = g_dep_errors = 0;
    printf("Установка базового набора: bash и основные команды (ls, cat, cp, sed, grep, find...).\n");
    fflush(stdout);
    install_one("bash", NULL, 1);
    install_one("coreutils", NULL, 1);
    /* sed, grep, find, diff: на Mac они в системе, скриптам нужны под обычными именами */
    static const char *const extra[] = { "gnu-sed", "grep", "findutils", "diffutils" };
    for (int i = 0; i < 4; i++) install_one(extra[i], NULL, 1);
    macports_install("gawk");      /* awk (в Homebrew-сборках под Intel его нет) */
    const wchar_t *root = posixfs_root();
    wchar_t src[MAX_PATH * 2], dst[MAX_PATH * 2];
    swprintf(src, MAX_PATH * 2, L"%ls\\usr\\local\\opt\\bash\\bin\\bash", root);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES) {
        swprintf(dst, MAX_PATH * 2, L"%ls\\bin\\bash", root);
        copy_tree(src, dst);
        swprintf(dst, MAX_PATH * 2, L"%ls\\bin\\sh", root);
        copy_tree(src, dst);
    }
    /* coreutils ставит команды с префиксом (gls); привычные имена — в libexec/gnubin */
    static const wchar_t *const gnu[] = { L"coreutils", L"gnu-sed", L"grep", L"findutils", L"diffutils" };
    for (int i = 0; i < 5; i++) {
        swprintf(src, MAX_PATH * 2, L"%ls\\usr\\local\\opt\\%ls\\libexec\\gnubin", root, gnu[i]);
        swprintf(dst, MAX_PATH * 2, L"%ls\\usr\\local\\bin", root);
        if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES) {
            g_noclobber = 1;
            copy_tree(src, dst);
            g_noclobber = 0;
        }
    }
    if (g_errors) {
        fprintf(stderr, "vdk: базовый набор установился не полностью (ошибок: %d)\n", g_errors);
        return 1;
    }
    if (g_dep_errors)
        fprintf(stderr, "vdk: не установились некоторые зависимости (%d) — часть программ может не запуститься\n",
                g_dep_errors);
    printf("Готово. Команда bash: macload bash (или просто macload)\n");
    return 0;
}

int brew_install(const char *package)
{
    g_errors = g_dep_errors = 0;
    install_one(package, NULL, 1);
    if (g_dep_errors)
        fprintf(stderr, "vdk: не установились некоторые зависимости (%d) — программа может не запуститься\n",
                g_dep_errors);
    if (g_errors) {
        fprintf(stderr, "vdk: не всё установилось (ошибок: %d)\n", g_errors);
        return 1;
    }
    printf("Готово. Программы пакета запускаются по имени: macload <имя>\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* MacPorts: готовые архивы .tbz2 с зеркала, префикс /opt/local        */
/* ------------------------------------------------------------------ */

uint8_t *bunzip2(const uint8_t *in, size_t inlen, size_t *outlen);

static const char *mp_mirror(void)
{
    const char *r = getenv("MACLOAD_MACPORTS_MIRROR");
    return r && *r ? r : "https://mirror.fcix.net/macports/packages";
}

/* Сравнение версий вида «5.3.20_0»: числа — как числа, остальное — по символам */
static int mp_cmp_ver(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            unsigned long long x = strtoull(a, (char **)&a, 10), y = strtoull(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
        } else {
            if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            a++; b++;
        }
    }
    return *a ? 1 : *b ? -1 : 0;
}

/* Имя файла архива (без каталога): версия-ревизия[+варианты] из «порт-версия_рев+вар.darwin_N.x86_64.tbz2» */
typedef struct { char file[320]; char ver[160]; int darwin; } mp_pick_t;

/* Найти в листинге каталога порта самый новый архив для x86_64; 0 — нашли, -1 — нет, -2 — нет такого порта */
static int mp_find(const char *port, mp_pick_t *pick)
{
    char url[600];
    snprintf(url, sizeof url, "%s/%s/", mp_mirror(), port);
    char *html = NULL;
    size_t len = 0;
    long st = get_u8(url, NULL, NULL, 1, &html, &len, NULL, 0);
    if (st == 404) { free(html); return -2; }
    if (st != 200 || !html) { free(html); fprintf(stderr, "   %s: зеркало MacPorts ответило HTTP %ld\n", port, st); return -1; }
    /* Архив под x86_64 (25 -> 24 -> 23), затем пакеты без архитектуры (noarch) */
    static const struct { const char *suffix; int darwin; } sfx[] = {
        { ".darwin_25.x86_64.tbz2", 25 }, { ".darwin_24.x86_64.tbz2", 24 }, { ".darwin_23.x86_64.tbz2", 23 },
        { ".darwin_25.noarch.tbz2", 25 }, { ".darwin_24.noarch.tbz2", 24 }, { ".darwin_23.noarch.tbz2", 23 },
        { ".any_any.noarch.tbz2", 0 }, { ".darwin_any.noarch.tbz2", 0 } };
    size_t pl = strlen(port);
    for (int di = 0; di < 8; di++) {
        const char *suffix = sfx[di].suffix;
        int found = 0;
        for (const char *p = strstr(html, "href=\""); p; p = strstr(p + 6, "href=\"")) {
            const char *a = p + 6, *e = strchr(a, '"');
            if (!e || (size_t)(e - a) >= 300) continue;
            char name[320];
            size_t k = 0;
            for (const char *q = a; q < e && k < sizeof name - 1; q++) {          /* %2B -> + */
                if (q[0] == '%' && q + 2 < e + 0 && !strncmp(q + 1, "2B", 2)) { name[k++] = '+'; q += 2; }
                else name[k++] = *q;
            }
            name[k] = 0;
            if (strncmp(name, port, pl) || name[pl] != '-' || !isdigit((unsigned char)name[pl + 1])) continue;
            size_t nl = strlen(name), sl = strlen(suffix);
            if (nl < sl || strcmp(name + nl - sl, suffix)) continue;
            char ver[160];
            snprintf(ver, sizeof ver, "%.*s", (int)(nl - sl - pl - 1), name + pl + 1);
            char key[160];                                   /* версия_рев без «+вариантов» */
            snprintf(key, sizeof key, "%s", ver);
            char *plus = strchr(key, '+');
            if (plus) *plus = 0;
            if (!found || mp_cmp_ver(key, pick->ver) > 0) {
                snprintf(pick->file, sizeof pick->file, "%s", name);
                snprintf(pick->ver, sizeof pick->ver, "%s", key);
                pick->darwin = sfx[di].darwin;
                found = 1;
            }
        }
        if (found) { free(html); return 0; }
    }
    free(html);
    return -1;
}

/* Найти запись в tar по имени (без распаковки): «+CONTENTS» -> копия содержимого */
static char *tar_find(const uint8_t *t, size_t n, const char *want)
{
    size_t off = 0;
    while (off + 512 <= n) {
        const uint8_t *h = t + off;
        if (!h[0]) break;
        uint64_t size = tar_num(h + 124, 12);
        char name[101];
        snprintf(name, sizeof name, "%.100s", h);
        const char *nm = name;
        while (nm[0] == '.' && nm[1] == '/') nm += 2;
        if (h[156] != 'x' && h[156] != 'g' && !strcmp(nm, want) && off + 512 + size <= n) {
            char *r = malloc(size + 1);
            memcpy(r, h + 512, size);
            r[size] = 0;
            return r;
        }
        off += 512 + ((size + 511) & ~(uint64_t)511);
    }
    return NULL;
}

static void mp_marker(const wchar_t *root, const char *port, const wchar_t *what, const char *data)
{
    wchar_t *wp = u8_to_w(port), path[MAX_PATH * 2];
    swprintf(path, MAX_PATH * 2, L"%ls\\opt\\local\\var\\vdk\\%ls%ls", root, wp, what);
    free(wp);
    write_file(path, (const uint8_t *)data, strlen(data));
}

static int mp_installed(const wchar_t *root, const char *port)
{
    wchar_t *wp = u8_to_w(port), path[MAX_PATH * 2];
    swprintf(path, MAX_PATH * 2, L"%ls\\opt\\local\\var\\vdk\\%ls.contents", root, wp);
    free(wp);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

/* «gettext-runtime-1.0_0» -> «gettext-runtime»; «libedit-20260512-3.1_0» -> «libedit»: пробуем
 * отрезать по дефисам справа налево, пока на зеркале не найдётся каталог такого порта */
static char *mp_dep_port(char *dep)
{
    for (size_t i = strlen(dep); i-- > 0; ) {
        if (dep[i] != '-') continue;
        dep[i] = 0;
        mp_pick_t pk;
        if (mp_find(dep, &pk) != -2) return dep;
        dep[i] = '-';
    }
    return dep;
}

static char *g_mp_done[512];
static int g_mp_ndone, g_mp_errors, g_mp_dep_errors;

/* libc++: на macOS она в системе (/usr/lib/libc++.1.dylib), у нас — нет. Берём сборку LLVM 18
 * (libc++, libc++abi, libunwind) из архива clang-18 MacPorts: нужны только три файла. */
static int libcxx_provide(const wchar_t *root)
{
    wchar_t chk[MAX_PATH * 2];
    swprintf(chk, MAX_PATH * 2, L"%ls\\usr\\lib\\libc++.1.dylib", root);
    if (GetFileAttributesW(chk) != INVALID_FILE_ATTRIBUTES) return 0;
    printf("== libcxx: системная libc++ нужна, беру libc++/libc++abi/libunwind из clang-18...\n");
    fflush(stdout);
    mp_pick_t pick;
    if (mp_find("clang-18", &pick) < 0) { fprintf(stderr, "   clang-18 не найден на зеркале\n"); return -1; }
    char url[700], eurl[800], *body = NULL;
    size_t len = 0, k = 0;
    snprintf(url, sizeof url, "%s/clang-18/%s", mp_mirror(), pick.file);
    for (const char *q = url; *q && k < sizeof eurl - 4; q++) {
        if (*q == '+') { memcpy(eurl + k, "%2B", 3); k += 3; } else eurl[k++] = *q;
    }
    eurl[k] = 0;
    long st = get_u8(eurl, NULL, NULL, 1, &body, &len, NULL, 0);
    if (st != 200 || !body) { fprintf(stderr, "   clang-18: не удалось скачать (HTTP %ld)\n", st); free(body); return -1; }
    size_t tlen = 0;
    uint8_t *tar = bunzip2((const uint8_t *)body, len, &tlen);
    free(body);
    if (!tar) { fprintf(stderr, "   clang-18: архив повреждён\n"); return -1; }
    static const extract_t files[] = {
        { "libexec/llvm-18/lib/libc++/libc++.1.0.dylib", "usr/lib/libc++.1.dylib", "usr/lib/libc++.dylib" },
        { "libexec/llvm-18/lib/libc++/libc++abi.1.0.dylib", "usr/lib/libc++abi.1.dylib", "usr/lib/libc++abi.dylib" },
        { "libexec/llvm-18/lib/libunwind/libunwind.1.0.dylib", "usr/lib/libunwind.1.dylib", "usr/lib/libunwind.dylib" },
        { NULL, NULL, NULL }
    };
    int nf = 0, nb = 0;
    g_tar_mode = 1; g_extract = files;
    int r = untar(tar, tlen, root, &nf, &nb);
    g_tar_mode = 0; g_extract = NULL;
    free(tar);
    if (r || nf < 3) { fprintf(stderr, "   libc++ в архиве clang-18 не найдена (файлов: %d)\n", nf); return -1; }
    printf("   установлено: libc++, libc++abi, libunwind -> /usr/lib\n");
    return 0;
}

/* 0 — готово, -1 — ошибка, -2 — такого порта нет в MacPorts */
static int mp_install_one(const char *port, int top)
{
    for (int i = 0; i < g_mp_ndone; i++) if (!strcmp(g_mp_done[i], port)) return 0;
    if (!strcmp(port, "libcxx")) return libcxx_provide(posixfs_root());
    if (!top && !strcmp(port, "libgcc")) return 0;   /* есть в системе (libgcc_s) */
    const wchar_t *root = posixfs_root();
    if (!top && mp_installed(root, port)) return 0;
    if (g_mp_ndone < 512) g_mp_done[g_mp_ndone++] = strdup(port);

    printf("== %s: ищу сборку в MacPorts...\n", port);
    fflush(stdout);
    mp_pick_t pick;
    int fr = mp_find(port, &pick);
    if (fr == -2) { if (top) return -2; fprintf(stderr, "   %s: такого порта нет в MacPorts\n", port); g_mp_dep_errors++; return -1; }
    if (fr < 0) {
        if (fr == -1) fprintf(stderr, "   %s: сборки для Intel (darwin 23-25) не нашлось\n", port);
        (top ? g_mp_errors++ : g_mp_dep_errors++);
        return -1;
    }
    printf("   версия %s (darwin_%d), загрузка...\n", pick.ver, pick.darwin);
    fflush(stdout);

    char url[700], *body = NULL;
    size_t len = 0;
    snprintf(url, sizeof url, "%s/%s/%s", mp_mirror(), port, pick.file);
    /* «+» в имени файла для сервера — %2B */
    char eurl[800];
    size_t k = 0;
    for (const char *q = url; *q && k < sizeof eurl - 4; q++) {
        if (*q == '+') { memcpy(eurl + k, "%2B", 3); k += 3; } else eurl[k++] = *q;
    }
    eurl[k] = 0;
    long st = get_u8(eurl, NULL, NULL, 1, &body, &len, NULL, 0);
    if (st != 200 || !body) {
        fprintf(stderr, "   %s: не удалось скачать (HTTP %ld)\n", port, st);
        free(body);
        (top ? g_mp_errors++ : g_mp_dep_errors++);
        return -1;
    }
    size_t tlen = 0;
    uint8_t *tar = bunzip2((const uint8_t *)body, len, &tlen);
    free(body);
    if (!tar) { fprintf(stderr, "   %s: архив повреждён (bzip2)\n", port); (top ? g_mp_errors++ : g_mp_dep_errors++); return -1; }

    /* Сначала зависимости: ссылки внутри пакета на их файлы должны уже существовать */
    char *contents = tar_find(tar, tlen, "+CONTENTS");
    for (const char *p = contents; p && (p = strstr(p, "@pkgdep ")); ) {
        p += 8;
        size_t ll = strcspn(p, "\r\n");
        char dep[200];
        snprintf(dep, sizeof dep, "%.*s", (int)(ll < sizeof dep ? ll : sizeof dep - 1), p);
        mp_install_one(mp_dep_port(dep), 0);
        p += ll;
    }

    wchar_t dest[MAX_PATH * 2];
    swprintf(dest, MAX_PATH * 2, L"%ls", root);
    int nfiles = 0, nbad = 0;
    g_tar_mode = 1;
    int r = untar(tar, tlen, dest, &nfiles, &nbad);
    g_tar_mode = 0;
    free(tar);
    if (!r) pending_retry(root);
    if (r) { fprintf(stderr, "   %s: ошибка в tar\n", port); free(contents); (top ? g_mp_errors++ : g_mp_dep_errors++); return -1; }
    mp_marker(root, port, L".contents", contents ? contents : "");
    free(contents);
    printf("   установлено: %d файлов -> /opt/local", nfiles);
    if (nbad) printf(" (ссылок ждут файлов из других пакетов: %d)", nbad);
    printf("\n");
    fflush(stdout);
    /* на Mac awk есть в системе; у MacPorts он зовётся gawk — скриптам нужно имя awk */
    if (!strcmp(port, "gawk")) {
        wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
        swprintf(a, MAX_PATH * 2, L"%ls\\opt\\local\\bin\\gawk", root);
        swprintf(b, MAX_PATH * 2, L"%ls\\opt\\local\\bin\\awk", root);
        copy_tree(a, b);
    }
    /* сертификаты openssl — ссылка на curl-ca-bundle, которого нет среди @pkgdep */
    if (!strncmp(port, "openssl", 7)) { mp_install_one("curl-ca-bundle", 0); pending_retry(root); }
    return 0;
}

int macports_install(const char *port)
{
    g_mp_errors = g_mp_dep_errors = 0;
    int r = mp_install_one(port, 1);
    if (r == -2) return -2;
    if (g_mp_dep_errors)
        fprintf(stderr, "vdk: не установились некоторые зависимости (%d) — программа может не запуститься\n", g_mp_dep_errors);
    if (g_mp_errors) { fprintf(stderr, "vdk: не всё установилось (ошибок: %d)\n", g_mp_errors); return 1; }
    printf("Готово. Программы пакета лежат в /opt/local/bin и запускаются по имени: vdk <имя>\n");
    return 0;
}

/* vdk install: сначала MacPorts, если порта нет — Homebrew */
int pkg_install(const char *name)
{
    const char *force = getenv("MACLOAD_USE_BREW");
    if (!force || !*force) {
        int r = macports_install(name);
        if (r != -2) return r;
        printf("Пакета %s нет в MacPorts, пробую Homebrew...\n", name);
    }
    return brew_install(name);
}
