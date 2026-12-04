/*
 * iconv.c — HLE /usr/lib/libiconv.2.dylib и минимальный CoreFoundation.
 *
 * iconv: UTF-8, UTF-16/32 (LE/BE, с BOM), UCS-2/4, WCHAR_T (UTF-32LE на
 * macOS), ASCII, ISO-8859-1 и однобайтные кодовые страницы Windows
 * (CP1251, CP866, KOI8-R, ISO-8859-x…). Суффиксы //TRANSLIT и //IGNORE.
 *
 * CoreFoundation: libintl (gettext) спрашивает у него язык пользователя.
 * Отвечаем «ничего не знаю» — libintl берёт язык из LANG/LC_*.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int *libsys_errno_ptr(void);

#define M_E2BIG  7
#define M_EINVAL 22
#define M_EILSEQ 92

enum { E_UTF8, E_UTF16LE, E_UTF16BE, E_UTF16, E_UTF32LE, E_UTF32BE, E_UTF32, E_ASCII, E_CP };

typedef struct {
    int from, to;
    UINT from_cp, to_cp;
    uint32_t from_tab[256];           /* однобайтная кодировка -> Unicode */
    int translit, ignore;
    int from_bom_done, to_bom_done, from_be;   /* для UTF-16/32 без указания порядка */
} conv;

static const struct { const char *name; UINT cp; } cp_names[] = {
    { "CP1250", 1250 }, { "CP1251", 1251 }, { "CP1252", 1252 }, { "CP1253", 1253 }, { "CP1254", 1254 },
    { "CP1255", 1255 }, { "CP1256", 1256 }, { "CP1257", 1257 }, { "CP1258", 1258 },
    { "WINDOWS-1250", 1250 }, { "WINDOWS-1251", 1251 }, { "WINDOWS-1252", 1252 }, { "WINDOWS-1253", 1253 },
    { "WINDOWS-1254", 1254 }, { "WINDOWS-1255", 1255 }, { "WINDOWS-1256", 1256 }, { "WINDOWS-1257", 1257 },
    { "CP866", 866 }, { "IBM866", 866 }, { "CP437", 437 }, { "CP850", 850 },
    { "KOI8-R", 20866 }, { "KOI8-U", 21866 }, { "MACINTOSH", 10000 }, { "MAC", 10000 }, { "MACROMAN", 10000 },
    { "ISO-8859-2", 28592 }, { "ISO-8859-3", 28593 }, { "ISO-8859-4", 28594 }, { "ISO-8859-5", 28595 },
    { "ISO-8859-6", 28596 }, { "ISO-8859-7", 28597 }, { "ISO-8859-8", 28598 }, { "ISO-8859-9", 28599 },
    { "ISO-8859-13", 28603 }, { "ISO-8859-15", 28605 }, { "LATIN2", 28592 }, { "LATIN9", 28605 },
};

static int parse_enc(const char *in, UINT *cp, int *translit, int *ignore)
{
    char n[64];
    size_t l = 0;
    for (; in[l] && l < sizeof n - 1; l++) n[l] = (char)((in[l] >= 'a' && in[l] <= 'z') ? in[l] - 32 : in[l]);
    n[l] = 0;
    char *sl = strstr(n, "//");
    if (sl) {
        if (strstr(sl, "TRANSLIT")) *translit = 1;
        if (strstr(sl, "IGNORE")) *ignore = 1;
        *sl = 0;
    }
    *cp = 0;
    if (!n[0] || !strcmp(n, "UTF-8") || !strcmp(n, "UTF8")) return E_UTF8;
    if (!strcmp(n, "UTF-16LE") || !strcmp(n, "UCS-2LE") || !strcmp(n, "UCS-2-INTERNAL")) return E_UTF16LE;
    if (!strcmp(n, "UTF-16BE") || !strcmp(n, "UCS-2BE") || !strcmp(n, "UCS-2")) return E_UTF16BE;
    if (!strcmp(n, "UTF-16") || !strcmp(n, "UNICODE")) return E_UTF16;
    if (!strcmp(n, "UTF-32LE") || !strcmp(n, "UCS-4LE") || !strcmp(n, "WCHAR_T") || !strcmp(n, "UCS-4-INTERNAL")) return E_UTF32LE;
    if (!strcmp(n, "UTF-32BE") || !strcmp(n, "UCS-4BE") || !strcmp(n, "UCS-4")) return E_UTF32BE;
    if (!strcmp(n, "UTF-32")) return E_UTF32;
    if (!strcmp(n, "ASCII") || !strcmp(n, "US-ASCII") || !strcmp(n, "ANSI_X3.4-1968") || !strcmp(n, "646") || !strcmp(n, "C") || !strcmp(n, "POSIX")) return E_ASCII;
    if (!strcmp(n, "ISO-8859-1") || !strcmp(n, "ISO8859-1") || !strcmp(n, "LATIN1") || !strcmp(n, "L1")) { *cp = 28591; return E_CP; }
    for (size_t i = 0; i < sizeof cp_names / sizeof cp_names[0]; i++)
        if (!strcmp(n, cp_names[i].name)) { *cp = cp_names[i].cp; return E_CP; }
    if (!strncmp(n, "CP", 2) && n[2] >= '0' && n[2] <= '9') { *cp = (UINT)atoi(n + 2); return E_CP; }
    return -1;
}

SYSV static void *m_iconv_open(const char *to, const char *from)
{
    conv *c = calloc(1, sizeof *c);
    if (!c) { SET_ERRNO(12); return (void *)-1; }
    int t1 = 0, i1 = 0, t2 = 0, i2 = 0;
    c->to = parse_enc(to, &c->to_cp, &t1, &i1);
    c->from = parse_enc(from, &c->from_cp, &t2, &i2);
    c->translit = t1; c->ignore = i1;
    if (c->to < 0 || c->from < 0 ||
        (c->from_cp && !IsValidCodePage(c->from_cp)) || (c->to_cp && !IsValidCodePage(c->to_cp))) {
        free(c);
        SET_ERRNO(M_EINVAL);
        return (void *)-1;
    }
    if (c->from == E_CP) {
        CPINFO ci;
        if (!GetCPInfo(c->from_cp, &ci) || ci.MaxCharSize != 1) { free(c); SET_ERRNO(M_EINVAL); return (void *)-1; }
        for (int b = 0; b < 256; b++) {
            char ch = (char)b;
            WCHAR w = 0;
            c->from_tab[b] = MultiByteToWideChar(c->from_cp, MB_ERR_INVALID_CHARS, &ch, 1, &w, 1) == 1 ? w : 0xFFFFFFFFu;
        }
    }
    if (c->to == E_CP) {
        CPINFO ci;
        if (!GetCPInfo(c->to_cp, &ci) || ci.MaxCharSize != 1) { free(c); SET_ERRNO(M_EINVAL); return (void *)-1; }
    }
    return c;
}

SYSV static int m_iconv_close(void *cd)
{
    if (cd == (void *)-1 || !cd) { SET_ERRNO(9); return -1; }
    free(cd);
    return 0;
}

/* Прочитать символ: >0 — байт, 0 — неполный, -1 — ошибка */
static int decode(conv *c, const uint8_t *s, size_t n, uint32_t *cp)
{
    switch (c->from) {
    case E_UTF8: {
        if (!n) return 0;
        uint32_t b = s[0];
        if (b < 0x80) { *cp = b; return 1; }
        int need; uint32_t v, min;
        if (b >= 0xC2 && b <= 0xDF) { need = 1; v = b & 0x1F; min = 0x80; }
        else if (b >= 0xE0 && b <= 0xEF) { need = 2; v = b & 0x0F; min = 0x800; }
        else if (b >= 0xF0 && b <= 0xF4) { need = 3; v = b & 0x07; min = 0x10000; }
        else return -1;
        if (n < (size_t)need + 1) return 0;
        for (int i = 1; i <= need; i++) {
            if ((s[i] & 0xC0) != 0x80) return -1;
            v = v << 6 | (s[i] & 0x3F);
        }
        if (v < min || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000)) return -1;
        *cp = v;
        return need + 1;
    }
    case E_UTF16LE: case E_UTF16BE: case E_UTF16: {
        if (n < 2) return 0;
        int be = c->from == E_UTF16BE || (c->from == E_UTF16 && c->from_be);
        uint32_t u = be ? (uint32_t)(s[0] << 8 | s[1]) : (uint32_t)(s[1] << 8 | s[0]);
        if (u >= 0xD800 && u < 0xDC00) {
            if (n < 4) return 0;
            uint32_t l = be ? (uint32_t)(s[2] << 8 | s[3]) : (uint32_t)(s[3] << 8 | s[2]);
            if (l < 0xDC00 || l >= 0xE000) return -1;
            *cp = 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00);
            return 4;
        }
        if (u >= 0xDC00 && u < 0xE000) return -1;
        *cp = u;
        return 2;
    }
    case E_UTF32LE: case E_UTF32BE: case E_UTF32: {
        if (n < 4) return 0;
        int be = c->from == E_UTF32BE || (c->from == E_UTF32 && c->from_be);
        uint32_t u = be ? (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | s[3]
                        : (uint32_t)s[3] << 24 | (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
        if (u > 0x10FFFF || (u >= 0xD800 && u < 0xE000)) return -1;
        *cp = u;
        return 4;
    }
    case E_ASCII:
        if (!n) return 0;
        if (s[0] >= 0x80) return -1;
        *cp = s[0];
        return 1;
    default:
        if (!n) return 0;
        if (c->from_tab[s[0]] == 0xFFFFFFFFu) return -1;
        *cp = c->from_tab[s[0]];
        return 1;
    }
}

/* Записать символ: >0 — байт, 0 — не влезло, -1 — нельзя представить */
static int encode(conv *c, uint32_t cp, uint8_t *o, size_t n)
{
    switch (c->to) {
    case E_UTF8:
        if (cp < 0x80) { if (n < 1) return 0; o[0] = (uint8_t)cp; return 1; }
        if (cp < 0x800) { if (n < 2) return 0; o[0] = (uint8_t)(0xC0 | cp >> 6); o[1] = (uint8_t)(0x80 | (cp & 0x3F)); return 2; }
        if (cp < 0x10000) { if (n < 3) return 0; o[0] = (uint8_t)(0xE0 | cp >> 12); o[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (uint8_t)(0x80 | (cp & 0x3F)); return 3; }
        if (n < 4) return 0;
        o[0] = (uint8_t)(0xF0 | cp >> 18); o[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
        o[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (uint8_t)(0x80 | (cp & 0x3F));
        return 4;
    case E_UTF16LE: case E_UTF16BE: case E_UTF16: {
        int be = c->to != E_UTF16LE;
        uint16_t u[2]; int k;
        if (cp >= 0x10000) { u[0] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10)); u[1] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF)); k = 2; }
        else { u[0] = (uint16_t)cp; k = 1; }
        if (n < (size_t)k * 2) return 0;
        for (int i = 0; i < k; i++) {
            o[i * 2] = be ? (uint8_t)(u[i] >> 8) : (uint8_t)u[i];
            o[i * 2 + 1] = be ? (uint8_t)u[i] : (uint8_t)(u[i] >> 8);
        }
        return k * 2;
    }
    case E_UTF32LE: case E_UTF32BE: case E_UTF32: {
        if (n < 4) return 0;
        if (c->to == E_UTF32LE) { o[0] = (uint8_t)cp; o[1] = (uint8_t)(cp >> 8); o[2] = (uint8_t)(cp >> 16); o[3] = (uint8_t)(cp >> 24); }
        else { o[3] = (uint8_t)cp; o[2] = (uint8_t)(cp >> 8); o[1] = (uint8_t)(cp >> 16); o[0] = (uint8_t)(cp >> 24); }
        return 4;
    }
    case E_ASCII:
        if (cp >= 0x80) return -1;
        if (n < 1) return 0;
        o[0] = (uint8_t)cp;
        return 1;
    default: {
        if (cp > 0xFFFF) return -1;
        WCHAR w = (WCHAR)cp;
        char b[4];
        BOOL used = FALSE;
        int r = WideCharToMultiByte(c->to_cp, WC_NO_BEST_FIT_CHARS, &w, 1, b, sizeof b, NULL, &used);
        if (r != 1 || used) return -1;
        if (n < 1) return 0;
        o[0] = (uint8_t)b[0];
        return 1;
    }
    }
}

SYSV static size_t m_iconv(void *cd, char **in, size_t *inleft, char **out, size_t *outleft)
{
    conv *c = cd;
    if (cd == (void *)-1 || !cd) { SET_ERRNO(9); return (size_t)-1; }
    if (!in || !*in) {                          /* сброс состояния */
        c->from_bom_done = c->to_bom_done = 0;
        return 0;
    }
    size_t irrev = 0;
    const uint8_t *s = (const uint8_t *)*in;
    uint8_t *o = out ? (uint8_t *)*out : NULL;
    size_t sl = *inleft, ol = outleft ? *outleft : 0;
    /* BOM у UTF-16/32 без порядка байт */
    if (!c->from_bom_done && (c->from == E_UTF16 || c->from == E_UTF32)) {
        c->from_be = 1;
        if (c->from == E_UTF16 && sl >= 2) {
            if (s[0] == 0xFF && s[1] == 0xFE) { c->from_be = 0; s += 2; sl -= 2; }
            else if (s[0] == 0xFE && s[1] == 0xFF) { s += 2; sl -= 2; }
        } else if (c->from == E_UTF32 && sl >= 4) {
            if (s[0] == 0xFF && s[1] == 0xFE && !s[2] && !s[3]) { c->from_be = 0; s += 4; sl -= 4; }
            else if (!s[0] && !s[1] && s[2] == 0xFE && s[3] == 0xFF) { s += 4; sl -= 4; }
        }
        c->from_bom_done = 1;
    }
    if (!c->to_bom_done && (c->to == E_UTF16 || c->to == E_UTF32)) {
        int k = c->to == E_UTF16 ? 2 : 4;
        if (ol < (size_t)k) { SET_ERRNO(M_E2BIG); goto fail; }
        if (k == 2) { o[0] = 0xFE; o[1] = 0xFF; } else { o[0] = 0; o[1] = 0; o[2] = 0xFE; o[3] = 0xFF; }
        o += k; ol -= k;
        c->to_bom_done = 1;
    }
    while (sl > 0) {
        uint32_t cp;
        int r = decode(c, s, sl, &cp);
        if (r == 0) { SET_ERRNO(M_EINVAL); goto fail; }
        if (r < 0) {
            if (c->ignore) { s++; sl--; irrev++; continue; }
            SET_ERRNO(M_EILSEQ); goto fail;
        }
        int w = encode(c, cp, o, ol);
        if (w < 0) {
            if (c->translit || c->ignore) {
                if (c->translit) {
                    w = encode(c, '?', o, ol);
                    if (w == 0) { SET_ERRNO(M_E2BIG); goto fail; }
                    o += w; ol -= (size_t)w;
                }
                s += r; sl -= (size_t)r; irrev++;
                continue;
            }
            SET_ERRNO(M_EILSEQ); goto fail;
        }
        if (w == 0) { SET_ERRNO(M_E2BIG); goto fail; }
        o += w; ol -= (size_t)w;
        s += r; sl -= (size_t)r;
    }
    *in = (char *)s; *inleft = sl;
    if (out) { *out = (char *)o; *outleft = ol; }
    return irrev;
fail:
    *in = (char *)s; *inleft = sl;
    if (out) { *out = (char *)o; *outleft = ol; }
    return (size_t)-1;
}

/* ------------------------------------------------------------------ */
/* CoreFoundation: только то, что спрашивает libintl                   */
/* ------------------------------------------------------------------ */

SYSV static void *m_CF_null(void) { return NULL; }
SYSV static long  m_CF_zero(void) { return 0; }
SYSV static void  m_CFRelease(const void *o) { }
SYSV static const void *m_CFRetain(const void *o) { return o; }
SYSV static unsigned long m_CFStringGetTypeID(void) { return 7; }
SYSV static unsigned long m_CFArrayGetTypeID(void) { return 19; }
static void *kCF_dummy_value;
static uint64_t CF_constant_string_class[16];

/* SystemConfiguration: curl при старте спрашивает настройки прокси — их нет */
SYSV static void *m_SCDynamicStoreCopyProxies(void *store) { return NULL; }

/* memset_s, strerror_r, xattr */
SYSV static int m_memset_s(void *d, size_t dmax, int c, size_t n)
{
    if (!d) return 22;
    memset(d, c, n < dmax ? n : dmax);
    return n > dmax ? 84 : 0;    /* EOVERFLOW */
}
SYSV static int m_strerror_r(int e, char *buf, size_t n)
{
    const char *s = mac_strerror(e);
    if (!n) return 34;
    snprintf(buf, n, "%s", s);
    return strlen(s) >= n ? 34 : 0;
}
SYSV static int m_xattr_unsupported(void) { SET_ERRNO(45); return -1; }   /* ENOTSUP */

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry iconv_shims[] = {
    F(_SCDynamicStoreCopyProxies, m_SCDynamicStoreCopyProxies),
    F(_memset_s, m_memset_s), F(_strerror_r, m_strerror_r),
    F(_fsetxattr, m_xattr_unsupported), F(_setxattr, m_xattr_unsupported),
    F(_getxattr, m_xattr_unsupported), F(_fgetxattr, m_xattr_unsupported),
    F(_removexattr, m_xattr_unsupported), F(_listxattr, m_xattr_unsupported),
    F(_iconv_open, m_iconv_open), F(_iconv, m_iconv), F(_iconv_close, m_iconv_close),
    F(_libiconv_open, m_iconv_open), F(_libiconv, m_iconv), F(_libiconv_close, m_iconv_close),
    F(_CFArrayGetCount, m_CF_zero), F(_CFArrayGetValueAtIndex, m_CF_null),
    F(_CFGetTypeID, m_CF_zero), F(_CFStringGetTypeID, m_CFStringGetTypeID),
    F(_CFArrayGetTypeID, m_CFArrayGetTypeID),
    F(_CFLocaleCopyPreferredLanguages, m_CF_null), F(_CFLocaleCopyCurrent, m_CF_null),
    F(_CFLocaleGetIdentifier, m_CF_null),
    F(_CFPreferencesCopyAppValue, m_CF_null), F(_CFRelease, m_CFRelease), F(_CFRetain, m_CFRetain),
    F(_CFStringGetCString, m_CF_zero), F(_CFStringCreateWithCString, m_CF_null),
    F(_kCFPreferencesCurrentApplication, &kCF_dummy_value), F(_kCFAllocatorDefault, &kCF_dummy_value),
    F(___CFConstantStringClassReference, CF_constant_string_class),
    { NULL, NULL }
};
