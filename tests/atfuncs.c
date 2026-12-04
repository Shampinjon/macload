/* Дескрипторы каталогов и *at-функции: openat, fstatat, mkdirat, renameat,
 * unlinkat, fdopendir, fchdir, utimensat, dirfd. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int main(void)
{
    mkdir("atdir", 0755);
    int d = open("atdir", O_RDONLY);
    printf("open каталога: %d\n", d >= 0);
    struct stat st;
    fstat(d, &st);
    printf("fstat: каталог %d\n", S_ISDIR(st.st_mode));
    errno = 0;
    int w = open("atdir", O_WRONLY);
    int werr = errno;
    printf("открыть каталог на запись: %d, EISDIR %d\n", w, werr == EISDIR);

    int f = openat(d, "файл.txt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    write(f, "двенадцать", strlen("двенадцать"));
    close(f);
    printf("fstatat: размер %lld\n", fstatat(d, "файл.txt", &st, 0) == 0 ? (long long)st.st_size : -1LL);
    printf("mkdirat: %d\n", mkdirat(d, "под", 0755));
    printf("renameat: %d\n", renameat(d, "файл.txt", d, "под/перемещён.txt"));
    printf("fstatat после переноса: %d %d\n", fstatat(d, "файл.txt", &st, 0), fstatat(d, "под/перемещён.txt", &st, 0));

    struct timespec ts[2] = { { 1000000000, 0 }, { 1500000000, 0 } };
    printf("utimensat: %d, ", utimensat(d, "под/перемещён.txt", ts, 0));
    fstatat(d, "под/перемещён.txt", &st, 0);
    printf("mtime %lld\n", (long long)st.st_mtime);

    int d2 = dup(d);
    DIR *dir = fdopendir(d2);
    char *names[16];
    int n = 0;
    struct dirent *e;
    while (dir && (e = readdir(dir)) && n < 16)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names[n++] = strdup(e->d_name);
    qsort(names, n, sizeof *names, cmp);
    printf("fdopendir:");
    for (int i = 0; i < n; i++) printf(" %s", names[i]);
    printf("\n");
    closedir(dir);

    DIR *d3 = opendir("atdir/под");
    int fd3 = dirfd(d3);
    printf("dirfd(opendir) годится для openat: %d\n", fstatat(fd3, "перемещён.txt", &st, 0) == 0);
    closedir(d3);

    char cwd[1024], start[1024];
    getcwd(start, sizeof start);
    printf("fchdir: %d, ", fchdir(d));
    getcwd(cwd, sizeof cwd);
    printf("getcwd кончается на /atdir: %d\n", strlen(cwd) > 6 && !strcmp(cwd + strlen(cwd) - 6, "/atdir"));
    chdir(start);

    printf("unlinkat файла: %d\n", unlinkat(d, "под/перемещён.txt", 0));
    printf("unlinkat каталога: %d\n", unlinkat(d, "под", AT_REMOVEDIR));
    errno = 0;
    int bad = openat(999, "x", O_RDONLY);
    printf("openat с плохим fd: %d, EBADF %d\n", bad, errno == EBADF);
    close(d);
    printf("rmdir: %d\n", rmdir("atdir"));
    return 0;
}
