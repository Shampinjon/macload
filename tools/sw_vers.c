/*
 * sw_vers для песочницы vdk — программа macOS, встроена в vdk.exe и ставится
 * в /usr/bin/sw_vers. Версию берёт у загрузчика (sysctlbyname).
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>

int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);

static void get(const char *name, char *out, size_t cap)
{
    size_t n = cap;
    out[0] = 0;
    if (sysctlbyname(name, out, &n, NULL, 0) < 0) out[0] = 0;
}

int main(int argc, char **argv)
{
    char ver[64], build[64];
    get("kern.osproductversion", ver, sizeof ver);
    get("kern.osversion", build, sizeof build);
    if (argc == 1) {
        printf("ProductName:\t\tmacOS\nProductVersion:\t\t%s\nBuildVersion:\t\t%s\n", ver, build);
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-productName") || !strcmp(argv[i], "--productName")) puts("macOS");
        else if (!strcmp(argv[i], "-productVersion") || !strcmp(argv[i], "--productVersion")) puts(ver);
        else if (!strcmp(argv[i], "-productVersionExtra") || !strcmp(argv[i], "--productVersionExtra")) puts("");
        else if (!strcmp(argv[i], "-buildVersion") || !strcmp(argv[i], "--buildVersion")) puts(build);
        else { fprintf(stderr, "Usage: sw_vers [-json] [--productName|--productVersion|--buildVersion]\n"); return 1; }
    }
    return 0;
}
