/* Каталоги: opendir/readdir/scandir, mkdir/rmdir, chdir/getcwd, права */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int only_txt(const struct dirent *e) { return strstr(e->d_name, ".txt") != NULL; }

static void touch(const char *p, const char *text)
{
    FILE *f = fopen(p, "w");
    fputs(text, f);
    fclose(f);
}

int main(void)
{
    const char *D = "macload_dir_test";
    printf("mkdir: %d\n", mkdir(D, 0755));
    /* errno читаем отдельной строкой: порядок вычисления аргументов printf не определён */
    errno = 0;
    int r = mkdir(D, 0755);
    printf("mkdir повторно: %d EEXIST=%d\n", r, errno == EEXIST);
    char p[256];
    const char *files[] = { "b.txt", "a.txt", "кириллица.txt", "c.dat" };
    for (int i = 0; i < 4; i++) { snprintf(p, sizeof p, "%s/%s", D, files[i]); touch(p, files[i]); }
    snprintf(p, sizeof p, "%s/sub", D);
    mkdir(p, 0755);

    DIR *d = opendir(D);
    printf("opendir: %s\n", d ? "ok" : "NULL");
    char *names[16];
    int n = 0, dots = 0, inos = 1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) { dots++; continue; }
        if (!e->d_ino) inos = 0;
        char buf[300];
        snprintf(buf, sizeof buf, "%s:%s:%d", e->d_name, e->d_type == DT_DIR ? "dir" : e->d_type == DT_REG ? "file" : "?",
                 (int)strlen(e->d_name) == (int)strlen(e->d_name));
        names[n++] = strdup(buf);
    }
    qsort(names, n, sizeof names[0], cmp_str);
    printf("записей: %d (+ '.' и '..': %d), d_ino != 0: %d\n", n, dots, inos);
    for (int i = 0; i < n; i++) { printf("  %s\n", names[i]); free(names[i]); }

    rewinddir(d);
    int again = 0;
    while (readdir(d)) again++;
    printf("после rewinddir снова записей: %d\n", again);
    closedir(d);

    struct dirent **list;
    int m = scandir(D, &list, only_txt, alphasort);
    printf("scandir(*.txt, alphasort): %d:", m);
    for (int i = 0; i < m; i++) { printf(" %s", list[i]->d_name); free(list[i]); }
    printf("\n");
    free(list);

    errno = 0;
    DIR *bad = opendir("macload_dir_test/a.txt");
    printf("opendir(файл): %s ENOTDIR=%d\n", bad ? "открылся?!" : "NULL", errno == ENOTDIR);
    errno = 0;
    bad = opendir("нет_такого_каталога");
    printf("opendir(нет такого): %s ENOENT=%d\n", bad ? "открылся?!" : "NULL", errno == ENOENT);

    char before[1024], inside[1024];
    getcwd(before, sizeof before);
    printf("chdir: %d\n", chdir(D));
    getcwd(inside, sizeof inside);
    /* абсолютный: "/..." на macOS/Linux, "C:/..." у macload вне песочницы */
    printf("getcwd оканчивается на /%s: %d, абсолютный: %d\n", D,
           strlen(inside) > strlen(D) && !strcmp(inside + strlen(inside) - strlen(D), D) && inside[strlen(inside) - strlen(D) - 1] == '/',
           inside[0] == '/' || (inside[1] == ':' && inside[2] == '/'));
    FILE *f = fopen("a.txt", "r");
    char line[32] = "";
    fgets(line, sizeof line, f);
    fclose(f);
    printf("относительный путь после chdir: '%s'\n", line);
    char *dyn = getcwd(NULL, 0);
    printf("getcwd(NULL, 0) совпадает: %d\n", dyn && !strcmp(dyn, inside));
    free(dyn);
    errno = 0;
    char tiny[4];
    char *got = getcwd(tiny, sizeof tiny);
    printf("getcwd в маленький буфер: %s ERANGE=%d\n", got ? "влез?!" : "NULL", errno == ERANGE);
    chdir("..");
    getcwd(inside, sizeof inside);
    printf("chdir(..) вернул обратно: %d\n", !strcmp(before, inside));

    errno = 0;
    r = rmdir(D);
    printf("rmdir непустого: %d ENOTEMPTY=%d\n", r, errno == ENOTEMPTY);
    errno = 0;
    snprintf(p, sizeof p, "%s/a.txt", D);
    char lb[64];
    long rl = (long)readlink(p, lb, sizeof lb);
    printf("readlink обычного файла: %ld EINVAL=%d\n", rl, errno == EINVAL);
    printf("chmod: %d\n", chmod(p, 0644));
    mode_t old = umask(077);
    printf("umask: старая=%03o новая=%03o\n", (unsigned)old, (unsigned)umask(old));

    struct passwd *pw = getpwuid(getuid());
    printf("getpwuid: %s, домашний каталог абсолютный: %d, совпадает с getpwnam: %d\n", pw ? "ok" : "NULL",
           pw && pw->pw_dir[0] == '/', pw && getpwnam(pw->pw_name) && !strcmp(getpwnam(pw->pw_name)->pw_dir, pw->pw_dir));

    for (int i = 0; i < 4; i++) { snprintf(p, sizeof p, "%s/%s", D, files[i]); unlink(p); }
    snprintf(p, sizeof p, "%s/sub", D);
    int r1 = rmdir(p), r2 = rmdir(D), r3 = access(D, F_OK);
    printf("rmdir sub: %d, rmdir: %d, после удаления access: %d\n", r1, r2, r3);
    return 0;
}
