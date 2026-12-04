/* getopt / getopt_long в стиле macOS (BSD): вывод сверяется с ожидаемым в run.sh */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <getopt.h>

static void run_short(const char *title, int argc, char **argv, const char *opts)
{
    int c;
    printf("%s:", title);
    optind = 1; optreset = 1;
    while ((optarg = NULL, c = getopt(argc, argv, opts)) != -1)
        printf(" [%c%s%s]", c, optarg ? "=" : "", optarg ? optarg : "");
    printf(" | optind %d, остаток:", optind);
    for (int i = optind; i < argc; i++) printf(" %s", argv[i]);
    printf("\n");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    opterr = 0;
    char *a1[] = { "prog", "-a", "-b", "val", "-cfile", "x", "-a", NULL };
    run_short("короткие", 7, a1, "ab:c:");
    char *a2[] = { "prog", "-ab", "-bz", "--", "-a", NULL };
    run_short("склейка и --", 5, a2, "ab:");
    char *a3[] = { "prog", "-q", "-b", NULL };
    run_short("ошибки", 3, a3, "ab:");
    run_short("ошибки с ':'", 3, a3, ":ab:");
    char *a4[] = { "prog", "-", "-a", NULL };
    run_short("одиночный -", 3, a4, "a");

    static int flag;
    struct option lo[] = {
        { "verbose", no_argument, &flag, 7 },
        { "output", required_argument, NULL, 'o' },
        { "color", optional_argument, NULL, 'C' },
        { "count", required_argument, NULL, 'n' },
        { NULL, 0, NULL, 0 }
    };
    char *a5[] = { "prog", "file1", "--verbose", "-o", "out", "file2", "--color", "--color=auto",
                   "--out=o2", "--cou", "3", "-x", "--co", "--", "-z", NULL };
    int c, idx = -1;
    optind = 1; optreset = 1;
    printf("длинные:");
    while ((c = getopt_long(15, a5, "o:n:", lo, &idx)) != -1)
        printf(" [%d %s%s]", c, optarg ? "=" : "", optarg ? optarg : "");
    printf(" | flag %d, optind %d, остаток:", flag, optind);
    for (int i = optind; i < 15; i++) printf(" %s", a5[i]);
    printf("\n");
    char *a6[] = { "prog", "-verbose", "-o", "f", NULL };
    flag = 0;
    optind = 1; optreset = 1;
    printf("long_only:");
    while ((c = getopt_long_only(4, a6, "o:", lo, &idx)) != -1)
        printf(" [%d %s%s]", c, optarg ? "=" : "", optarg ? optarg : "");
    printf(" | flag %d\n", flag);
    return 0;
}
