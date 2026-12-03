/* Процессы: fork, wait, pipe, dup2, exec, posix_spawn, kill, FD_CLOEXEC.
 * Программа запускает сама себя (argv[0]) с особыми аргументами. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;
static int counter = 10;
static const char *self;

static void show_status(const char *what, int st)
{
    if (WIFEXITED(st)) printf("%s: вышел с кодом %d\n", what, WEXITSTATUS(st));
    else if (WIFSIGNALED(st)) printf("%s: убит сигналом %d\n", what, WTERMSIG(st));
    else printf("%s: странный статус %d\n", what, st);
}

/* прочитать всё из fd до конца */
static void read_all(int fd, char *buf, size_t size)
{
    size_t n = 0;
    ssize_t r;
    while (n + 1 < size && (r = read(fd, buf + n, size - 1 - n)) > 0) n += (size_t)r;
    buf[n] = 0;
}

static int child_mode(int argc, char **argv)
{
    if (!strcmp(argv[1], "exec-child")) {
        printf("exec: argc=%d", argc);
        for (int i = 2; i < argc; i++) printf(" [%s]", argv[i]);
        printf(" FOO=%s\n", getenv("FOO") ? getenv("FOO") : "(нет)");
        return 3;
    }
    if (!strcmp(argv[1], "cloexec-child")) {
        int a = atoi(argv[2]), b = atoi(argv[3]);
        printf("cloexec: fd с FD_CLOEXEC %s, обычный %s\n",
               fcntl(a, F_GETFD) == -1 ? "закрыт" : "ОТКРЫТ",
               fcntl(b, F_GETFD) == -1 ? "ЗАКРЫТ" : "открыт");
        return 0;
    }
    if (!strcmp(argv[1], "spawn-child")) {
        char line[64] = "";
        fgets(line, sizeof line, stdin);
        line[strcspn(line, "\n")] = 0;
        printf("spawn: прочитал из stdin '%s'\n", line);
        return 4;
    }
    return 99;
}

int main(int argc, char **argv)
{
    self = argv[0];
    if (argc >= 2 && strstr(argv[1], "-child")) return child_mode(argc, argv);

    /* 1. fork: память копируется, переменные расходятся */
    char *heap = strdup("строка из кучи родителя");
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        counter += 5;
        printf("потомок: counter=%d, %s, ppid совпал: %d\n", counter, heap, getppid() > 0);
        char *big = malloc(10 << 20);
        memset(big, 1, 10 << 20);
        printf("потомок: 10 МБ выделено, сумма углов %d\n", big[0] + big[(10 << 20) - 1]);
        fflush(stdout);
        _exit(7);
    }
    int st;
    pid_t w = waitpid(p, &st, 0);
    printf("родитель: waitpid вернул того же: %d, counter=%d\n", w == p, counter);
    show_status("потомок 1", st);

    /* 2. pipe: потомок пишет, родитель читает до конца */
    int fd[2];
    pipe(fd);
    fflush(stdout);
    if ((p = fork()) == 0) {
        close(fd[0]);
        const char *msg = "привет через pipe";
        write(fd[1], msg, strlen(msg));
        _exit(0);
    }
    close(fd[1]);
    char buf[512];
    read_all(fd[0], buf, sizeof buf);
    close(fd[0]);
    waitpid(p, &st, 0);
    printf("pipe: '%s'\n", buf);

    /* 3. смерть от сигнала: сам себе SIGTERM; родитель убивает SIGKILL */
    fflush(stdout);
    if ((p = fork()) == 0) { kill(getpid(), SIGTERM); _exit(1); }
    waitpid(p, &st, 0);
    show_status("kill(себя, SIGTERM)", st);

    pipe(fd);
    fflush(stdout);
    if ((p = fork()) == 0) { close(fd[1]); read(fd[0], buf, 1); _exit(1); }   /* ждёт вечно */
    close(fd[0]);
    printf("WNOHANG, пока жив: %d\n", waitpid(p, &st, WNOHANG));
    kill(p, SIGKILL);
    waitpid(p, &st, 0);
    close(fd[1]);
    show_status("kill(потомка, SIGKILL)", st);

    /* 4. вложенный fork */
    fflush(stdout);
    if ((p = fork()) == 0) {
        pid_t g = fork();
        if (g == 0) _exit(5);
        int gs;
        waitpid(g, &gs, 0);
        _exit(WEXITSTATUS(gs) + 1);
    }
    waitpid(p, &st, 0);
    show_status("внук 5, потомок +1", st);

    /* 5. fork + dup2 + execve: вывод программы — в pipe, своё окружение */
    pipe(fd);
    fflush(stdout);
    if ((p = fork()) == 0) {
        dup2(fd[1], 1);
        close(fd[0]); close(fd[1]);
        char *av[] = { (char *)self, "exec-child", "x y", "", "\"кавычки\"", NULL };
        char *ev[] = { "FOO=bar", NULL };
        execve(self, av, ev);
        printf("execve не удался: %d\n", errno);
        _exit(127);
    }
    close(fd[1]);
    read_all(fd[0], buf, sizeof buf);
    close(fd[0]);
    waitpid(p, &st, 0);
    printf("%s", buf);
    show_status("exec-потомок", st);

    /* 6. FD_CLOEXEC: такой дескриптор exec закрывает, обычный — нет */
    int ce[2], keep[2];
    pipe(ce); pipe(keep);
    fcntl(ce[0], F_SETFD, FD_CLOEXEC);
    printf("F_GETFD: %d и %d\n", fcntl(ce[0], F_GETFD), fcntl(keep[0], F_GETFD));
    fflush(stdout);
    if ((p = fork()) == 0) {
        char a[16], b[16];
        snprintf(a, sizeof a, "%d", ce[0]);
        snprintf(b, sizeof b, "%d", keep[0]);
        execl(self, self, "cloexec-child", a, b, (char *)NULL);
        _exit(127);
    }
    waitpid(p, &st, 0);
    close(ce[0]); close(ce[1]); close(keep[0]); close(keep[1]);

    /* 7. posix_spawn: stdin потомка — из pipe */
    int in[2], out[2];
    pipe(in); pipe(out);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_addclose(&fa, in[1]);
    posix_spawn_file_actions_addclose(&fa, out[0]);
    char *sv[] = { (char *)self, "spawn-child", NULL };
    fflush(stdout);
    int r = posix_spawn(&p, self, &fa, NULL, sv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(in[0]); close(out[1]);
    write(in[1], "данные\n", strlen("данные\n"));
    close(in[1]);
    read_all(out[0], buf, sizeof buf);
    close(out[0]);
    waitpid(p, &st, 0);
    printf("posix_spawn вернул %d; %s", r, buf);
    show_status("spawn-потомок", st);

    /* 8. ошибки */
    errno = 0;
    r = waitpid(-1, &st, 0);
    printf("waitpid без потомков: %d, ECHILD: %d\n", r, errno == ECHILD);
    r = posix_spawn(&p, "/нет/такой/программы", NULL, NULL, sv, environ);
    printf("posix_spawn несуществующей: ENOENT: %d\n", r == ENOENT);
    fflush(stdout);
    if ((p = fork()) == 0) {
        execl("/нет/такой", "x", (char *)NULL);
        _exit(errno == ENOENT ? 40 : 41);
    }
    waitpid(p, &st, 0);
    show_status("exec несуществующей", st);

    int d = dup(1);
    printf("dup(1) > 2: %d; dup2 вернул: %d\n", d > 2, dup2(d, 20) == 20);
    close(d); close(20);
    printf("готово\n");
    return 0;
}
