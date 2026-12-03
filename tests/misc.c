#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static long sum_big(int n)
{
    /* кадр > 4 КБ: clang вставит ___chkstk_darwin; плюс stack protector */
    volatile char buf[64 * 1024];
    for (int i = 0; i < (int)sizeof buf; i++) buf[i] = (char)(i * n);
    long s = 0;
    for (int i = 0; i < (int)sizeof buf; i += 512) s += buf[i];
    return s;
}

int main(void)
{
    printf("sizeof(long)=%zu sizeof(void*)=%zu\n", sizeof(long), sizeof(void *));
    long big = strtol("9000000000", NULL, 10);
    printf("strtol: %ld\n", big);
    printf("strtoul hex: %lu\n", strtoul("ffffffffff", NULL, 16));
    printf("atol: %ld, atoi: %d, strtod: %.3f\n", atol("-123456789012"), atoi("77"), strtod("2.5e3", NULL));

    int d; long l; double f; char w[16];
    int n = sscanf("17 123456789012 3.25 слово", "%d %ld %lf %15s", &d, &l, &f, w);
    printf("sscanf: n=%d d=%d l=%ld f=%.2f w=%s\n", n, d, l, f, w);

    volatile double x = 2.0;
    printf("sqrt=%.6f pow=%.1f sin=%.6f cos=%.6f floor=%.1f\n",
           sqrt(x), pow(x, 10), sin(x), cos(x), floor(-x / 3));

    char *s = strdup("hello");
    char dst[8];
    strncpy(dst, s, sizeof dst);
    printf("strdup/strncpy: %s %zu %s\n", dst, strlen(s), strstr("haystack", "st"));
    free(s);

    char *p = malloc(1 << 20);
    memset(p, 'x', 1 << 20);
    p = realloc(p, 2 << 20);
    printf("realloc: %c%c\n", p[0], p[(1 << 20) - 1]);
    free(p);

    printf("большой кадр: %ld\n", sum_big(3));
    return 0;
}
