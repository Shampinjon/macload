/* Недавно добавленные функции libSystem: float-математика, strtok_r/strsep/asprintf, div, putenv,
 * 128-битное деление, хеш CommonCrypto (на Linux — известное значение), Mach-время. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#ifdef __APPLE__
char *strtok_r(char *, const char *, char **);
char *strsep(char **, const char *);
int asprintf(char **, const char *, ...);
int putenv(char *);
float powf(float, float), expf(float), logf(float), atan2f(float, float), cbrtf(float);
typedef struct { int quot, rem; } div_t;
typedef struct { long long quot, rem; } lldiv_t;
div_t div(int, int);
lldiv_t lldiv(long long, long long);
unsigned long long mach_absolute_time(void);
int CC_SHA256_Init(void *); int CC_SHA256_Update(void *, const void *, unsigned); int CC_SHA256_Final(unsigned char *, void *);
unsigned char *CC_MD5(const void *, unsigned, unsigned char *);
void CCHmacInit(void *, unsigned, const void *, unsigned long); void CCHmacUpdate(void *, const void *, unsigned long);
void CCHmacFinal(void *, void *);
int CCKeyDerivationPBKDF(unsigned, const char *, unsigned long, const unsigned char *, unsigned long, unsigned, unsigned, unsigned char *, unsigned long);
void warnx(const char *, ...);
#endif

extern char **environ;
int main(void)
{
    printf("%.4f %.4f %.4f %.4f %.4f\n", powf(2.0f, 0.5f), expf(1.0f), logf(10.0f), atan2f(1.0f, 2.0f), cbrtf(27.0f));
    char s[] = "a,b;;c";
    char *sv;
    for (char *t = strtok_r(s, ",;", &sv); t; t = strtok_r(NULL, ",;", &sv)) printf("[%s]", t);
    puts("");
    char buf[] = "x y  z", *p = buf, *tok;
    while ((tok = strsep(&p, " "))) printf("<%s>", tok);
    puts("");
    char *r = NULL;
    int n = asprintf(&r, "%d-%s-%5.2f", 42, "x", 3.14159);
    printf("%d %s\n", n, r);
    div_t d = div(17, -5);
    lldiv_t ld = lldiv(-1000000000000LL, 7);
    printf("%d %d %lld %lld\n", d.quot, d.rem, ld.quot, ld.rem);
    putenv("MORE_TEST_VAR=привет");
    printf("%s\n", getenv("MORE_TEST_VAR"));
    unsigned __int128 big = ((unsigned __int128)1 << 100) / 12345 + 7;
    printf("%llu %llu\n", (unsigned long long)(big >> 64), (unsigned long long)big);
#ifdef __APPLE__
    unsigned char ctx[128], dg[32], md[16];
    CC_SHA256_Init(ctx);
    CC_SHA256_Update(ctx, "ab", 2);
    CC_SHA256_Update(ctx, "c", 1);
    CC_SHA256_Final(dg, ctx);
    CC_MD5("abc", 3, md);
    unsigned char hc[256], hm[32], pk[20];
    CCHmacInit(hc, 2, "key", 3);
    CCHmacUpdate(hc, "The quick brown fox ", 20);
    CCHmacUpdate(hc, "jumps over the lazy dog", 23);
    CCHmacFinal(hc, hm);
    CCKeyDerivationPBKDF(2, "password", 8, (const unsigned char *)"salt", 4, 1, 1, pk, 20);
    warnx("предупреждение %d", 7);
    unsigned long long a = mach_absolute_time(), b = mach_absolute_time();
    int mono = b >= a && a > 0;
#else
    unsigned char dg[32] = { 0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
                             0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad };
    unsigned char md[16] = { 0x90,0x01,0x50,0x98,0x3c,0xd2,0x4f,0xb0,0xd6,0x96,0x3f,0x7d,0x28,0xe1,0x7f,0x72 };
    int mono = 1;
    unsigned char hm[32] = { 0xf7,0xbc,0x83,0xf4,0x30,0x53,0x84,0x24,0xb1,0x32,0x98,0xe6,0xaa,0x6f,0xb1,0x43,
                             0xef,0x4d,0x59,0xa1,0x49,0x46,0x17,0x59,0x97,0x47,0x9d,0xbc,0x2d,0x1a,0x3c,0xd8 };
    unsigned char pk[20] = { 0x0c,0x60,0xc8,0x0f,0x96,0x1f,0x0e,0x71,0xf3,0xa9,0xb5,0x24,0xaf,0x60,0x12,0x06,0x2f,0xe0,0x37,0xa6 };
#endif
    for (int i = 0; i < 32; i++) printf("%02x", dg[i]);
    puts("");
    for (int i = 0; i < 16; i++) printf("%02x", md[i]);
    puts("");
    for (int i = 0; i < 32; i++) printf("%02x", hm[i]);
    puts("");
    for (int i = 0; i < 20; i++) printf("%02x", pk[i]);
    printf("\nmono=%d\n", mono);
    {   /* clang переименовывает временный файл, пока он открыт */
        FILE *tf = fopen("/tmp/vdk_ren_a.txt", "w");
        fputs("abc", tf); fflush(tf);
        int rr = rename("/tmp/vdk_ren_a.txt", "/tmp/vdk_ren_b.txt");
        fputs("def", tf); fclose(tf);
        char rb[16] = { 0 };
        FILE *rf = fopen("/tmp/vdk_ren_b.txt", "r");
        if (rf) { if (!fgets(rb, 16, rf)) rb[0] = 0; fclose(rf); }
        FILE *uf = fopen("/tmp/vdk_ren_b.txt", "r");
        int ur = uf ? remove("/tmp/vdk_ren_b.txt") : -1;      /* удалить открытый */
        if (uf) fclose(uf);
        printf("rename-open %d %s unlink-open %d\n", rr, rb, ur);
    }
    {   /* программа (bash) подменяет environ своим массивом */
        static char *myenv[] = { "A1=x", "LC_TEST=y", NULL };
        environ = myenv;
        const char *v = getenv("LC_ALL"), *w = getenv("LC_TEST");
        setenv("B2", "z", 1);
        printf("env %s %s %s\n", v ? v : "-", w ? w : "-", getenv("B2"));
    }
    return 0;
}
