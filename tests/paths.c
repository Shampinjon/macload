/* Только для macload: песочница путей macOS внутри корня macload */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>

static void show_realpath(const char *p)
{
    char buf[1024];
    printf("realpath(%s) = %s\n", p, realpath(p, buf) ? buf : "NULL");
}

/* файл существует по пути Windows внутри корня? Корень — MACLOAD_ROOT или, по умолчанию,
 * папка root рядом с macload.exe (run_examples.bat запускает примеры из этой папки) */
static int in_root(const char *rel)
{
    const char *root = getenv("MACLOAD_ROOT");
    char p[2048];
    snprintf(p, sizeof p, "%s\\%s", root && *root ? root : "root", rel);
    FILE *f = fopen(p, "r");
    if (f) fclose(f);
    return f != NULL;
}

int main(void)
{
    char start[1024];
    getcwd(start, sizeof start);

    FILE *f = fopen("/tmp/macload_paths.txt", "w");
    fputs("через /tmp", f);
    fclose(f);
    f = fopen("/private/tmp/macload_paths.txt", "r");
    char line[64] = "";
    fgets(line, sizeof line, f);
    fclose(f);
    printf("/tmp и /private/tmp — одно место: '%s'\n", line);
    printf("лежит в <корень>\\tmp: %d\n", in_root("tmp\\macload_paths.txt"));
    unlink("/var/tmp/macload_paths.txt");
    printf("удалён через /var/tmp: %d\n", access("/tmp/macload_paths.txt", F_OK) != 0);

    show_realpath("/tmp");
    show_realpath("/tmp/../tmp/./");
    show_realpath("//usr/../../../tmp");
    mkdir("/etc", 0755);
    show_realpath("/../../etc");
    show_realpath("/");

    char cwd[1024];
    chdir("/tmp");
    printf("chdir(/tmp) -> getcwd = %s\n", getcwd(cwd, sizeof cwd));
    chdir("/");
    printf("chdir(/) -> getcwd = %s\n", getcwd(cwd, sizeof cwd));
    mkdir("/opt", 0755);
    mkdir("/opt/local", 0755);
    chdir("/opt/local");
    printf("chdir(/opt/local) -> getcwd = %s\n", getcwd(cwd, sizeof cwd));
    chdir(start);
    rmdir("/opt/local");
    printf("запуск снаружи -> старт в домашней папке: %d\n", getenv("HOME") && !strcmp(start, getenv("HOME")));
    /* явный путь Windows по-прежнему принимается, getcwd отдаёт его с '/' */
    const char *root = getenv("MACLOAD_ROOT");
    char outside[1100];
    snprintf(outside, sizeof outside, "%s\\..", root ? root : "");
    int win_ok = root && chdir(outside) == 0 && getcwd(cwd, sizeof cwd) && cwd[1] == ':' && cwd[2] == '/' &&
                 !strchr(cwd, '\\');
    printf("cd в путь Windows снаружи -> getcwd с '/': %d\n", win_ok);
    chdir(start);

    const char *home = getenv("HOME"), *user = getenv("USER");
    struct stat st;
    printf("HOME = /Users/<USER>: %d, TMPDIR = %s\n",
           home && user && !strncmp(home, "/Users/", 7) && !strcmp(home + 7, user), getenv("TMPDIR"));
    printf("HOME существует: %d, /Users — каталог: %d\n", stat(home, &st) == 0 && S_ISDIR(st.st_mode),
           stat("/Users", &st) == 0 && S_ISDIR(st.st_mode));
    char hp[1200], rel[1200];
    snprintf(hp, sizeof hp, "%s/macload_home.txt", home);
    f = fopen(hp, "w");
    fputs("дома", f);
    fclose(f);
    snprintf(rel, sizeof rel, "Users\\%s\\macload_home.txt", user);
    printf("файл из HOME лежит внутри корня: %d\n", in_root(rel));
    unlink(hp);

    f = fopen("/../../../../macload_escape.txt", "w");
    if (f) { fputs("x", f); fclose(f); }
    printf("/../../../../файл остался в корне: %d\n", in_root("macload_escape.txt"));
    unlink("/macload_escape.txt");

    /* относительные пути и cd .. тоже не выходят выше корня */
    chdir("/");
    chdir("..");
    printf("cd .. из / -> getcwd = %s\n", getcwd(cwd, sizeof cwd));
    chdir("/tmp");
    f = fopen("../../../macload_escape2.txt", "w");
    if (f) { fputs("x", f); fclose(f); }
    printf("../../../файл из /tmp остался в корне: %d\n", in_root("macload_escape2.txt"));
    unlink("/macload_escape2.txt");
    int dfd = open("/", O_RDONLY);
    int ffd = openat(dfd, "../../macload_escape3.txt", O_WRONLY | O_CREAT, 0644);
    if (ffd >= 0) close(ffd);
    printf("openat(/, ../../файл) остался в корне: %d\n", in_root("macload_escape3.txt"));
    unlinkat(dfd, "macload_escape3.txt", 0);
    close(dfd);
    chdir(start);

    /* Снаружи песочницы — только чтение (run.sh кладёт outside.txt рядом с корнем) */
    char out[1200], out2[1200], buf[64] = "";
    snprintf(out, sizeof out, "%s\\..\\outside.txt", root ? root : "");
    snprintf(out2, sizeof out2, "%s\\..\\outside2.txt", root ? root : "");
    f = fopen(out, "r");
    if (f) { fgets(buf, sizeof buf, f); fclose(f); }
    printf("снаружи: чтение '%s'\n", buf);
    errno = 0;
    printf("снаружи: unlink %d (EPERM %d), ", unlink(out), errno == EPERM);
    printf("fopen w %d, ", fopen(out, "w") != NULL);
    printf("open O_WRONLY %d, ", open(out, O_WRONLY) >= 0);
    printf("rename %d, ", rename(out, "/moved.txt"));
    printf("chmod %d, ", chmod(out, 0444));
    printf("новый файл %d, ", open(out2, O_WRONLY | O_CREAT, 0644) >= 0);
    printf("mkdir %d, ", mkdir(out2, 0755));
    printf("access W_OK %d\n", access(out, W_OK));
    f = fopen(out, "r");
    buf[0] = 0;
    if (f) { fgets(buf, sizeof buf, f); fclose(f); }
    printf("снаружи файл цел: '%s', outside2 нет: %d\n", buf, access(out2, F_OK) != 0);
    printf("внутрь переносить снаружи нельзя, наружу изнутри тоже: %d\n",
           rename("/tmp", out2) != 0 && link(out, "/linked.txt") != 0);
    f = fopen("/escape/x.txt", "w");
    printf("через ссылку из песочницы наружу: запись %d\n", f != NULL);
    if (f) fclose(f);

    /* Системные папки песочницы — только для чтения, как на Mac */
    errno = 0;
    printf("mkdir /usr/bin: %d (EACCES %d), ", mkdir("/usr/bin", 0755), errno == EACCES);
    printf("fopen /bin/x: %d, /BIN/x: %d, ", fopen("/bin/x", "w") != NULL, fopen("/BIN/x", "w") != NULL);
    printf("rmdir /usr: %d, /sbin/x: %d\n", rmdir("/usr"), open("/sbin/x", O_WRONLY | O_CREAT, 0644) >= 0);
    mkdir("/usr/local", 0755);
    int lc = mkdir("/usr/local/macload_t", 0755);
    printf("/usr/local можно: %d, rmdir /usr/local: %d, /usr/localx: %d\n", lc, rmdir("/usr/local"),
           mkdir("/usr/localx", 0755));
    rmdir("/usr/local/macload_t");
    printf("корень песочницы удалить нельзя: %d, /dev/null пишется: %d\n", rmdir("/") != 0,
           (f = fopen("/dev/null", "w")) != NULL);
    if (f) fclose(f);

    errno = 0;
    int r = stat("/Volumes", &st);
    printf("/Volumes нет (реальные диски недоступны): %d\n", r != 0 && errno == ENOENT);

    f = fopen("/dev/null", "w");
    printf("/dev/null: открылся %d, запись %d\n", f != NULL, f ? fputs("в никуда", f) >= 0 : 0);
    if (f) fclose(f);
    return 0;
}
