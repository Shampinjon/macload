/* Только для macload: отображение путей macOS на Windows */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

static void show_realpath(const char *p)
{
    char buf[1024];
    printf("realpath(%s) = %s\n", p, realpath(p, buf) ? buf : "NULL");
}

int main(void)
{
    FILE *f = fopen("/tmp/macload_paths.txt", "w");
    fputs("через /tmp", f);
    fclose(f);
    f = fopen("/private/tmp/macload_paths.txt", "r");
    char line[64] = "";
    fgets(line, sizeof line, f);
    fclose(f);
    printf("/tmp и /private/tmp — одно место: '%s'\n", line);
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
    rmdir("/opt/local");

    struct stat st;
    printf("stat(/Users) — каталог: %d, stat(/Volumes) — каталог: %d\n",
           stat("/Users", &st) == 0 && S_ISDIR(st.st_mode), stat("/Volumes", &st) == 0 && S_ISDIR(st.st_mode));
    DIR *d = opendir("/Volumes");
    int has_c = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) if (!strcmp(e->d_name, "C") && e->d_type == DT_DIR) has_c = 1;
    if (d) closedir(d);
    printf("в /Volumes есть диск C: %d\n", has_c);
    printf("/Volumes/C — каталог: %d\n", stat("/Volumes/C", &st) == 0 && S_ISDIR(st.st_mode));

    const char *home = getenv("HOME"), *tmpdir = getenv("TMPDIR");
    printf("HOME начинается с /Users/: %d, TMPDIR = %s\n", home && !strncmp(home, "/Users/", 7), tmpdir ? tmpdir : "(нет)");
    printf("HOME существует: %d\n", home && stat(home, &st) == 0 && S_ISDIR(st.st_mode));

    f = fopen("/dev/null", "w");
    printf("/dev/null: открылся %d, запись %d\n", f != NULL, f ? fputs("в никуда", f) >= 0 : 0);
    if (f) fclose(f);
    return 0;
}
