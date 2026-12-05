/*
 * sysctl для песочницы vdk — программа macOS, встроена в vdk.exe и ставится
 * в /usr/sbin/sysctl. Показывает значения, которые знает загрузчик
 * (sysctlbyname); изменять ничего нельзя.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);

enum { T_STR, T_I32, T_I64 };
static const struct { const char *name; int type; } known[] = {
    {"hw.machine", T_STR}, {"hw.model", T_STR}, {"hw.ncpu", T_I32}, {"hw.activecpu", T_I32},
    {"hw.physicalcpu", T_I32}, {"hw.logicalcpu", T_I32}, {"hw.memsize", T_I64}, {"hw.pagesize", T_I32},
    {"hw.cputype", T_I32}, {"hw.cpu64bit_capable", T_I32}, {"machdep.cpu.brand_string", T_STR},
    {"kern.ostype", T_STR}, {"kern.osrelease", T_STR}, {"kern.osversion", T_STR},
    {"kern.version", T_STR}, {"kern.osproductversion", T_STR}, {"kern.hostname", T_STR},
    {"kern.argmax", T_I32}, {"sysctl.proc_translated", T_I32},
};
#define NKNOWN (int)(sizeof known / sizeof known[0])

static int show(const char *name, int quiet)
{
    char buf[512];
    size_t n = sizeof buf;
    int type = -1;
    for (int i = 0; i < NKNOWN; i++) if (!strcmp(known[i].name, name)) type = known[i].type;
    if (sysctlbyname(name, buf, &n, NULL, 0) < 0) {
        fprintf(stderr, "sysctl: unknown oid '%s'\n", name);
        return 1;
    }
    if (type < 0) type = n == 4 ? T_I32 : n == 8 ? T_I64 : T_STR;
    if (!quiet) printf("%s: ", name);
    if (type == T_STR) printf("%s\n", buf);
    else if (type == T_I32) { int32_t v; memcpy(&v, buf, 4); printf("%d\n", v); }
    else { int64_t v; memcpy(&v, buf, 8); printf("%lld\n", (long long)v); }
    return 0;
}

int main(int argc, char **argv)
{
    int quiet = 0, all = 0, rc = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        for (const char *f = argv[i] + 1; *f; f++) {
            if (*f == 'n') quiet = 1;
            else if (*f == 'a' || *f == 'A' || *f == 'X') all = 1;
            else if (*f == 'w') { fprintf(stderr, "sysctl: в vdk значения менять нельзя\n"); return 1; }
            else if (*f == 'e' || *f == 'N' || *f == 'b' || *f == 'q' || *f == 'x') {}
            else { fprintf(stderr, "usage: sysctl [-n] [-a] name ...\n"); return 1; }
        }
    }
    if (all) { for (int k = 0; k < NKNOWN; k++) show(known[k].name, 0); return 0; }
    if (i >= argc) { fprintf(stderr, "usage: sysctl [-n] [-a] name ...\n"); return 1; }
    for (; i < argc; i++) {
        if (strchr(argv[i], '=')) { fprintf(stderr, "sysctl: в vdk значения менять нельзя\n"); rc = 1; continue; }
        rc |= show(argv[i], quiet);
    }
    return rc;
}
