/* Функции, нужные bash и его библиотекам: сигналы, sigsetjmp, регулярные
 * выражения, fnmatch, широкие символы, iconv, tsearch, mmap, select, termios. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <regex.h>
#include <fnmatch.h>
#include <locale.h>
#include <wchar.h>
#include <wctype.h>
#include <langinfo.h>
#include <iconv.h>
#include <search.h>
#include <inttypes.h>
#include <termios.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <sys/stat.h>

static volatile int got_usr1, got_term, got_alarm, got_chld;
static void on_usr1(int s) { got_usr1++; }
static void on_term(int s) { got_term = s; }
static void on_alarm(int s) { got_alarm = 1; }
static void on_chld(int s) { got_chld = 1; }

static sigjmp_buf jb;
static void on_usr2_jump(int s) { siglongjmp(jb, 5); }

static void signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    raise(SIGUSR1);
    kill(getpid(), SIGUSR1);
    printf("SIGUSR1 доставлен: %d раз\n", got_usr1);

    sigset_t set, pend;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, NULL);
    raise(SIGUSR1);
    sigpending(&pend);
    printf("заблокирован: доставок %d, ожидает: %d\n", got_usr1, sigismember(&pend, SIGUSR1));
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    printf("разблокирован: доставок %d\n", got_usr1);

    signal(SIGUSR2, SIG_IGN);
    raise(SIGUSR2);
    printf("SIGUSR2 проигнорирован\n");

    /* siglongjmp из обработчика */
    sa.sa_handler = on_usr2_jump;
    sigaction(SIGUSR2, &sa, NULL);
    int r = sigsetjmp(jb, 1);
    if (r == 0) { raise(SIGUSR2); printf("не должны сюда попасть\n"); }
    printf("sigsetjmp вернул %d\n", r);

    /* alarm + pause */
    sa.sa_handler = on_alarm;
    sigaction(SIGALRM, &sa, NULL);
    alarm(1);
    pause();
    printf("alarm сработал: %d\n", got_alarm);

    /* сигнал другому процессу: потомок ловит SIGTERM в pause() */
    int fd[2];
    pipe(fd);
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        sa.sa_handler = on_term;
        sigaction(SIGTERM, &sa, NULL);
        write(fd[1], "x", 1);
        int pr = pause();
        _exit(got_term == SIGTERM && pr == -1 && errno == EINTR ? 3 : 4);
    }
    char c;
    read(fd[0], &c, 1);
    close(fd[0]); close(fd[1]);
    sa.sa_handler = on_chld;
    sigaction(SIGCHLD, &sa, NULL);
    kill(p, SIGTERM);
    for (int i = 0; i < 500 && !got_chld; i++) usleep(10000);
    int st;
    waitpid(p, &st, 0);
    printf("потомок поймал SIGTERM: код %d, SIGCHLD пришёл: %d\n", WEXITSTATUS(st), got_chld);
    signal(SIGCHLD, SIG_DFL);
    printf("strsignal(SIGINT): %s\n", strsignal(SIGINT));
}

static void show_match(const char *pat, int flags, const char *s)
{
    regex_t re;
    regmatch_t m[4];
    int e = regcomp(&re, pat, flags);
    if (e) { printf("regcomp('%s'): ошибка\n", pat); return; }
    if (regexec(&re, s, 4, m, 0)) { printf("'%s' ~ '%s': нет\n", pat, s); regfree(&re); return; }
    printf("'%s' ~ '%s': [%.*s]", pat, s, (int)(m[0].rm_eo - m[0].rm_so), s + m[0].rm_so);
    for (size_t i = 1; i <= re.re_nsub && i < 4; i++)
        if (m[i].rm_so >= 0) printf(" \\%zu=[%.*s]", i, (int)(m[i].rm_eo - m[i].rm_so), s + m[i].rm_so);
        else printf(" \\%zu=-", i);
    printf("\n");
    regfree(&re);
}

static void regex(void)
{
    show_match("([a-z]+)@([a-z]+)\\.com", REG_EXTENDED, "почта: ivan@example.com!");
    show_match("\\(ab\\)*c", 0, "xxababcd");
    show_match("a|ab|abc", REG_EXTENDED, "abcd");
    show_match("(a|ab)(c|bcd)", REG_EXTENDED, "abcd");
    show_match("HELLO", REG_EXTENDED | REG_ICASE, "say hello");
    show_match("^b", REG_EXTENDED | REG_NEWLINE, "a\nb");
    show_match("^b", REG_EXTENDED, "a\nb");
    show_match("\\(a*\\)b\\1", 0, "xaabaa");
    show_match("[[:digit:]]{2,3}", REG_EXTENDED, "a1234");
    show_match("x[^a-c]y", REG_EXTENDED, "xay xdy");
    show_match("(foo)?bar", REG_EXTENDED, "bar");
    show_match("a(", REG_EXTENDED, "");
    show_match("[[:alpha:]_][[:alnum:]_]*=", REG_EXTENDED, "  name_1=value");
}

static void fnm(const char *p, const char *s, int f)
{
    printf("fnmatch('%s', '%s') = %s\n", p, s, fnmatch(p, s, f) == 0 ? "да" : "нет");
}

static void wide(void)
{
    printf("setlocale: %s\n", setlocale(LC_ALL, "C.UTF-8") ? "ok" : "NULL");
    printf("CODESET: %s, MB_CUR_MAX > 1: %d\n", nl_langinfo(CODESET), (int)MB_CUR_MAX > 1);
    const char *s = "привет, 中文!";
    wchar_t w[64];
    size_t n = mbstowcs(w, s, 64);
    printf("mbstowcs: %zu символов, wcslen %zu, ширина %d\n", n, wcslen(w), wcswidth(w, 64));
    printf("wcwidth: 'ж'=%d '中'=%d U+0301=%d '\\t'=%d\n", wcwidth(L'ж'), wcwidth(0x4E2D), wcwidth(0x301), wcwidth(L'\t'));
    char back[64];
    size_t bn = wcstombs(back, w, 64);
    printf("wcstombs обратно: %zu байт, совпало: %d\n", bn, !strcmp(back, s));
    mbstate_t st;
    memset(&st, 0, sizeof st);
    wchar_t wc;
    size_t r1 = mbrtowc(&wc, "\xd0", 1, &st);
    size_t r2 = mbrtowc(&wc, "\xb6", 1, &st);
    printf("mbrtowc по байту: %d, затем %d -> U+%04X\n", (int)r1, (int)r2, (unsigned)wc);
    memset(&st, 0, sizeof st);
    errno = 0;
    int bad = (int)mbrtowc(&wc, "\xff", 1, &st);
    printf("плохой UTF-8: %d (EILSEQ: %d)\n", bad, errno == EILSEQ);
    printf("towupper('ж') == 'Ж': %d, iswalpha('ж') = %d, iswdigit('7') = %d\n",
           towupper(L'ж') == L'Ж', iswalpha(L'ж') != 0, iswdigit(L'7') != 0);
    printf("iswctype(alpha): %d\n", iswctype(L'q', wctype("alpha")) != 0);
    setlocale(LC_ALL, "C");
}

static void conv(void)
{
    iconv_t cd = iconv_open("CP1251", "UTF-8");
    char in[] = "Привет", out[32], *ip = in, *op = out;
    size_t il = strlen(in), ol = sizeof out;
    size_t r = iconv(cd, &ip, &il, &op, &ol);
    printf("iconv UTF-8 -> CP1251: %d, %d байт:", (int)r, (int)(op - out));
    for (char *p = out; p < op; p++) printf(" %02x", (unsigned char)*p);
    printf("\n");
    iconv_close(cd);
    cd = iconv_open("UTF-16LE", "UTF-8");
    ip = in; il = strlen(in); op = out; ol = sizeof out;
    iconv(cd, &ip, &il, &op, &ol);
    printf("UTF-16LE: %d байт, первые: %02x %02x\n", (int)(op - out), (unsigned char)out[0], (unsigned char)out[1]);
    iconv_close(cd);
    cd = iconv_open("ASCII", "UTF-8");
    ip = in; il = strlen(in); op = out; ol = sizeof out;
    r = iconv(cd, &ip, &il, &op, &ol);
    printf("в ASCII нельзя: %d, EILSEQ: %d\n", (int)r, errno == EILSEQ);
    iconv_close(cd);
    printf("неизвестная кодировка: %d\n", iconv_open("NO-SUCH", "UTF-8") == (iconv_t)-1);
}

static int cmp_str(const void *a, const void *b) { return strcmp(a, b); }
static void walker(const void *n, VISIT v, int level)
{
    if (v == postorder || v == leaf) printf(" %s", *(const char *const *)n);
}

static void trees(void)
{
    void *root = NULL;
    const char *words[] = { "груша", "яблоко", "апельсин", "банан", "киви", "яблоко" };
    for (int i = 0; i < 6; i++) tsearch(words[i], &root, cmp_str);
    printf("tsearch, по порядку:");
    twalk(root, walker);
    printf("\n");
    printf("tfind(киви): %d, tfind(слива): %d\n", tfind("киви", &root, cmp_str) != NULL, tfind("слива", &root, cmp_str) != NULL);
    tdelete("груша", &root, cmp_str);
    printf("после tdelete(груша):");
    twalk(root, walker);
    printf("\n");
}

static void memory_and_files(void)
{
    char *m = mmap(NULL, 100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    m[0] = 'a'; m[99999] = 'z';
    printf("mmap анонимный: %c%c\n", m[0], m[99999]);
    munmap(m, 100000);

    char tmpl[] = "/tmp/macload-XXXXXX";
    int fd = mkstemp(tmpl);
    printf("mkstemp: %d, шаблон заменён: %d\n", fd >= 0, strcmp(tmpl, "/tmp/macload-XXXXXX") != 0);
    write(fd, "содержимое файла", strlen("содержимое файла"));
    char *f = mmap(NULL, 32, PROT_READ, MAP_PRIVATE, fd, 0);
    printf("mmap файла: %.*s\n", (int)strlen("содержимое файла"), f);
    munmap(f, 32);
    close(fd);
    unlink(tmpl);

    char d[] = "/tmp/macload-dir-XXXXXX";
    int dok = mkdtemp(d) != NULL;
    dok = dok && rmdir(d) == 0;
    printf("mkdtemp: %d\n", dok);

    int p[2];
    pipe(p);
    fd_set rs;
    struct timeval tv = { 0, 0 };
    FD_ZERO(&rs); FD_SET(p[0], &rs);
    int r1 = select(p[0] + 1, &rs, NULL, NULL, &tv);
    write(p[1], "q", 1);
    FD_ZERO(&rs); FD_SET(p[0], &rs);
    tv.tv_sec = 1;
    int r2 = select(p[0] + 1, &rs, NULL, NULL, &tv);
    printf("select: пустой pipe %d, с данными %d (бит %d)\n", r1, r2, FD_ISSET(p[0], &rs));
    struct termios t;
    errno = 0;
    int r3 = tcgetattr(p[0], &t);
    printf("tcgetattr(pipe): %d, ENOTTY: %d, isatty: %d\n", r3, errno == ENOTTY, isatty(p[0]));
    close(p[0]); close(p[1]);

    struct rlimit rl;
    printf("getrlimit(NOFILE): %d, лимит > 0: %d\n", getrlimit(RLIMIT_NOFILE, &rl), rl.rlim_cur > 0);
    char *end;
    intmax_t im = strtoimax("-9000000000000x", &end, 10);
    printf("strtoimax: %" PRIdMAX ", остаток '%s'\n", im, end);
    char buf[32];
    char *e2 = stpcpy(stpcpy(buf, "аб"), "вг");
    printf("stpcpy: %s (%d байт), strcasestr: %s\n", buf, (int)(e2 - buf), strcasestr("Hello World", "WORLD"));
}

/* Неблокирующий pipe: так curl вычитывает канал пробуждения */
static void nonblock_pipe(void)
{
    int p[2];
    char buf[64];
    if (pipe(p)) { printf("pipe: ошибка\n"); return; }
    int fl = fcntl(p[0], F_GETFL);
    printf("pipe O_NONBLOCK: до %d, ", (fl & O_NONBLOCK) != 0);
    fcntl(p[0], F_SETFL, fl | O_NONBLOCK);
    printf("после %d\n", (fcntl(p[0], F_GETFL) & O_NONBLOCK) != 0);
    errno = 0;
    ssize_t r = read(p[0], buf, sizeof buf);
    printf("пустой: %d, EAGAIN: %d\n", (int)r, r < 0 && errno == EAGAIN);
    write(p[1], "abc", 3);
    r = read(p[0], buf, sizeof buf);
    printf("с данными: %d\n", (int)r);
    r = read(p[0], buf, sizeof buf);
    printf("снова пустой: %d, EAGAIN: %d\n", (int)r, r < 0 && errno == EAGAIN);
    int d = dup(p[0]);
    printf("dup сохраняет O_NONBLOCK: %d\n", (fcntl(d, F_GETFL) & O_NONBLOCK) != 0);
    close(d);
    close(p[1]);
    r = read(p[0], buf, sizeof buf);
    printf("писатель закрыт: %d\n", (int)r);
    close(p[0]);
}

/* Файлы без права записи удаляются и заменяются, как в POSIX (git так делает с пакетами) */
static void readonly_files(void)
{
    int fd = open("ro_a.txt", O_WRONLY | O_CREAT | O_TRUNC, 0444);
    write(fd, "a", 1);
    close(fd);
    fd = open("ro_b.txt", O_WRONLY | O_CREAT | O_TRUNC, 0444);
    write(fd, "b", 1);
    close(fd);
    printf("rename поверх 0444: %d, ", rename("ro_a.txt", "ro_b.txt"));
    printf("unlink 0444: %d, ", unlink("ro_b.txt"));
    mkdir("ro_dir", 0755);
    int rr = remove("ro_dir");
    printf("remove пустой папки: %d, осталось: %d\n", rr,
           access("ro_a.txt", F_OK) == 0 || access("ro_b.txt", F_OK) == 0 || access("ro_dir", F_OK) == 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOFBF, 0);
    signals();
    regex();
    fnm("*.c", "main.c", 0);
    fnm("a?c", "abc", 0);
    fnm("[a-c]x", "bx", 0);
    fnm("[!a]b", "ab", 0);
    fnm("*/b", "a/b", FNM_PATHNAME);
    fnm("*", "a/b", FNM_PATHNAME);
    fnm("*", ".hidden", FNM_PERIOD);
    fnm("\\*", "*", 0);
    fnm("[[:upper:]]*", "Abc", 0);
    fnm("ABC", "abc", FNM_CASEFOLD);
    wide();
    conv();
    trees();
    memory_and_files();
    nonblock_pipe();
    readonly_files();
    printf("готово\n");
    return 0;
}
