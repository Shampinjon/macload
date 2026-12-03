/* То, что понадобилось настоящему jq: математика, ctype, время, stat, пути */
#define _GNU_SOURCE   /* для glibc (эталон): иначе strptime/memmem не объявлены */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <time.h>
#include <locale.h>
#include <libgen.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

int main(void)
{
    printf("setlocale: %s\n", setlocale(LC_ALL, "") ? "ok" : "NULL");

    volatile double x = 0.5, y = 3.0;
    printf("тригонометрия: %.10g %.10g %.10g %.10g %.10g %.10g\n", acos(x), asin(x), atan(x), sinh(x), cosh(x), tanh(x));
    printf("обратные гиперб.: %.10g %.10g %.10g\n", acosh(y), asinh(x), atanh(x));
    printf("корни и логарифмы: %.10g %.10g %.10g %.10g %.10g %.10g %.10g\n",
           cbrt(27.0 + x - 0.5), hypot(y, 4.0), log2(1024.0 * x * 2), log1p(x), expm1(x), exp2(y), logb(1000.0));
    printf("гамма: %.10g %.10g\n", tgamma(y + 2), lgamma(y + 7));
    int sg;
    double lg = lgamma_r(-0.5 * y / 3.0, &sg);
    printf("lgamma_r(-0.5): %.10g знак %d\n", lg, sg);
    printf("erf: %.10g %.10g\n", erf(x), erfc(x));
    printf("бессель: %.10g %.10g %.10g %.10g %.10g %.10g\n", j0(y), j1(y), jn(2, y), y0(y), y1(y), yn(2, y));
    int e;
    double ip, fr = frexp(48.0 * x, &e), mf = modf(-y - 0.25, &ip);
    printf("frexp/modf/ldexp: %.10g*2^%d %.10g %.10g %.10g\n", fr, e, ip, mf, ldexp(x, 10));
    printf("разное: %.10g %.10g %.10g %.10g %.10g\n", fdim(y, 1), fma(x, y, 1), remainder(10.0 * x * 2, y),
           nextafter(1.0, 2.0) - 1.0, scalbln(x, 4));

    const char *chars = "aZ5 \t!~\x7f";
    for (const char *c = chars; *c; c++)
        printf("ctype %3d: alpha=%d digit=%d space=%d punct=%d print=%d upper=%d lower=%d xdigit=%d -> %c%c\n",
               *c, !!isalpha(*c), !!isdigit(*c), !!isspace(*c), !!ispunct(*c), !!isprint(*c),
               !!isupper(*c), !!islower(*c), !!isxdigit(*c),
               isprint(toupper(*c)) ? toupper(*c) : '?', isprint(tolower(*c)) ? tolower(*c) : '?');

    time_t stamps[] = { 0, 951782400, 1700000000, -86400 * 365, 4102444800LL };
    for (int i = 0; i < 5; i++) {
        struct tm tm;
        gmtime_r(&stamps[i], &tm);
        char buf[256];
        strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S | %a %A %b %B | %j %u %w | %U %W %V %G %g | %e %k %l %p %I | %C %y %D %F %T %R %z", &tm);
        printf("gmtime %lld: %s | yday=%d wday=%d -> timegm %lld\n", (long long)stamps[i], buf, tm.tm_yday, tm.tm_wday, (long long)timegm(&tm));
    }
    struct tm big = { 0 };
    big.tm_year = 2024 - 1900; big.tm_mon = 13; big.tm_mday = 35; big.tm_hour = 25;   /* нормализация */
    long long t = timegm(&big);
    char nb[64];
    strftime(nb, sizeof nb, "%F %T", &big);
    printf("нормализация timegm: %lld -> %s\n", t, nb);

    struct tm p = { 0 };
    const char *rest = strptime("2015-03-05T23:51:47Z tail", "%Y-%m-%dT%H:%M:%SZ", &p);
    printf("strptime: %04d-%02d-%02d %02d:%02d:%02d wday=%d yday=%d rest='%s' -> %lld\n",
           p.tm_year + 1900, p.tm_mon + 1, p.tm_mday, p.tm_hour, p.tm_min, p.tm_sec, p.tm_wday, p.tm_yday,
           rest ? rest : "(NULL)", (long long)timegm(&p));
    struct tm q = { 0 };
    rest = strptime("Mon, 07 Jul 2025 08:05 PM", "%a, %d %b %Y %I:%M %p", &q);
    printf("strptime 2: %04d-%02d-%02d %02d:%02d wday=%d rest='%s'\n", q.tm_year + 1900, q.tm_mon + 1, q.tm_mday,
           q.tm_hour, q.tm_min, q.tm_wday, rest ? rest : "(NULL)");
    printf("strptime ошибка: %s\n", strptime("2015-13-01", "%Y-%m-%d", &q) ? "разобрал?!" : "NULL");

    FILE *f = fopen("macload_stat.txt", "w");
    fputs("двенадцать байт?", f);
    fclose(f);
    struct stat st;
    int r = stat("macload_stat.txt", &st);
    printf("stat: r=%d reg=%d dir=%d size=%lld свежий=%d\n", r, S_ISREG(st.st_mode), S_ISDIR(st.st_mode),
           (long long)st.st_size, (long long)(time(NULL) - st.st_mtime) < 60);
    int fd = open("macload_stat.txt", O_RDONLY);
    struct stat fst;
    r = fstat(fd, &fst);
    printf("fstat: r=%d size=%lld тот же inode=%d\n", r, (long long)fst.st_size, fst.st_ino == st.st_ino);
    close(fd);
    printf("stat каталога: %d, несуществующего: %d\n", stat(".", &st) == 0 && S_ISDIR(st.st_mode), stat("нет-такого", &st));
    char *rp = realpath("macload_stat.txt", NULL);
    printf("realpath: %s, оканчивается на имя: %d, абсолютный: %d\n", rp ? "ok" : "NULL",
           rp && strstr(rp, "macload_stat.txt") != NULL, rp && (rp[0] == '/' || rp[1] == ':'));
    free(rp);
    unlink("macload_stat.txt");

    /* У Apple dirname/basename возвращают общий статический буфер, а glibc правит
     * строку на месте — поэтому печатаем каждый результат сразу после вызова. */
    const char *dn[] = { "/usr/local/bin/", "файл.txt", "/", "a/b" };
    for (int i = 0; i < 4; i++) { char b[64]; strcpy(b, dn[i]); printf("dirname('%s') = '%s'\n", dn[i], dirname(b)); }
    for (int i = 0; i < 2; i++) { char b[64]; strcpy(b, dn[i]); printf("basename('%s') = '%s'\n", dn[i], basename(b)); }
    printf("pathconf: NAME_MAX=%ld, PATH_MAX > 0: %d\n", pathconf(".", _PC_NAME_MAX), pathconf(".", _PC_PATH_MAX) > 0);

    const char hay[] = "abc\0def\0ghi";
    const char *m = memmem(hay, sizeof hay, "f\0g", 3);
    printf("memmem: смещение %ld, пустая игла -> %d, нет -> %d\n", m ? (long)(m - hay) : -1L,
           memmem(hay, sizeof hay, "", 0) == hay, memmem(hay, sizeof hay, "xyz", 3) == NULL);
    srand(42);
    int ok = 1;
    for (int i = 0; i < 1000; i++) { int v = rand(); if (v < 0 || v > RAND_MAX) ok = 0; }
    printf("rand в [0, RAND_MAX]: %d\n", ok);
    unsigned char rb[64] = { 0 };
    arc4random_buf(rb, sizeof rb);
    int nz = 0, inr = 1, seen[6] = { 0 };
    for (int i = 0; i < 64; i++) nz += rb[i] != 0;
    for (int i = 0; i < 600; i++) { unsigned v = arc4random_uniform(6); if (v >= 6) inr = 0; else seen[v] = 1; }
    unsigned a1 = arc4random(), a2 = arc4random();
    printf("arc4random: буфер заполнен: %d, uniform в [0,6) и все значения встречаются: %d, два числа различны: %d\n",
           nz > 32, inr && seen[0] && seen[1] && seen[2] && seen[3] && seen[4] && seen[5], a1 != a2);
    return 0;
}
