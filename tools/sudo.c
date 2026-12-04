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
#include <sys/stat.h>
#include <termios.h>
#include <pwd.h>

#define PASSWORD   "alpine"
#define TIMEOUT    (5 * 60)

static const char *prompt = "Password:";
static int from_stdin, non_interactive;

static void usage(void)
{
    fprintf(stderr,
            "usage: sudo -h | -K | -k | -V | --set-password\n"
            "usage: sudo -v [-knS] [-p prompt] [-u user]\n"
            "usage: sudo -l [-knS] [-p prompt] [-u user]\n"
            "usage: sudo [-EHknS] [-p prompt] [-u user] [-s | -i] [command [arg ...]]\n");
    exit(1);
}

static void stamp_path(char *buf, size_t n)
{
    /* метка на всё окно vdk (подоболочки и скрипты), а не на родителя: у $(...) он каждый раз новый */
    const char *sid = getenv("MACLOAD_SESSION");
    if (sid && *sid && strlen(sid) < 16) snprintf(buf, n, "/tmp/.macload-sudo-%s", sid);
    else snprintf(buf, n, "/tmp/.macload-sudo-%d", (int)getppid());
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


/* ---------- пароль: по умолчанию alpine, владелец может задать свой ---------- */

#define PASS_DIR   "/usr/local/etc"
#define PASS_FILE  "/usr/local/etc/macload-sudo"

/* Небольшой SHA-256: пароль хранится как соль + хеш, а не открытым текстом */
static unsigned rotr(unsigned x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256(const unsigned char *d, size_t n, unsigned char out[32])
{
    static const unsigned K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    unsigned h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    size_t total = ((n + 8) / 64 + 1) * 64;
    unsigned char *m = calloc(total, 1);
    memcpy(m, d, n);
    m[n] = 0x80;
    unsigned long long bits = (unsigned long long)n * 8;
    for (int i = 0; i < 8; i++) m[total - 1 - i] = (unsigned char)(bits >> (8 * i));
    for (size_t o = 0; o < total; o += 64) {
        unsigned w[64], a[8];
        for (int i = 0; i < 16; i++)
            w[i] = (unsigned)m[o+4*i] << 24 | m[o+4*i+1] << 16 | m[o+4*i+2] << 8 | m[o+4*i+3];
        for (int i = 16; i < 64; i++) {
            unsigned s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
            unsigned s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        memcpy(a, h, sizeof a);
        for (int i = 0; i < 64; i++) {
            unsigned S1 = rotr(a[4],6) ^ rotr(a[4],11) ^ rotr(a[4],25);
            unsigned ch = (a[4] & a[5]) ^ (~a[4] & a[6]);
            unsigned t1 = a[7] + S1 + ch + K[i] + w[i];
            unsigned S0 = rotr(a[0],2) ^ rotr(a[0],13) ^ rotr(a[0],22);
            unsigned mj = (a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]);
            unsigned t2 = S0 + mj;
            memmove(a + 1, a, 7 * sizeof a[0]);
            a[4] += t1;
            a[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += a[i];
    }
    free(m);
    for (int i = 0; i < 8; i++) for (int k = 0; k < 4; k++) out[4*i+k] = (unsigned char)(h[i] >> (24 - 8 * k));
}

static void hash_hex(const char *salt, const char *pw, char out[65])
{
    char buf[600];
    unsigned char d[32];
    snprintf(buf, sizeof buf, "%s:%s", salt, pw);
    sha256((unsigned char *)buf, strlen(buf), d);
    for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

/* 0 — файла нет (пароль по умолчанию), 1 — свой пароль (salt, hash), 2 — спрашивали, оставили alpine */
static int pass_state(char *salt, char *hash)
{
    char line[256];
    FILE *f = fopen(PASS_FILE, "r");
    if (!f) return 0;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "sha256:", 7)) {
        char *c = strchr(line + 7, ':');
        if (c && strlen(c + 1) == 64) {
            *c = 0;
            strcpy(salt, line + 7);
            strcpy(hash, c + 1);
            return 1;
        }
    }
    return strcmp(line, "default") == 0 ? 2 : 0;
}

static int pass_write(const char *content)
{
    mkdir("/usr", 0755); mkdir("/usr/local", 0755); mkdir(PASS_DIR, 0755);
    FILE *f = fopen(PASS_FILE, "w");
    if (!f) return -1;
    fprintf(f, "%s\n", content);
    fclose(f);
    return 0;
}

static int pass_ok(const char *pw)
{
    char salt[64], hash[65], h[65];
    if (pass_state(salt, hash) != 1) return !strcmp(pw, PASSWORD);
    hash_hex(salt, pw, h);
    return !strcmp(h, hash);
}

/* Спросить новый пароль дважды и сохранить. 0 — готово */
static int set_new_password(void)
{
    char a[256], b[256];
    const char *saved = prompt;
    prompt = "Новый пароль sudo:";
    int r = read_password(a, sizeof a);
    if (r <= 0 || !a[0]) { prompt = saved; fprintf(stderr, "sudo: пароль не изменён\n"); return -1; }
    prompt = "Повторите пароль:";
    r = read_password(b, sizeof b);
    prompt = saved;
    if (r <= 0 || strcmp(a, b)) { fprintf(stderr, "sudo: пароли не совпали, пароль не изменён\n"); return -1; }
    char salt[40], h[65], line[200];
    snprintf(salt, sizeof salt, "%08x%08x", (unsigned)time(NULL) * 2654435761u, (unsigned)getpid() * 40503u + (unsigned)clock());
    hash_hex(salt, a, h);
    snprintf(line, sizeof line, "sha256:%s:%s", salt, h);
    memset(a, 0, sizeof a); memset(b, 0, sizeof b);
    if (pass_write(line) < 0) { fprintf(stderr, "sudo: не удалось сохранить пароль в %s\n", PASS_FILE); return -1; }
    fprintf(stderr, "sudo: пароль изменён\n");
    return 0;
}

/* Первое использование: пароль по умолчанию известен всем, поэтому предложить свой */
static void first_use_offer(void)
{
    char salt[64], hash[65];
    if (pass_state(salt, hash) != 0 || non_interactive || from_stdin || !isatty(0)) return;
    fprintf(stderr,
        "\nВнимание: у sudo в этой песочнице пароль по умолчанию — alpine, его знает любой,\n"
        "кто читал документацию. Лучше задать свой (позже: sudo --set-password).\n"
        "Задать свой пароль сейчас? [Y/n] ");
    fflush(stderr);
    char c[16];
    if (!fgets(c, sizeof c, stdin) || c[0] == 'n' || c[0] == 'N') {
        pass_write("default");
        fprintf(stderr, "Оставлен пароль alpine. Сменить: sudo --set-password\n\n");
        return;
    }
    if (set_new_password() < 0) pass_write("default");
    fputc('\n', stderr);
}

static void authenticate(void)
{
    if (stamp_valid()) { stamp_write(); return; }
    first_use_offer();
    if (non_interactive) { fprintf(stderr, "sudo: a password is required\n"); exit(1); }
    char pw[256];
    for (int attempt = 1; attempt <= 3; attempt++) {
        int r = read_password(pw, sizeof pw);
        if (r < 0) exit(1);
        if (pass_ok(pw)) { memset(pw, 0, sizeof pw); stamp_write(); return; }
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
        if (!strcmp(a, "--set-password")) {
            authenticate();
            return set_new_password() < 0;
        }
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
