/*
 * libc_extra.c — остальная часть libSystem, нужная настоящим программам
 * (первая цель — jq): математика, ctype в стиле Darwin, время, stat,
 * пути, локаль, assert.
 */
#define __USE_MINGW_ANSI_STDIO 1
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <math.h>
#include <time.h>
#include <bcrypt.h>
#include "loader.h"

int  *libsys_errno_ptr(void);
void  libsys_set_errno_from_win32(DWORD err);
#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))

/* ------------------------------------------------------------------ */
/* Математика. Параметры long на macOS 64-битные — отсюда long long.   */
/* ------------------------------------------------------------------ */

#define M1(name) SYSV static double m_##name(double x) { return name(x); }
#define M2(name) SYSV static double m_##name(double x, double y) { return name(x, y); }
M1(acos) M1(asin) M1(atan) M1(acosh) M1(asinh) M1(atanh) M1(sinh) M1(cosh) M1(tanh)
M1(cbrt) M1(erf) M1(erfc) M1(exp2) M1(expm1) M1(log1p) M1(log2) M1(logb)
M1(tgamma) M1(lgamma) M1(trunc) M1(rint) M1(nearbyint)
M2(hypot) M2(fdim) M2(nextafter) M2(remainder) M2(fmin) M2(fmax) M2(copysign)
#undef M1
#undef M2

/* устаревшие BSD-функции: значащая часть в [1,2) и старое имя remainder */
SYSV static double m_significand(double x) { return (x == 0 || !isfinite(x)) ? x : scalbn(x, -ilogb(x)); }
SYSV static double m_drem(double x, double y) { return remainder(x, y); }

SYSV static double m_fma(double x, double y, double z) { return fma(x, y, z); }
SYSV static double m_frexp(double x, int *e) { return frexp(x, e); }
SYSV static double m_modf(double x, double *ip) { return modf(x, ip); }
SYSV static double m_ldexp(double x, int e) { return ldexp(x, e); }
SYSV static double m_scalbn(double x, int e) { return scalbn(x, e); }
SYSV static double m_scalbln(double x, long long e) { return scalbn(x, e > 100000 ? 100000 : e < -100000 ? -100000 : (int)e); }
SYSV static double m_scalb(double x, double e) { return scalbn(x, (int)fmax(fmin(e, 100000), -100000)); }
SYSV static double m_nexttoward(double x, long double y) { return nexttoward(x, y); }
SYSV static double m___exp10(double x) { return pow(10.0, x); }
SYSV static double m_j0(double x) { return _j0(x); }
SYSV static double m_j1(double x) { return _j1(x); }
SYSV static double m_jn(int n, double x) { return _jn(n, x); }
SYSV static double m_y0(double x) { return _y0(x); }
SYSV static double m_y1(double x) { return _y1(x); }
SYSV static double m_yn(int n, double x) { return _yn(n, x); }
SYSV static long long m_lround(double x) { return llround(x); }
SYSV static long long m_lrint(double x) { return llrint(x); }

SYSV static double m_lgamma_r(double x, int *sign)
{
    /* знак Γ(x): при x > 0 и в полюсах (целые ≤ 0) — плюс; иначе Γ отрицательна
     * на интервалах (-1,0), (-3,-2)…, то есть когда floor(x) нечётен */
    if (sign) *sign = (x > 0 || x == floor(x) || fmod(floor(x), 2.0) == 0) ? 1 : -1;
    return lgamma(x);
}

SYSV static int m_isinf(double x) { return isinf(x) ? (x > 0 ? 1 : -1) : 0; }
SYSV static int m_isnan(double x) { return isnan(x); }

/* rand: на macOS RAND_MAX = 0x7fffffff, у Windows — 0x7fff */
static unsigned long long rand_state = 1;
SYSV static void m_srand(unsigned s) { rand_state = s; }
SYSV static int m_rand(void)
{
    rand_state = rand_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (int)((rand_state >> 33) & 0x7fffffff);
}
SYSV static long long m_random(void) { return m_rand(); }

/* arc4random: криптостойкие случайные числа BSD — из системного генератора Windows */
SYSV static void m_arc4random_buf(void *buf, size_t n)
{
    uint8_t *p = buf;
    while (n) {
        ULONG chunk = n > 0x10000000 ? 0x10000000 : (ULONG)n;
        if (BCryptGenRandom(NULL, p, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            fprintf(stderr, "macload: системный генератор случайных чисел недоступен\n");
            exit_signal(6);
        }
        p += chunk;
        n -= chunk;
    }
}
SYSV static uint32_t m_arc4random(void) { uint32_t v; m_arc4random_buf(&v, sizeof v); return v; }
SYSV static uint32_t m_arc4random_uniform(uint32_t bound)
{
    /* без перекоса по модулю: отбрасываем значения ниже 2^32 mod bound */
    if (bound < 2) return 0;
    uint32_t min = (uint32_t)(-bound) % bound, r;
    do r = m_arc4random(); while (r < min);
    return r % bound;
}
SYSV static int m_getentropy(void *buf, size_t n)
{
    if (n > 256) { SET_ERRNO(5); return -1; }   /* EIO, как на macOS */
    m_arc4random_buf(buf, n);
    return 0;
}
SYSV static void m_srandom(unsigned s) { m_srand(s); }

/* ------------------------------------------------------------------ */
/* ctype в стиле Darwin                                                */
/* ------------------------------------------------------------------ */
/*
 * В заголовках Apple isalpha(c) и т.п. — inline-функции: для c < 128 они
 * читают _DefaultRuneLocale.__runetype[c], иначе зовут __maskrune(c, mask).
 * Значит, программе нужна сама таблица — как данные, с раскладкой Apple.
 */
#define CT_A  0x00000100u   /* alpha  */
#define CT_C  0x00000200u   /* cntrl  */
#define CT_D  0x00000400u   /* digit  */
#define CT_G  0x00000800u   /* graph  */
#define CT_L  0x00001000u   /* lower  */
#define CT_P  0x00002000u   /* punct  */
#define CT_S  0x00004000u   /* space  */
#define CT_U  0x00008000u   /* upper  */
#define CT_X  0x00010000u   /* xdigit */
#define CT_B  0x00020000u   /* blank  */
#define CT_R  0x00040000u   /* print  */
#define CT_SW1 0x40000000u  /* ширина символа 1 */

typedef struct { int32_t min, max, map; uint32_t *types; } rune_entry;
typedef struct { int32_t nranges; rune_entry *ranges; } rune_range;
typedef struct {
    char     magic[8];
    char     encoding[32];
    void    *sgetrune, *sputrune;
    int32_t  invalid_rune;
    uint32_t runetype[256];
    int32_t  maplower[256];
    int32_t  mapupper[256];
    rune_range runetype_ext, maplower_ext, mapupper_ext;
    void    *variable;
    int32_t  variable_len;
    int32_t  ncharclasses;
    void    *charclasses;
} mac_rune_locale;

_Static_assert(__builtin_offsetof(mac_rune_locale, runetype) == 60, "раскладка _RuneLocale");
_Static_assert(__builtin_offsetof(mac_rune_locale, mapupper) == 2108, "раскладка _RuneLocale");

mac_rune_locale mac_default_rune_locale;

static void ctype_init(void)
{
    mac_rune_locale *r = &mac_default_rune_locale;
    memcpy(r->magic, "RuneMagA", 8);
    strcpy(r->encoding, "NONE");
    r->invalid_rune = 0xFFFD;
    for (int c = 0; c < 256; c++) {
        uint32_t t = 0;
        if (c < 128) {
            int up = c >= 'A' && c <= 'Z', lo = c >= 'a' && c <= 'z', dg = c >= '0' && c <= '9';
            if (up || lo) t |= CT_A;
            if (up) t |= CT_U;
            if (lo) t |= CT_L;
            if (dg) t |= CT_D | (uint32_t)(c - '0');
            if (dg || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
                t |= CT_X | (dg ? 0 : (uint32_t)((c | 0x20) - 'a' + 10));
            if (c < 32 || c == 127) t |= CT_C;
            if (c == ' ' || (c >= '\t' && c <= '\r')) t |= CT_S;
            if (c == ' ' || c == '\t') t |= CT_B;
            if (c >= 32 && c < 127) t |= CT_R | CT_SW1;
            if (c > 32 && c < 127) t |= CT_G;
            if (c > 32 && c < 127 && !up && !lo && !dg) t |= CT_P;
        }
        r->runetype[c] = t;
        r->maplower[c] = (c >= 'A' && c <= 'Z') ? c + 32 : c;
        r->mapupper[c] = (c >= 'a' && c <= 'z') ? c - 32 : c;
    }
}

/* Классы символа: ASCII — по таблице; остальное (UTF-8 локаль) — по Windows */
int locale_is_utf8(void);
unsigned long mac_maskrune(int c, unsigned long f)
{
    if (c >= 0 && c < 128) return mac_default_rune_locale.runetype[c] & f;
    if (c < 0 || !locale_is_utf8() || (c >= 0xD800 && c < 0xE000) || c > 0x10FFFF) return 0;
    uint32_t t = 0;
    if (c < 0x10000) {
        WCHAR w = (WCHAR)c;
        WORD t1 = 0;
        if (!GetStringTypeW(CT_CTYPE1, &w, 1, &t1)) return 0;
        if (t1 & C1_ALPHA) t |= CT_A;
        if (t1 & C1_UPPER) t |= CT_U;
        if (t1 & C1_LOWER) t |= CT_L;
        if (t1 & C1_DIGIT) t |= CT_D;
        if (t1 & C1_SPACE) t |= CT_S;
        if (t1 & C1_BLANK) t |= CT_B;
        if (t1 & C1_PUNCT) t |= CT_P;
        if (t1 & C1_CNTRL) t |= CT_C;
        if (t1 & (C1_ALPHA | C1_DIGIT | C1_PUNCT)) t |= CT_G;
        if (!(t1 & C1_CNTRL)) t |= CT_R;
    } else t = CT_A | CT_G | CT_R;
    return t & f;
}
SYSV static unsigned long m___maskrune(int c, unsigned long f) { return mac_maskrune(c, f); }
SYSV static int m___tolower(int c) { return (c >= 0 && c < 256) ? mac_default_rune_locale.maplower[c] : c; }
SYSV static int m___toupper(int c) { return (c >= 0 && c < 256) ? mac_default_rune_locale.mapupper[c] : c; }
SYSV static int m_tolower(int c) { return m___tolower(c); }
SYSV static int m_toupper(int c) { return m___toupper(c); }
#define CT_FN(name, mask) SYSV static int m_##name(int c) { return m___maskrune(c, mask) != 0; }
CT_FN(isalpha, CT_A) CT_FN(isdigit, CT_D) CT_FN(isalnum, CT_A | CT_D) CT_FN(isspace, CT_S)
CT_FN(isupper, CT_U) CT_FN(islower, CT_L) CT_FN(isxdigit, CT_X) CT_FN(ispunct, CT_P)
CT_FN(isprint, CT_R) CT_FN(isgraph, CT_G) CT_FN(iscntrl, CT_C) CT_FN(isblank, CT_B)
#undef CT_FN

/* ------------------------------------------------------------------ */
/* Локаль: поддерживаем только «C» — и честно его возвращаем          */
/* ------------------------------------------------------------------ */


/* ------------------------------------------------------------------ */
/* assert, raise, мелочи                                               */
/* ------------------------------------------------------------------ */

SYSV static void m___assert_rtn(const char *func, const char *file, int line, const char *expr)
{
    fflush(stdout);
    if (func)
        fprintf(stderr, "Assertion failed: (%s), function %s, file %s, line %d.\n", expr, func, file, line);
    else
        fprintf(stderr, "Assertion failed: (%s), file %s, line %d.\n", expr, file, line);
    fprintf(stderr, "Abort trap: 6\n");
    exit_signal(6);
}


SYSV static void *m_memmem(const void *h, size_t hl, const void *n, size_t nl)
{
    if (!nl) return (void *)h;
    if (nl > hl) return NULL;
    const char *p = h, *end = p + hl - nl;
    for (; p <= end; p++) if (*p == *(const char *)n && !memcmp(p, n, nl)) return (void *)p;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Время: struct tm у Apple длиннее — tm_gmtoff и tm_zone             */
/* ------------------------------------------------------------------ */

typedef struct {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long long tm_gmtoff;      /* long на macOS — 64 бита */
    char *tm_zone;
} mac_tm;

static char tz_utc[] = "UTC";

static void tm_to_mac(const struct tm *w, mac_tm *m)
{
    m->tm_sec = w->tm_sec; m->tm_min = w->tm_min; m->tm_hour = w->tm_hour;
    m->tm_mday = w->tm_mday; m->tm_mon = w->tm_mon; m->tm_year = w->tm_year;
    m->tm_wday = w->tm_wday; m->tm_yday = w->tm_yday; m->tm_isdst = w->tm_isdst;
}

static void tm_from_mac(const mac_tm *m, struct tm *w)
{
    w->tm_sec = m->tm_sec; w->tm_min = m->tm_min; w->tm_hour = m->tm_hour;
    w->tm_mday = m->tm_mday; w->tm_mon = m->tm_mon; w->tm_year = m->tm_year;
    w->tm_wday = m->tm_wday; w->tm_yday = m->tm_yday; w->tm_isdst = m->tm_isdst;
}

/* Свой календарь: _gmtime64 у msvcrt не умеет даты до 1970 и после 3000 */
static long long days_from_civil(long long y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int is_leap(long long y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static void civil_from_days(long long z, long long *y, int *m, int *d)
{
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2);
}

static void gm_fill(long long t, mac_tm *m)
{
    long long days = t / 86400, secs = t % 86400;
    if (secs < 0) { secs += 86400; days--; }
    long long y; int mo, d;
    civil_from_days(days, &y, &mo, &d);
    m->tm_year = (int)(y - 1900); m->tm_mon = mo - 1; m->tm_mday = d;
    m->tm_hour = (int)(secs / 3600); m->tm_min = (int)(secs / 60 % 60); m->tm_sec = (int)(secs % 60);
    m->tm_wday = (int)(((days % 7) + 11) % 7);      /* 1970-01-01 — четверг */
    m->tm_yday = (int)(days - days_from_civil(y, 1, 1));
    m->tm_isdst = 0;
    m->tm_gmtoff = 0;
    m->tm_zone = tz_utc;
}

static long long gm_seconds(mac_tm *m)
{
    /* нормализация как у timegm: поля могут быть вне диапазонов */
    long long y = 1900LL + m->tm_year, mon = m->tm_mon;
    y += mon / 12; mon %= 12; if (mon < 0) { mon += 12; y--; }
    long long days = days_from_civil(y, (int)mon + 1, 1) + (m->tm_mday - 1);
    return days * 86400 + (long long)m->tm_hour * 3600 + (long long)m->tm_min * 60 + m->tm_sec;
}

SYSV static mac_tm *m_gmtime_r(const long long *t, mac_tm *out) { gm_fill(*t, out); return out; }
_Static_assert(sizeof(mac_tm) <= 64, "mac_tm");
#define tm_buf (*(mac_tm *)ts_get()->tm_buf)
SYSV static mac_tm *m_gmtime(const long long *t) { return m_gmtime_r(t, &tm_buf); }

SYSV static long long m_timegm(mac_tm *m)
{
    long long t = gm_seconds(m);
    gm_fill(t, m);
    return t;
}

#define tz_name (ts_get()->tz_name)

SYSV static mac_tm *m_localtime_r(const long long *t, mac_tm *out)
{
    struct tm w;
    __time64_t tt = *t;
    if (_localtime64_s(&w, &tt) != 0) { gm_fill(*t, out); return out; }   /* вне диапазона CRT */
    tm_to_mac(&w, out);
    /* смещение и имя пояса — из настроек Windows (Bias в минутах, к западу от UTC) */
    TIME_ZONE_INFORMATION tzi;
    GetTimeZoneInformation(&tzi);
    int idx = w.tm_isdst > 0;
    long bias = tzi.Bias + (idx ? tzi.DaylightBias : tzi.StandardBias);
    out->tm_gmtoff = -(long long)bias * 60;
    if (!tz_name[idx][0]) {
        char *u = w_to_u8(idx ? tzi.DaylightName : tzi.StandardName);
        snprintf(tz_name[idx], sizeof tz_name[idx], "%s", u);
        free(u);
    }
    out->tm_zone = tz_name[idx];
    return out;
}
SYSV static mac_tm *m_localtime(const long long *t) { return m_localtime_r(t, &tm_buf); }

SYSV static long long m_mktime(mac_tm *m)
{
    struct tm w;
    tm_from_mac(m, &w);
    __time64_t r = _mktime64(&w);
    if (r == -1) return -1;
    m_localtime_r((long long *)&r, m);
    return r;
}

static const char *wday_name[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *mon_name[] = { "January", "February", "March", "April", "May", "June", "July",
                                  "August", "September", "October", "November", "December" };

/* ISO 8601: неделя и год недели */
static int iso_week(const mac_tm *t, long long *iso_year)
{
    long long y = 1900LL + t->tm_year;
    int wday = (t->tm_wday + 6) % 7;                 /* понедельник = 0 */
    int wk = (t->tm_yday - wday + 10) / 7;
    if (wk < 1) {
        y--;
        int prev_yday = t->tm_yday + (is_leap(y) ? 366 : 365);
        wk = (prev_yday - wday + 10) / 7;
    } else if (wk == 53) {
        int days_in = is_leap(y) ? 366 : 365;
        if (t->tm_yday - wday + 3 >= days_in) { wk = 1; y++; }
    }
    *iso_year = y;
    return wk;
}

static size_t do_strftime(char *s, size_t max, const char *fmt, const mac_tm *t)
{
    size_t n = 0;
    char tmp[128];
#define PUT(str) do { const char *_p = (str); while (*_p) { if (n + 1 >= max) return 0; s[n++] = *_p++; } } while (0)
    for (const char *f = fmt; *f; f++) {
        if (*f != '%') { if (n + 1 >= max) return 0; s[n++] = *f; continue; }
        f++;
        while (*f == 'E' || *f == 'O') f++;          /* модификаторы локали — игнорируем */
        long long y = 1900LL + t->tm_year, iy;
        int h12 = t->tm_hour % 12 ? t->tm_hour % 12 : 12;
        switch (*f) {
        case 'a': snprintf(tmp, sizeof tmp, "%.3s", wday_name[(t->tm_wday % 7 + 7) % 7]); PUT(tmp); break;
        case 'A': PUT(wday_name[(t->tm_wday % 7 + 7) % 7]); break;
        case 'b': case 'h': snprintf(tmp, sizeof tmp, "%.3s", mon_name[(t->tm_mon % 12 + 12) % 12]); PUT(tmp); break;
        case 'B': PUT(mon_name[(t->tm_mon % 12 + 12) % 12]); break;
        case 'c': if (!(n += do_strftime(s + n, max - n, "%a %b %e %H:%M:%S %Y", t)) ) return 0; break;
        case 'C': snprintf(tmp, sizeof tmp, "%02lld", y / 100); PUT(tmp); break;
        case 'd': snprintf(tmp, sizeof tmp, "%02d", t->tm_mday); PUT(tmp); break;
        case 'D': if (!(n += do_strftime(s + n, max - n, "%m/%d/%y", t))) return 0; break;
        case 'e': snprintf(tmp, sizeof tmp, "%2d", t->tm_mday); PUT(tmp); break;
        case 'F': if (!(n += do_strftime(s + n, max - n, "%Y-%m-%d", t))) return 0; break;
        case 'G': iso_week(t, &iy); snprintf(tmp, sizeof tmp, "%lld", iy); PUT(tmp); break;
        case 'g': iso_week(t, &iy); snprintf(tmp, sizeof tmp, "%02lld", ((iy % 100) + 100) % 100); PUT(tmp); break;
        case 'H': snprintf(tmp, sizeof tmp, "%02d", t->tm_hour); PUT(tmp); break;
        case 'I': snprintf(tmp, sizeof tmp, "%02d", h12); PUT(tmp); break;
        case 'j': snprintf(tmp, sizeof tmp, "%03d", t->tm_yday + 1); PUT(tmp); break;
        case 'k': snprintf(tmp, sizeof tmp, "%2d", t->tm_hour); PUT(tmp); break;
        case 'l': snprintf(tmp, sizeof tmp, "%2d", h12); PUT(tmp); break;
        case 'm': snprintf(tmp, sizeof tmp, "%02d", t->tm_mon + 1); PUT(tmp); break;
        case 'M': snprintf(tmp, sizeof tmp, "%02d", t->tm_min); PUT(tmp); break;
        case 'n': PUT("\n"); break;
        case 'p': PUT(t->tm_hour < 12 ? "AM" : "PM"); break;
        case 'r': if (!(n += do_strftime(s + n, max - n, "%I:%M:%S %p", t))) return 0; break;
        case 'R': if (!(n += do_strftime(s + n, max - n, "%H:%M", t))) return 0; break;
        case 's': { mac_tm c = *t; snprintf(tmp, sizeof tmp, "%lld", gm_seconds(&c) - c.tm_gmtoff); PUT(tmp); break; }
        case 'S': snprintf(tmp, sizeof tmp, "%02d", t->tm_sec); PUT(tmp); break;
        case 't': PUT("\t"); break;
        case 'T': if (!(n += do_strftime(s + n, max - n, "%H:%M:%S", t))) return 0; break;
        case 'u': snprintf(tmp, sizeof tmp, "%d", t->tm_wday ? t->tm_wday : 7); PUT(tmp); break;
        case 'U': snprintf(tmp, sizeof tmp, "%02d", (t->tm_yday + 7 - t->tm_wday) / 7); PUT(tmp); break;
        case 'V': snprintf(tmp, sizeof tmp, "%02d", iso_week(t, &iy)); PUT(tmp); break;
        case 'w': snprintf(tmp, sizeof tmp, "%d", t->tm_wday); PUT(tmp); break;
        case 'W': snprintf(tmp, sizeof tmp, "%02d", (t->tm_yday + 7 - (t->tm_wday + 6) % 7) / 7); PUT(tmp); break;
        case 'x': if (!(n += do_strftime(s + n, max - n, "%m/%d/%y", t))) return 0; break;
        case 'X': if (!(n += do_strftime(s + n, max - n, "%H:%M:%S", t))) return 0; break;
        case 'y': snprintf(tmp, sizeof tmp, "%02lld", ((y % 100) + 100) % 100); PUT(tmp); break;
        case 'Y': snprintf(tmp, sizeof tmp, "%lld", y); PUT(tmp); break;
        case 'z': {
            long long off = t->tm_gmtoff;
            char sign = off < 0 ? '-' : '+';
            if (off < 0) off = -off;
            snprintf(tmp, sizeof tmp, "%c%02lld%02lld", sign, off / 3600, off / 60 % 60);
            PUT(tmp);
            break;
        }
        case 'Z': PUT(t->tm_zone ? t->tm_zone : ""); break;
        case '%': PUT("%"); break;
        case 0: f--; break;
        default: tmp[0] = '%'; tmp[1] = *f; tmp[2] = 0; PUT(tmp); break;
        }
    }
#undef PUT
    if (n >= max) return 0;
    s[n] = 0;
    return n;
}

SYSV static size_t m_strftime(char *s, size_t max, const char *fmt, const mac_tm *t)
{
    if (!max) return 0;
    size_t r = do_strftime(s, max, fmt, t);
    if (!r) s[0] = 0;
    return r;
}

static int match_name(const char **p, const char **names, int count, int *out)
{
    for (int i = 0; i < count; i++) {
        size_t full = strlen(names[i]);
        if (!_strnicmp(*p, names[i], full)) { *p += full; *out = i; return 1; }
        if (!_strnicmp(*p, names[i], 3)) { *p += 3; *out = i; return 1; }
    }
    return 0;
}

static int read_num(const char **p, int maxdigits, long long *v)
{
    const char *s = *p;
    int neg = 0;
    if (*s == '-' || *s == '+') { neg = *s == '-'; s++; }
    if (*s < '0' || *s > '9') return 0;
    long long r = 0;
    for (int i = 0; i < maxdigits && *s >= '0' && *s <= '9'; i++) r = r * 10 + (*s++ - '0');
    *v = neg ? -r : r;
    *p = s;
    return 1;
}

SYSV static char *m_strptime(const char *buf, const char *fmt, mac_tm *t)
{
    const char *p = buf;
    long long v;
    int have_date = 0, pm = -1, have_yday = 0;
    for (const char *f = fmt; *f; f++) {
        if (*f == ' ' || (*f >= '\t' && *f <= '\r')) { while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++; continue; }
        if (*f != '%') { if (*p != *f) return NULL; p++; continue; }
        f++;
        while (*f == 'E' || *f == 'O') f++;
        switch (*f) {
        case 'Y': if (!read_num(&p, 4, &v)) return NULL; t->tm_year = (int)(v - 1900); have_date = 1; break;
        case 'y': if (!read_num(&p, 2, &v)) return NULL; t->tm_year = (int)(v < 69 ? v + 100 : v); have_date = 1; break;
        case 'C': if (!read_num(&p, 2, &v)) return NULL; t->tm_year = (int)(v * 100 - 1900 + t->tm_year % 100); break;
        case 'm': if (!read_num(&p, 2, &v) || v < 1 || v > 12) return NULL; t->tm_mon = (int)v - 1; have_date = 1; break;
        case 'd': case 'e':
            while (*p == ' ') p++;
            if (!read_num(&p, 2, &v) || v < 1 || v > 31) return NULL;
            t->tm_mday = (int)v; have_date = 1;
            break;
        case 'H': case 'k':
            while (*p == ' ') p++;
            if (!read_num(&p, 2, &v) || v > 23) return NULL;
            t->tm_hour = (int)v;
            break;
        case 'I': case 'l':
            while (*p == ' ') p++;
            if (!read_num(&p, 2, &v) || v < 1 || v > 12) return NULL;
            t->tm_hour = (int)v % 12;
            break;
        case 'M': if (!read_num(&p, 2, &v) || v > 59) return NULL; t->tm_min = (int)v; break;
        case 'S': if (!read_num(&p, 2, &v) || v > 61) return NULL; t->tm_sec = (int)v; break;
        case 'j': if (!read_num(&p, 3, &v) || v < 1 || v > 366) return NULL; t->tm_yday = (int)v - 1; have_yday = 1; break;
        case 'p': if (!_strnicmp(p, "AM", 2)) pm = 0; else if (!_strnicmp(p, "PM", 2)) pm = 1; else return NULL; p += 2; break;
        case 'b': case 'B': case 'h': { int i; if (!match_name(&p, mon_name, 12, &i)) return NULL; t->tm_mon = i; have_date = 1; break; }
        case 'a': case 'A': { int i; if (!match_name(&p, wday_name, 7, &i)) return NULL; t->tm_wday = i; break; }
        case 'w': if (!read_num(&p, 1, &v) || v > 6) return NULL; t->tm_wday = (int)v; break;
        case 'u': if (!read_num(&p, 1, &v) || v < 1 || v > 7) return NULL; t->tm_wday = (int)v % 7; break;
        case 's': { if (!read_num(&p, 20, &v)) return NULL; m_localtime_r(&v, t); break; }
        case 'z': {
            if (*p == 'Z') { p++; t->tm_gmtoff = 0; break; }
            int sign = *p == '-' ? -1 : *p == '+' ? 1 : 0;
            if (!sign) return NULL;
            p++;
            const char *s = p;
            if (!read_num(&p, 2, &v)) return NULL;
            long long hh = v, mm = 0;
            if (*p == ':') p++;
            if (p - s >= 2 && read_num(&p, 2, &v)) mm = v;
            t->tm_gmtoff = sign * (hh * 3600 + mm * 60);
            break;
        }
        case 'Z': while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) p++; break;
        case 'T': if (!(p = m_strptime(p, "%H:%M:%S", t))) return NULL; break;
        case 'D': if (!(p = m_strptime(p, "%m/%d/%y", t))) return NULL; have_date = 1; break;
        case 'F': if (!(p = m_strptime(p, "%Y-%m-%d", t))) return NULL; have_date = 1; break;
        case 'R': if (!(p = m_strptime(p, "%H:%M", t))) return NULL; break;
        case 'n': case 't': while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++; break;
        case '%': if (*p != '%') return NULL; p++; break;
        default: return NULL;
        }
    }
    if (pm == 1) t->tm_hour += 12;
    if (have_date && !have_yday) {
        /* как BSD/glibc: досчитываем день недели и день года */
        long long y = 1900LL + t->tm_year;
        long long days = days_from_civil(y, t->tm_mon + 1, t->tm_mday);
        t->tm_wday = (int)(((days % 7) + 11) % 7);
        t->tm_yday = (int)(days - days_from_civil(y, 1, 1));
    }
    return (char *)p;
}

/* ------------------------------------------------------------------ */
/* stat: раскладка struct stat (64-битный inode, суффикс $INODE64)    */
/* ------------------------------------------------------------------ */

typedef struct { long long tv_sec, tv_nsec; } mac_timespec;
typedef struct {
    int32_t  st_dev;
    uint16_t st_mode, st_nlink;
    uint64_t st_ino;
    uint32_t st_uid, st_gid;
    int32_t  st_rdev;
    mac_timespec st_atimespec, st_mtimespec, st_ctimespec, st_birthtimespec;
    int64_t  st_size, st_blocks;
    int32_t  st_blksize;
    uint32_t st_flags, st_gen;
    int32_t  st_lspare;
    int64_t  st_qspare[2];
} mac_stat;
_Static_assert(sizeof(mac_stat) == 144, "struct stat у Apple — 144 байта");
_Static_assert(__builtin_offsetof(mac_stat, st_size) == 96, "раскладка struct stat");

#define MS_IFIFO 0010000
#define MS_IFCHR 0020000
#define MS_IFDIR 0040000
#define MS_IFREG 0100000

static mac_timespec ft_to_ts(FILETIME ft)
{
    long long t = ((long long)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000LL;
    mac_timespec ts = { t / 10000000, (t % 10000000) * 100 };
    if (ts.tv_nsec < 0) { ts.tv_nsec += 1000000000; ts.tv_sec--; }
    return ts;
}

/* Бита «исполняемый» в Windows нет: считаем исполняемыми программы Mach-O,
 * скрипты с #! и программы Windows (по первым байтам или расширению). */
static int looks_executable(HANDLE h)
{
    HANDLE r = ReOpenFile(h, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (r == INVALID_HANDLE_VALUE) return 0;
    uint8_t b[4] = { 0 };
    DWORD got = 0;
    ReadFile(r, b, 4, &got, NULL);
    CloseHandle(r);
    if (got >= 2 && ((b[0] == '#' && b[1] == '!') || (b[0] == 'M' && b[1] == 'Z'))) return 1;
    if (got < 4) return 0;
    uint32_t m = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    return m == 0xfeedfacf || m == 0xfeedface || m == 0xbebafeca || m == 0xbfbafeca;
}

int path_looks_executable(const wchar_t *w)
{
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY) return 1;
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int r = looks_executable(h);
    CloseHandle(h);
    return r;
}

static int fill_from_handle(HANDLE h, mac_stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_uid = 501;     /* первый пользователь macOS */
    st->st_gid = 20;      /* группа staff */
    st->st_blksize = 4096;
    DWORD type = GetFileType(h);
    if (type == FILE_TYPE_CHAR) { st->st_mode = MS_IFCHR | 0620; st->st_nlink = 1; return 0; }
    if (type == FILE_TYPE_PIPE) { st->st_mode = MS_IFIFO | 0600; st->st_nlink = 1; return 0; }
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    int dir = (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    int ro = (fi.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    st->st_mode = dir ? (MS_IFDIR | 0755) : (MS_IFREG | (ro ? 0444 : 0644));
    if (!dir && looks_executable(h)) st->st_mode |= 0111;
    st->st_nlink = (uint16_t)fi.nNumberOfLinks;
    st->st_dev = (int32_t)fi.dwVolumeSerialNumber;
    st->st_ino = (uint64_t)fi.nFileIndexHigh << 32 | fi.nFileIndexLow;
    st->st_size = dir ? 0 : (int64_t)((uint64_t)fi.nFileSizeHigh << 32 | fi.nFileSizeLow);
    st->st_blocks = (st->st_size + 511) / 512;
    st->st_atimespec = ft_to_ts(fi.ftLastAccessTime);
    st->st_mtimespec = ft_to_ts(fi.ftLastWriteTime);
    st->st_ctimespec = st->st_mtimespec;
    st->st_birthtimespec = ft_to_ts(fi.ftCreationTime);
    return 0;
}

SYSV static int m_stat(const char *path, mac_stat *st)
{
    wchar_t *w = path_to_win(path);
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    int r = fill_from_handle(h, st);
    CloseHandle(h);
    return r;
}

SYSV static int m_fstat(int fd, mac_stat *st)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) { SET_ERRNO(9); return -1; }   /* EBADF */
    return fill_from_handle(h, st);
}

/* ------------------------------------------------------------------ */
/* Пути                                                                */
/* ------------------------------------------------------------------ */

static int is_sep(char c) { return c == '/' || c == '\\'; }

#define buf (ts_get()->path_buf[0])
SYSV static char *m_dirname(char *path)
{
    if (!path || !*path) return strcpy(buf, ".");
    size_t n = strlen(path);
    while (n > 1 && is_sep(path[n - 1])) n--;          /* хвостовые '/' */
    while (n > 0 && !is_sep(path[n - 1])) n--;         /* последний компонент */
    if (n == 0) return strcpy(buf, ".");
    while (n > 1 && is_sep(path[n - 1])) n--;
    if (n >= sizeof buf) { SET_ERRNO(63); return NULL; }
    memcpy(buf, path, n);
    buf[n] = 0;
    return buf;
}

#undef buf
#define buf (ts_get()->path_buf[1])
SYSV static char *m_basename(char *path)
{
    if (!path || !*path) return strcpy(buf, ".");
    size_t end = strlen(path);
    while (end > 1 && is_sep(path[end - 1])) end--;
    size_t start = end;
    while (start > 0 && !is_sep(path[start - 1])) start--;
    if (end - start >= sizeof buf) { SET_ERRNO(63); return NULL; }
    memcpy(buf, path + start, end - start);
    buf[end - start] = 0;
    return buf;
}
#undef buf

SYSV static long long m_pathconf(const char *path, int name)
{
    (void)path;
    switch (name) {
    case 4: return 255;      /* _PC_NAME_MAX */
    case 5: return 1024;     /* _PC_PATH_MAX */
    case 6: return 512;      /* _PC_PIPE_BUF */
    default: SET_ERRNO(22); return -1;
    }
}

SYSV static void *m_fdopen(int fd, const char *mode)
{
    char m[16];
    size_t l = strlen(mode);
    if (l > 12) l = 12;
    memcpy(m, mode, l); m[l] = 0;
    if (!strchr(m, 'b')) strcat(m, "b");
    FILE *f = _fdopen(fd, m);
    if (!f) { SET_ERRNO(9); return NULL; }
    return mf_wrap(f, mode);
}

/* ------------------------------------------------------------------ */

void libc_extra_init(void) { ctype_init(); }

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry extra_shims[] = {
    /* математика */
    F(_acos, m_acos), F(_asin, m_asin), F(_atan, m_atan), F(_acosh, m_acosh), F(_asinh, m_asinh),
    F(_atanh, m_atanh), F(_sinh, m_sinh), F(_cosh, m_cosh), F(_tanh, m_tanh), F(_cbrt, m_cbrt),
    F(_erf, m_erf), F(_erfc, m_erfc), F(_exp2, m_exp2), F(_expm1, m_expm1), F(_log1p, m_log1p),
    F(_log2, m_log2), F(_logb, m_logb), F(_tgamma, m_tgamma), F(_lgamma, m_lgamma),
    F(_lgamma_r, m_lgamma_r), F(_trunc, m_trunc), F(_rint, m_rint), F(_nearbyint, m_nearbyint),
    F(_significand, m_significand), F(_hypot, m_hypot), F(_fdim, m_fdim), F(_nextafter, m_nextafter),
    F(_nexttoward, m_nexttoward), F(_remainder, m_remainder), F(_drem, m_drem), F(_fmin, m_fmin),
    F(_fmax, m_fmax), F(_copysign, m_copysign), F(_fma, m_fma), F(_frexp, m_frexp), F(_modf, m_modf),
    F(_ldexp, m_ldexp), F(_scalbn, m_scalbn), F(_scalbln, m_scalbln), F(_scalb, m_scalb),
    F(___exp10, m___exp10), F(_j0, m_j0), F(_j1, m_j1), F(_jn, m_jn), F(_y0, m_y0), F(_y1, m_y1),
    F(_yn, m_yn), F(_lround, m_lround), F(_llround, m_lround), F(_lrint, m_lrint), F(_llrint, m_lrint),
    F(___isinfd, m_isinf), F(___isnand, m_isnan),
    F(_rand, m_rand), F(_srand, m_srand), F(_random, m_random), F(_srandom, m_srandom),
    F(_arc4random, m_arc4random), F(_arc4random_buf, m_arc4random_buf),
    F(_arc4random_uniform, m_arc4random_uniform), F(_getentropy, m_getentropy),
    /* ctype */
    F(__DefaultRuneLocale, &mac_default_rune_locale),
    F(___maskrune, m___maskrune), F(___tolower, m___tolower), F(___toupper, m___toupper),
    F(_tolower, m_tolower), F(_toupper, m_toupper),
    F(_isalpha, m_isalpha), F(_isdigit, m_isdigit), F(_isalnum, m_isalnum), F(_isspace, m_isspace),
    F(_isupper, m_isupper), F(_islower, m_islower), F(_isxdigit, m_isxdigit), F(_ispunct, m_ispunct),
    F(_isprint, m_isprint), F(_isgraph, m_isgraph), F(_iscntrl, m_iscntrl), F(_isblank, m_isblank),
    /* локаль, assert, сигналы */
    F(___assert_rtn, m___assert_rtn),
    F(_memmem, m_memmem),
    /* время */
    F(_gmtime_r, m_gmtime_r), F(_gmtime, m_gmtime), F(_localtime_r, m_localtime_r),
    F(_localtime, m_localtime), F(_timegm, m_timegm), F(_mktime, m_mktime),
    F(_strftime, m_strftime), F(_strptime, m_strptime),
    /* файлы и пути */
    F(_stat$INODE64, m_stat), F(_lstat$INODE64, m_stat), F(_fstat$INODE64, m_fstat),
    F(_dirname, m_dirname), F(_basename, m_basename),
    F(_pathconf, m_pathconf), F(_fdopen, m_fdopen),
    { NULL, NULL }
};
