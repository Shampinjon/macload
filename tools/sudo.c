/*
 * sudo для песочницы macload — программа macOS, собирается вместе с macload
 * и ставится в /usr/bin/sudo.
 *
 * Спрашивает пароль (по умолчанию «alpine»), помнит его 5 минут для этого
 * окна bash и запускает команду с MACLOAD_UID=0: getuid() у неё и её потомков
 * вернёт 0. Защита файлов macload при этом не ослабевает (как SIP на Mac).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <termios.h>
#include <pwd.h>

#define PASSWORD   "alpine"
#define TIMEOUT    (5 * 60)

static const char *prompt = "Password:";
static int from_stdin, non_interactive;

static void usage(void)
{
    fprintf(stderr,
            "usage: sudo -h | -K | -k | -V\n"
            "usage: sudo -v [-knS] [-p prompt] [-u user]\n"
            "usage: sudo -l [-knS] [-p prompt] [-u user]\n"
            "usage: sudo [-EHknS] [-p prompt] [-u user] [-s | -i] [command [arg ...]]\n");
    exit(1);
}

static void stamp_path(char *buf, size_t n)
{
    snprintf(buf, n, "/tmp/.macload-sudo-%d", (int)getppid());
}

static int stamp_valid(void)
{
    char p[64], b[32] = "";
    stamp_path(p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    if (!fgets(b, sizeof b, f)) b[0] = 0;
    fclose(f);
    long long t = atoll(b), now = (long long)time(NULL);
    return t > 0 && now >= t && now - t < TIMEOUT;
}

static void stamp_write(void)
{
    char p[64];
    stamp_path(p, sizeof p);
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "%lld\n", (long long)time(NULL));
    fclose(f);
}

static void stamp_remove(void)
{
    char p[64];
    stamp_path(p, sizeof p);
    unlink(p);
}

/* Прочитать пароль без эха */
static int read_password(char *buf, size_t n)
{
    int fd = (from_stdin || isatty(0)) ? 0 : open("/dev/tty", O_RDONLY);
    if (fd < 0) fd = 0;
    struct termios old, t;
    int tty = !from_stdin && tcgetattr(fd, &old) == 0;
    if (!from_stdin || isatty(2)) { fputs(prompt, stderr); fflush(stderr); }
    if (tty) {
        t = old;
        t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL);
        tcsetattr(fd, TCSAFLUSH, &t);
    }
    size_t i = 0;
    char c;
    int got = 0;
    while (read(fd, &c, 1) == 1) {
        got = 1;
        if (c == '\n' || c == '\r') break;
        if (c == 3) { i = 0; got = -1; break; }              /* Ctrl+C */
        if ((c == 8 || c == 127) && i > 0) { i--; continue; }
        if (i + 1 < n) buf[i++] = c;
    }
    buf[i] = 0;
    if (tty) tcsetattr(fd, TCSAFLUSH, &old);
    if (!from_stdin || isatty(2)) { fputc('\n', stderr); fflush(stderr); }
    if (fd > 2) close(fd);
    return got;
}

static void authenticate(void)
{
    if (stamp_valid()) { stamp_write(); return; }
    if (non_interactive) { fprintf(stderr, "sudo: a password is required\n"); exit(1); }
    char pw[256];
    for (int attempt = 1; attempt <= 3; attempt++) {
        int r = read_password(pw, sizeof pw);
        if (r < 0) exit(1);
        if (!strcmp(pw, PASSWORD)) { memset(pw, 0, sizeof pw); stamp_write(); return; }
        if (r == 0) break;                                   /* конец ввода */
        if (attempt < 3) fprintf(stderr, "Sorry, try again.\n");
        else fprintf(stderr, "sudo: 3 incorrect password attempts\n");
    }
    exit(1);
}

int main(int argc, char **argv)
{
    int validate = 0, list = 0, shell = 0, login = 0, kill_stamp = 0;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) { i++; break; }
        for (int k = 1; a[k]; k++) {
            switch (a[k]) {
            case 'k': kill_stamp = 1; break;
            case 'K': kill_stamp = 2; break;
            case 'v': validate = 1; break;
            case 'l': list = 1; break;
            case 'n': non_interactive = 1; break;
            case 'S': from_stdin = 1; break;
            case 's': shell = 1; break;
            case 'i': shell = login = 1; break;
            case 'E': case 'H': case 'b': break;            /* окружение и так сохраняется */
            case 'V': printf("Sudo version 1.9 (macload)\n"); return 0;
            case 'h': usage(); break;
            case 'p': case 'u': case 'g': case 'C': {
                const char *v = a[k + 1] ? a + k + 1 : (i + 1 < argc ? argv[++i] : NULL);
                if (!v) usage();
                if (a[k] == 'p') prompt = v;
                if (a[k] == 'u' && strcmp(v, "root") && strcmp(v, "#0")) {
                    fprintf(stderr, "sudo: в macload можно запускать только от имени root\n");
                    return 1;
                }
                k = (int)strlen(a) - 1;
                break;
            }
            default:
                fprintf(stderr, "sudo: invalid option -- %c\n", a[k]);
                usage();
            }
        }
    }
    if (kill_stamp) {
        stamp_remove();
        if (kill_stamp == 2 || (i >= argc && !validate && !list && !shell)) return 0;
    }
    if (!validate && !list && !shell && i >= argc) usage();

    authenticate();
    if (validate) return 0;
    const char *user = getenv("USER");
    if (list) {
        printf("User %s may run the following commands on this host:\n    (ALL) ALL\n", user ? user : "user");
        return 0;
    }

    char uid[16];
    snprintf(uid, sizeof uid, "%d", (int)getuid());
    if (!getenv("SUDO_USER")) {
        setenv("SUDO_USER", user ? user : "user", 1);
        setenv("SUDO_UID", uid, 1);
        setenv("SUDO_GID", "20", 1);
    }
    setenv("MACLOAD_UID", "0", 1);
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    setenv("USERNAME", "root", 1);

    if (shell) {
        const char *sh = getenv("SHELL");
        if (!sh || !*sh) sh = "/bin/sh";
        if (i >= argc) {
            const char *base = strrchr(sh, '/');
            char a0[256];
            snprintf(a0, sizeof a0, "%s%s", login ? "-" : "", base ? base + 1 : sh);
            execl(sh, a0, (char *)NULL);
        } else {
            /* sudo -s команда: через оболочку, как у настоящего sudo */
            size_t len = 1;
            for (int k = i; k < argc; k++) len += strlen(argv[k]) + 1;
            char *cmd = malloc(len);
            cmd[0] = 0;
            for (int k = i; k < argc; k++) { strcat(cmd, argv[k]); if (k + 1 < argc) strcat(cmd, " "); }
            execl(sh, sh, "-c", cmd, (char *)NULL);
        }
        fprintf(stderr, "sudo: %s: command not found\n", sh);
        return 1;
    }
    setenv("SUDO_COMMAND", argv[i], 1);
    execvp(argv[i], argv + i);
    {
        int e = errno;
        if (e == ENOENT) {
            const char *pa = getenv("PATH");
            fprintf(stderr, "sudo: %s: command not found (PATH=%s)\n", argv[i], pa ? pa : "<не задан>");
        } else fprintf(stderr, "sudo: %s: %s\n", argv[i], strerror(e));
    }
    return 1;
}
