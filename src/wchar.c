/*
 * wchar.c — локаль, многобайтные строки и широкие символы.
 *
 * На macOS wchar_t — 32 бита (UTF-32), на Windows — 16. Поэтому все wcs*
 * функции свои. Локалей две: «C» (байт = символ) и UTF-8; какая —
 * решает setlocale() по LANG/LC_ALL/LC_CTYPE, как на macOS.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int *libsys_errno_ptr(void);
unsigned long mac_maskrune(int c, unsigned long f);    /* libc_extra.c */

#define M_EILSEQ 92
#define WEOF_ 0xFFFFFFFFu

typedef uint32_t mwchar;
typedef struct { int32_t need; uint32_t acc; int32_t min; int32_t pad[29]; } mbst;   /* mbstate_t: 128 байт */

static int g_utf8;
int g_mb_cur_max = 1;                    /* ___mb_cur_max (данные) */
static char g_lc_name[7][64] = { "C", "C", "C", "C", "C", "C", "C" };

int locale_is_utf8(void) { return g_utf8; }

/* ------------------------------------------------------------------ */
/* setlocale                                                           */
/* ------------------------------------------------------------------ */

static const char *const cat_env[7] = { "LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY",
                                         "LC_NUMERIC", "LC_TIME", "LC_MESSAGES" };
const char *libsys_getenv(const char *name);

static int name_is_utf8(const char *n)
{
    const char *dot = strchr(n, '.');
    if (!dot) return 0;
    return !_strnicmp(dot + 1, "UTF-8", 5) || !_strnicmp(dot + 1, "UTF8", 4);
}

static const char *resolve(int cat)
{
    const char *v = libsys_getenv("LC_ALL");
    if (v && *v) return v;
    v = libsys_getenv(cat_env[cat]);
    if (v && *v) return v;
    v = libsys_getenv("LANG");
    if (v && *v) return v;
    return "C";
}

static int valid_name(const char *n)
{
    if (!strcmp(n, "C") || !strcmp(n, "POSIX")) return 1;
    size_t l = strlen(n);
    if (l < 1 || l >= 60) return 0;
    for (const char *p = n; *p; p++)
        if (!(*p == '_' || *p == '.' || *p == '-' || *p == '@' || (*p >= 'a' && *p <= 'z') ||
              (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) return 0;
    return 1;
}

static void set_cat(int cat, const char *n)
{
    if (!strcmp(n, "POSIX")) n = "C";
    snprintf(g_lc_name[cat], sizeof g_lc_name[cat], "%s", n);
    if (cat == 2) {
        g_utf8 = name_is_utf8(n);
        g_mb_cur_max = g_utf8 ? 6 : 1;
    }
}

SYSV static char *m_setlocale(int cat, const char *loc)
{
    static char all[7 * 64];
    if (cat < 0 || cat > 6) { SET_ERRNO(22); return NULL; }
    if (loc) {
        if (cat == 0) {
            if (*loc) {
                if (!valid_name(loc)) return NULL;
                for (int c = 1; c < 7; c++) set_cat(c, loc);
            } else {
                for (int c = 1; c < 7; c++) if (!valid_name(resolve(c))) return NULL;
                for (int c = 1; c < 7; c++) set_cat(c, resolve(c));
            }
        } else {
            const char *n = *loc ? loc : resolve(cat);
            if (!valid_name(n)) return NULL;
            set_cat(cat, n);
        }
    }
    if (cat != 0) return g_lc_name[cat];
    int same = 1;
    for (int c = 2; c < 7; c++) if (strcmp(g_lc_name[c], g_lc_name[1])) same = 0;
    if (same) return g_lc_name[1];
    snprintf(all, sizeof all, "%s/%s/%s/%s/%s/%s", g_lc_name[1], g_lc_name[2], g_lc_name[3],
             g_lc_name[4], g_lc_name[5], g_lc_name[6]);
    return all;
}

/* locale_t: одна «локаль» на всех */
static char g_locale_obj[16];
SYSV static void *m_newlocale(int mask, const char *n, void *base) { return g_locale_obj; }
SYSV static void *m_duplocale(void *l) { return g_locale_obj; }
SYSV static void  m_freelocale(void *l) { }
SYSV static void *m_uselocale(void *l) { return (void *)-1; }   /* LC_GLOBAL_LOCALE */
SYSV static const char *m_querylocale(int mask, void *l)
{
    for (int c = 1; c < 7; c++) if (mask & (1 << (c - 1))) return g_lc_name[c];
    return g_lc_name[2];
}
SYSV static int m_mb_cur_max_fn(void) { return g_mb_cur_max; }
SYSV static int m_mb_cur_max_l(void *l) { return g_mb_cur_max; }

/* struct lconv macOS: 10 указателей, затем 14 char */
typedef struct {
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol,
         *mon_decimal_point, *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes,
         n_sep_by_space, p_sign_posn, n_sign_posn, int_p_cs_precedes, int_n_cs_precedes,
         int_p_sep_by_space, int_n_sep_by_space, int_p_sign_posn, int_n_sign_posn;
} mac_lconv;
static char s_dot[] = ".", s_empty[] = "";
static mac_lconv g_lconv = { s_dot, s_empty, s_empty, s_empty, s_empty, s_empty, s_empty, s_empty,
                             s_empty, s_empty, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127,
                             127, 127, 127, 127 };
SYSV static mac_lconv *m_localeconv(void) { return &g_lconv; }

SYSV static const char *m_nl_langinfo(int item)
{
    static const char *const day[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const mon[] = { "January", "February", "March", "April", "May", "June", "July",
                                       "August", "September", "October", "November", "December" };
    switch (item) {
    case 0: return g_utf8 ? "UTF-8" : "US-ASCII";
    case 1: return "%a %b %e %H:%M:%S %Y";
    case 2: return "%m/%d/%Y";
    case 3: return "%H:%M:%S";
    case 4: return "%I:%M:%S %p";
    case 5: return "AM";
    case 6: return "PM";
    case 50: return ".";
    case 51: return "";
    case 52: return "^[yY]";
    case 53: return "^[nN]";
    case 54: return "yes";
    case 55: return "no";
    case 56: return "";
    case 57: return "md";
    }
    static char ab[4][4];
    static int k;
    if (item >= 7 && item <= 13) return day[item - 7];
    if (item >= 21 && item <= 32) return mon[item - 21];
    if (item >= 14 && item <= 20) { k = (k + 1) & 3; snprintf(ab[k], 4, "%s", day[item - 14]); return ab[k]; }
    if (item >= 33 && item <= 44) { k = (k + 1) & 3; snprintf(ab[k], 4, "%s", mon[item - 33]); return ab[k]; }
    return "";
}

/* ------------------------------------------------------------------ */
/* Многобайтные <-> широкие                                            */
/* ------------------------------------------------------------------ */

static mbst g_mbr_state, g_mbrlen_state, g_mbsr_state;

/* Разобрать до n байт. Возвращает число байт, (size_t)-2 (неполный), (size_t)-1 (ошибка) */
static size_t mbr(mwchar *pwc, const unsigned char *s, size_t n, mbst *st)
{
    if (!s) { memset(st, 0, 16); return 0; }
    if (!n) return (size_t)-2;
    if (!g_utf8) {
        if (pwc) *pwc = s[0];
        return s[0] ? 1 : 0;
    }
    size_t i = 0;
    uint32_t acc = st->acc;
    int need = st->need, min = st->min;
    if (!need) {
        unsigned c = s[i++];
        if (c < 0x80) { if (pwc) *pwc = c; return c ? 1 : 0; }
        if (c >= 0xC2 && c <= 0xDF) { need = 1; acc = c & 0x1F; min = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { need = 2; acc = c & 0x0F; min = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { need = 3; acc = c & 0x07; min = 0x10000; }
        else { memset(st, 0, 16); SET_ERRNO(M_EILSEQ); return (size_t)-1; }
    }
    while (need && i < n) {
        unsigned c = s[i++];
        if ((c & 0xC0) != 0x80) { memset(st, 0, 16); SET_ERRNO(M_EILSEQ); return (size_t)-1; }
        acc = acc << 6 | (c & 0x3F);
        need--;
    }
    if (need) {
        st->need = need; st->acc = acc; st->min = min;
        return (size_t)-2;
    }
    memset(st, 0, 16);
    if (acc < (uint32_t)min || acc > 0x10FFFF || (acc >= 0xD800 && acc < 0xE000)) { SET_ERRNO(M_EILSEQ); return (size_t)-1; }
    if (pwc) *pwc = acc;
    return acc ? i : 0;
}

/* Закодировать символ; 0 — нельзя (EILSEQ) */
static size_t enc(char *o, mwchar wc)
{
    if (!g_utf8) {
        if (wc > 0xFF) return 0;
        o[0] = (char)wc;
        return 1;
    }
    if (wc < 0x80) { o[0] = (char)wc; return 1; }
    if (wc < 0x800) { o[0] = (char)(0xC0 | wc >> 6); o[1] = (char)(0x80 | (wc & 0x3F)); return 2; }
    if (wc >= 0xD800 && wc < 0xE000) return 0;
    if (wc < 0x10000) { o[0] = (char)(0xE0 | wc >> 12); o[1] = (char)(0x80 | ((wc >> 6) & 0x3F)); o[2] = (char)(0x80 | (wc & 0x3F)); return 3; }
    if (wc > 0x10FFFF) return 0;
    o[0] = (char)(0xF0 | wc >> 18); o[1] = (char)(0x80 | ((wc >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((wc >> 6) & 0x3F)); o[3] = (char)(0x80 | (wc & 0x3F));
    return 4;
}

SYSV static size_t m_mbrtowc(mwchar *pwc, const char *s, size_t n, mbst *ps)
{
    if (!s) return mbr(NULL, NULL, 0, ps ? ps : &g_mbr_state);
    return mbr(pwc, (const unsigned char *)s, n, ps ? ps : &g_mbr_state);
}
SYSV static size_t m_mbrlen(const char *s, size_t n, mbst *ps)
{
    return mbr(NULL, (const unsigned char *)s, n, ps ? ps : &g_mbrlen_state);
}
SYSV static int m_mbtowc(mwchar *pwc, const char *s, size_t n)
{
    static mbst st;
    if (!s) { memset(&st, 0, sizeof st); return 0; }
    size_t r = mbr(pwc, (const unsigned char *)s, n, &st);
    if (r == (size_t)-2 || r == (size_t)-1) { memset(&st, 0, sizeof st); SET_ERRNO(M_EILSEQ); return -1; }
    return (int)r;
}
SYSV static int m_mblen(const char *s, size_t n) { return m_mbtowc(NULL, s, n); }
SYSV static int m_mbsinit(const mbst *ps) { return !ps || ps->need == 0; }

SYSV static size_t m_mbsnrtowcs(mwchar *dst, const char **src, size_t nms, size_t len, mbst *ps)
{
    mbst *st = ps ? ps : &g_mbsr_state;
    const unsigned char *s = (const unsigned char *)*src;
    size_t count = 0;
    while (!dst || count < len) {
        mwchar wc;
        size_t r = mbr(&wc, s, nms, st);
        if (r == (size_t)-1) { if (dst) *src = (const char *)s; return (size_t)-1; }
        if (r == (size_t)-2) { if (dst) *src = (const char *)s + nms; return count; }
        if (r == 0) { if (dst) { dst[count] = 0; *src = NULL; } return count; }
        if (dst) dst[count] = wc;
        s += r; nms -= r; count++;
    }
    *src = (const char *)s;
    return count;
}
SYSV static size_t m_mbsrtowcs(mwchar *dst, const char **src, size_t len, mbst *ps)
{
    return m_mbsnrtowcs(dst, src, (size_t)-1 / 2, len, ps);
}
SYSV static size_t m_mbstowcs(mwchar *dst, const char *src, size_t len)
{
    mbst st;
    memset(&st, 0, sizeof st);
    const char *s = src;
    return m_mbsrtowcs(dst, &s, len, &st);
}

SYSV static size_t m_wcrtomb(char *s, mwchar wc, mbst *ps)
{
    char tmp[8];
    if (!s) s = tmp, wc = 0;
    size_t n = enc(s, wc);
    if (!n) { SET_ERRNO(M_EILSEQ); return (size_t)-1; }
    return n;
}
SYSV static int m_wctomb(char *s, mwchar wc)
{
    if (!s) return 0;
    size_t n = enc(s, wc);
    if (!n) { SET_ERRNO(M_EILSEQ); return -1; }
    return (int)n;
}

SYSV static size_t m_wcsnrtombs(char *dst, const mwchar **src, size_t nwc, size_t len, mbst *ps)
{
    const mwchar *w = *src;
    size_t count = 0;
    char tmp[8];
    for (; nwc > 0; w++, nwc--) {
        size_t n = enc(tmp, *w);
        if (!n) { SET_ERRNO(M_EILSEQ); if (dst) *src = w; return (size_t)-1; }
        if (*w == 0) { if (dst) { dst[count] = 0; *src = NULL; } return count; }
        if (dst) {
            if (count + n > len) break;
            memcpy(dst + count, tmp, n);
        }
        count += n;
    }
    if (dst) *src = w;
    return count;
}
SYSV static size_t m_wcsrtombs(char *dst, const mwchar **src, size_t len, mbst *ps)
{
    return m_wcsnrtombs(dst, src, (size_t)-1 / 8, len, ps);
}
SYSV static size_t m_wcstombs(char *dst, const mwchar *src, size_t len)
{
    const mwchar *s = src;
    return m_wcsrtombs(dst, &s, len, NULL);
}

SYSV static uint32_t m_btowc(int c)
{
    if (c == -1) return WEOF_;
    c &= 0xFF;
    if (g_utf8 && c >= 0x80) return WEOF_;
    return (uint32_t)c;
}
SYSV static int m_wctob(uint32_t wc)
{
    if (wc < 0x80 || (!g_utf8 && wc < 0x100)) return (int)wc;
    return -1;
}

/* ------------------------------------------------------------------ */
/* wcs* и wmem* (32-битные)                                            */
/* ------------------------------------------------------------------ */

SYSV static size_t m_wcslen(const mwchar *s) { size_t n = 0; while (s[n]) n++; return n; }
SYSV static size_t m_wcsnlen(const mwchar *s, size_t m) { size_t n = 0; while (n < m && s[n]) n++; return n; }
SYSV static mwchar *m_wcschr(const mwchar *s, mwchar c) { for (;; s++) { if (*s == c) return (mwchar *)s; if (!*s) return NULL; } }
SYSV static mwchar *m_wcsrchr(const mwchar *s, mwchar c) { const mwchar *r = NULL; for (;; s++) { if (*s == c) r = s; if (!*s) return (mwchar *)r; } }
SYSV static int m_wcscmp(const mwchar *a, const mwchar *b)
{
    while (*a && *a == *b) a++, b++;
    return *a < *b ? -1 : *a > *b;
}
SYSV static int m_wcsncmp(const mwchar *a, const mwchar *b, size_t n)
{
    for (; n; n--, a++, b++) { if (*a != *b) return *a < *b ? -1 : 1; if (!*a) return 0; }
    return 0;
}
SYSV static mwchar *m_wcscpy(mwchar *d, const mwchar *s) { mwchar *r = d; while ((*d++ = *s++)); return r; }
SYSV static mwchar *m_wcsncpy(mwchar *d, const mwchar *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
SYSV static mwchar *m_wcscat(mwchar *d, const mwchar *s) { m_wcscpy(d + m_wcslen(d), s); return d; }
SYSV static mwchar *m_wcsdup(const mwchar *s)
{
    size_t n = (m_wcslen(s) + 1) * sizeof(mwchar);
    mwchar *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
SYSV static mwchar *m_wcsstr(const mwchar *h, const mwchar *n)
{
    size_t nl = m_wcslen(n);
    if (!nl) return (mwchar *)h;
    for (; *h; h++) if (!m_wcsncmp(h, n, nl)) return (mwchar *)h;
    return NULL;
}
SYSV static size_t m_wcsspn(const mwchar *s, const mwchar *a) { size_t n = 0; while (s[n] && m_wcschr(a, s[n])) n++; return n; }
SYSV static size_t m_wcscspn(const mwchar *s, const mwchar *a) { size_t n = 0; while (s[n] && !m_wcschr(a, s[n])) n++; return n; }
SYSV static mwchar *m_wcspbrk(const mwchar *s, const mwchar *a) { for (; *s; s++) if (m_wcschr(a, *s)) return (mwchar *)s; return NULL; }
SYSV static mwchar *m_wmemchr(const mwchar *s, mwchar c, size_t n) { for (; n; n--, s++) if (*s == c) return (mwchar *)s; return NULL; }
SYSV static mwchar *m_wmemcpy(mwchar *d, const mwchar *s, size_t n) { memcpy(d, s, n * 4); return d; }
SYSV static mwchar *m_wmemmove(mwchar *d, const mwchar *s, size_t n) { memmove(d, s, n * 4); return d; }
SYSV static mwchar *m_wmemset(mwchar *d, mwchar c, size_t n) { for (size_t i = 0; i < n; i++) d[i] = c; return d; }
SYSV static int m_wmemcmp(const mwchar *a, const mwchar *b, size_t n)
{
    for (; n; n--, a++, b++) if (*a != *b) return *a < *b ? -1 : 1;
    return 0;
}
SYSV static long long m_wcstol(const mwchar *s, mwchar **end, int base)
{
    char buf[128];
    size_t i = 0;
    for (; s[i] && s[i] < 0x80 && i < sizeof buf - 1; i++) buf[i] = (char)s[i];
    buf[i] = 0;
    char *e;
    long long r = strtoll(buf, &e, base);
    if (end) *end = (mwchar *)(s + (e - buf));
    return r;
}

/* ------------------------------------------------------------------ */
/* Классы и регистр                                                    */
/* ------------------------------------------------------------------ */

#define CT_A 0x100u
#define CT_C 0x200u
#define CT_D 0x400u
#define CT_G 0x800u
#define CT_L 0x1000u
#define CT_P 0x2000u
#define CT_S 0x4000u
#define CT_U 0x8000u
#define CT_X 0x10000u
#define CT_B 0x20000u
#define CT_R 0x40000u

SYSV static uint32_t m_wctype(const char *name)
{
    static const struct { const char *n; uint32_t m; } t[] = {
        { "alnum", CT_A | CT_D }, { "alpha", CT_A }, { "blank", CT_B }, { "cntrl", CT_C },
        { "digit", CT_D }, { "graph", CT_G }, { "lower", CT_L }, { "print", CT_R },
        { "punct", CT_P }, { "space", CT_S }, { "upper", CT_U }, { "xdigit", CT_X },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(name, t[i].n)) return t[i].m;
    return 0;
}
SYSV static int m_iswctype(uint32_t wc, uint32_t m) { return wc != WEOF_ && mac_maskrune((int)wc, m) != 0; }
#define ISW(name, mask) SYSV static int m_##name(uint32_t wc) { return m_iswctype(wc, mask); }
ISW(iswalnum, CT_A | CT_D) ISW(iswalpha, CT_A) ISW(iswblank, CT_B) ISW(iswcntrl, CT_C)
ISW(iswdigit, CT_D) ISW(iswgraph, CT_G) ISW(iswlower, CT_L) ISW(iswprint, CT_R)
ISW(iswpunct, CT_P) ISW(iswspace, CT_S) ISW(iswupper, CT_U) ISW(iswxdigit, CT_X)
#undef ISW

static uint32_t map_case(uint32_t wc, DWORD flag)
{
    if (wc < 0x80) {
        if (flag == LCMAP_LOWERCASE) return (wc >= 'A' && wc <= 'Z') ? wc + 32 : wc;
        return (wc >= 'a' && wc <= 'z') ? wc - 32 : wc;
    }
    if (wc > 0xFFFF || (wc >= 0xD800 && wc < 0xE000) || (!g_utf8 && wc > 0xFF)) return wc;
    WCHAR in = (WCHAR)wc, out = 0;
    if (LCMapStringW(LOCALE_INVARIANT, flag, &in, 1, &out, 1) == 1) return out;
    return wc;
}
SYSV static uint32_t m_towlower(uint32_t wc) { return wc == WEOF_ ? wc : map_case(wc, LCMAP_LOWERCASE); }
SYSV static uint32_t m_towupper(uint32_t wc) { return wc == WEOF_ ? wc : map_case(wc, LCMAP_UPPERCASE); }

/* ------------------------------------------------------------------ */
/* Ширина символа на экране                                            */
/* ------------------------------------------------------------------ */

static const uint32_t wide_ranges[][2] = {
    { 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x2329, 0x232A }, { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 },
    { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267F, 0x267F },
    { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 }, { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 },
    { 0x26CE, 0x26CE }, { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 },
    { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B }, { 0x2728, 0x2728 },
    { 0x274C, 0x274C }, { 0x274E, 0x274E }, { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 },
    { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF }, { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 },
    { 0x2E80, 0x303E }, { 0x3041, 0x33FF }, { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF }, { 0xA000, 0xA4CF },
    { 0xA960, 0xA97F }, { 0xAC00, 0xD7A3 }, { 0xF900, 0xFAFF }, { 0xFE10, 0xFE19 }, { 0xFE30, 0xFE6F },
    { 0xFF00, 0xFF60 }, { 0xFFE0, 0xFFE6 }, { 0x16FE0, 0x16FE4 }, { 0x17000, 0x18CFF },
    { 0x1B000, 0x1B2FF }, { 0x1F004, 0x1F004 }, { 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E },
    { 0x1F191, 0x1F19A }, { 0x1F200, 0x1F251 }, { 0x1F300, 0x1F64F }, { 0x1F680, 0x1F6FF },
    { 0x1F7E0, 0x1F7EB }, { 0x1F900, 0x1F9FF }, { 0x1FA70, 0x1FAFF }, { 0x20000, 0x3FFFD },
};

static int in_ranges(uint32_t c, const uint32_t (*r)[2], size_t n)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (c < r[m][0]) hi = m;
        else if (c > r[m][1]) lo = m + 1;
        else return 1;
    }
    return 0;
}

SYSV static int m_wcwidth(uint32_t c)
{
    if (c == 0) return 0;
    if (c < 0x20 || (c >= 0x7F && c < 0xA0)) return -1;
    if (!g_utf8) return c < 0x100 ? 1 : -1;
    if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return -1;
    /* нулевая ширина: комбинирующие знаки, невидимые форматирующие */
    if ((c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x2064) ||
        c == 0xFEFF || (c >= 0x1160 && c <= 0x11FF) || (c >= 0xFE00 && c <= 0xFE0F) ||
        (c >= 0xE0000 && c <= 0xE0FFF) || c == 0xAD)
        return c == 0xAD ? 1 : 0;
    if (c < 0x10000) {
        WCHAR w = (WCHAR)c;
        WORD t = 0;
        if (GetStringTypeW(CT_CTYPE3, &w, 1, &t) && (t & C3_NONSPACING) && !(t & C3_ALPHA)) return 0;
    } else if ((c >= 0x1D167 && c <= 0x1D169) || (c >= 0x1D173 && c <= 0x1D182) ||
               (c >= 0x1F3FB && c <= 0x1F3FF)) return c >= 0x1F3FB ? 2 : 0;
    return in_ranges(c, wide_ranges, sizeof wide_ranges / sizeof wide_ranges[0]) ? 2 : 1;
}

SYSV static int m_wcswidth(const mwchar *s, size_t n)
{
    int w = 0;
    for (; n && *s; s++, n--) {
        int k = m_wcwidth(*s);
        if (k < 0) return -1;
        w += k;
    }
    return w;
}

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry wchar_shims[] = {
    F(_setlocale, m_setlocale), F(_newlocale, m_newlocale), F(_duplocale, m_duplocale),
    F(_freelocale, m_freelocale), F(_uselocale, m_uselocale), F(_querylocale, m_querylocale),
    F(_localeconv, m_localeconv), F(_nl_langinfo, m_nl_langinfo),
    F(___mb_cur_max, &g_mb_cur_max), F(____mb_cur_max, m_mb_cur_max_fn), F(____mb_cur_max_l, m_mb_cur_max_l),
    F(_mbrtowc, m_mbrtowc), F(_mbrlen, m_mbrlen), F(_mbtowc, m_mbtowc), F(_mblen, m_mblen),
    F(_mbsinit, m_mbsinit), F(_mbsrtowcs, m_mbsrtowcs), F(_mbsnrtowcs, m_mbsnrtowcs),
    F(_mbstowcs, m_mbstowcs), F(_wcrtomb, m_wcrtomb), F(_wctomb, m_wctomb),
    F(_wcsrtombs, m_wcsrtombs), F(_wcsnrtombs, m_wcsnrtombs), F(_wcstombs, m_wcstombs),
    F(_btowc, m_btowc), F(_wctob, m_wctob),
    F(_wcslen, m_wcslen), F(_wcsnlen, m_wcsnlen), F(_wcschr, m_wcschr), F(_wcsrchr, m_wcsrchr),
    F(_wcscmp, m_wcscmp), F(_wcsncmp, m_wcsncmp), F(_wcscoll, m_wcscmp), F(_wcscpy, m_wcscpy),
    F(_wcsncpy, m_wcsncpy), F(_wcscat, m_wcscat), F(_wcsdup, m_wcsdup), F(_wcsstr, m_wcsstr),
    F(_wcsspn, m_wcsspn), F(_wcscspn, m_wcscspn), F(_wcspbrk, m_wcspbrk), F(_wcstol, m_wcstol),
    F(_wmemchr, m_wmemchr), F(_wmemcpy, m_wmemcpy), F(_wmemmove, m_wmemmove),
    F(_wmemset, m_wmemset), F(_wmemcmp, m_wmemcmp),
    F(_wctype, m_wctype), F(_iswctype, m_iswctype),
    F(_iswalnum, m_iswalnum), F(_iswalpha, m_iswalpha), F(_iswblank, m_iswblank),
    F(_iswcntrl, m_iswcntrl), F(_iswdigit, m_iswdigit), F(_iswgraph, m_iswgraph),
    F(_iswlower, m_iswlower), F(_iswprint, m_iswprint), F(_iswpunct, m_iswpunct),
    F(_iswspace, m_iswspace), F(_iswupper, m_iswupper), F(_iswxdigit, m_iswxdigit),
    F(_towlower, m_towlower), F(_towupper, m_towupper), F(_wcwidth, m_wcwidth), F(_wcswidth, m_wcswidth),
    { NULL, NULL }
};
