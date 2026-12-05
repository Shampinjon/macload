/*
 * process.c — процессы: fork, exec*, posix_spawn, wait*, pipe, dup, fcntl, kill.
 *
 * fork() — в стиле Cygwin. Родитель запускает новый macload.exe с ключом
 * --fork-child, тот резервирует арену (vmem.c) по тому же адресу и ждёт.
 * Родитель переписывает в него свою память — арену (куча, стек программы,
 * .dylib), главный образ и наши глобальные переменные — и отпускает.
 * Потомок восстанавливает регистры, сохранённые в m_fork (thunks.S), и
 * возвращается из fork() с нулём. Дескрипторы файлов передаются так же,
 * как это делает сам msvcrt при _spawn: через STARTUPINFO.lpReserved2.
 *
 * exec*() не может заменить процесс Windows на месте. Поэтому запускаем
 * новую программу отдельным процессом (Mach-O — через macload.exe,
 * #! — через интерпретатор, .exe — напрямую), закрываем свои дескрипторы
 * и ждём её, а затем выходим с её кодом. Для родителя это тот же pid.
 * Если ждущий процесс убьют, задание Windows (job) убьёт и программу.
 *
 * Смерть от сигнала передаётся кодом выхода 0x4D4C0000 | номер сигнала;
 * waitpid() превращает его в WIFSIGNALED. Наверху (запуск из cmd)
 * код становится привычным 128 + сигнал.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>
#include "loader.h"

#define M_EPERM   1
#define M_ENOENT  2
#define M_ESRCH   3
#define M_EINTR   4
#define M_ENOEXEC 8
#define M_EBADF   9
#define M_ECHILD  10
#define M_ENOMEM  12
#define M_EACCES  13
#define M_EINVAL  22
#define M_EMFILE  24
#define M_EAGAIN  35
#define M_ENOSYS  78

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int  *libsys_errno_ptr(void);
void  libsys_set_errno_from_win32(DWORD e);
const char *libsys_getenv(const char *name);
int   libsys_open(const char *path, int flags, int mode);
const wchar_t *posixfs_root(void);
void  pthread_after_fork_child(void);

#define SIG_EXIT_MARK 0x4D4C0000u
#define MAXFD 2048

int g_is_child;
uintptr_t g_stack_lo, g_stack_hi;

/* Контекст fork: заполняет m_fork (thunks.S), восстанавливает fork_resume */
struct fork_ctx {
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip;
    uint32_t mxcsr;
    uint16_t fpucw, pad;
    tstate  *ts;
};
struct fork_ctx g_fork_ctx;

NOFORK static wchar_t g_self_exe[MAX_PATH * 2];

static struct { int pid; HANDLE h; int notified; } g_kids[256];
static int g_nkids;
static uint8_t g_cloexec[MAXFD];

static const wchar_t *self_exe(void)
{
    if (!g_self_exe[0]) GetModuleFileNameW(NULL, g_self_exe, MAX_PATH * 2);
    return g_self_exe;
}

void fd_set_cloexec(int fd, int on) { if (fd >= 0 && fd < MAXFD) g_cloexec[fd] = (uint8_t)on; }

/* O_NONBLOCK у pipe и файлов: запоминаем вместе с хэндлом, так что после
 * close и повторного использования номера флаг сам «сбрасывается» */
static intptr_t g_nonblock_h[MAXFD];
int fd_nonblock(int fd)
{
    return fd >= 0 && fd < MAXFD && g_nonblock_h[fd] && g_nonblock_h[fd] == _get_osfhandle(fd);
}
static void fd_set_nonblock(int fd, int on)
{
    if (fd >= 0 && fd < MAXFD) g_nonblock_h[fd] = on ? _get_osfhandle(fd) : 0;
}

/* Наши дескрипторы не наследуются сами: потомку их передаём явно (копиями) */
void fd_noinherit(int fd)
{
    intptr_t h = _get_osfhandle(fd);
    if (h != -1) SetHandleInformation((HANDLE)h, HANDLE_FLAG_INHERIT, 0);
}

/* ------------------------------------------------------------------ */
/* Таблица дескрипторов для потомка (формат msvcrt, lpReserved2)        */
/* ------------------------------------------------------------------ */

#define FOPEN 0x01
#define FPIPE 0x08
#define FDEV  0x40

typedef struct {
    int     n;
    uint8_t flags[MAXFD];
    HANDLE  h[MAXFD];
} fdtab;

static void fdtab_current(fdtab *t, int skip_cloexec)
{
    t->n = 0;
    for (int fd = 0; fd < MAXFD; fd++) {
        intptr_t h = _get_osfhandle(fd);
        t->flags[fd] = 0;
        t->h[fd] = INVALID_HANDLE_VALUE;
        if (h == -1 || h == -2 || (skip_cloexec && g_cloexec[fd])) continue;
        t->flags[fd] = FOPEN;
        t->h[fd] = (HANDLE)h;
        t->n = fd + 1;
    }
}

static void fdtab_set(fdtab *t, int fd, HANDLE h)
{
    if (fd < 0 || fd >= MAXFD) return;
    t->flags[fd] = h == INVALID_HANDLE_VALUE ? 0 : FOPEN;
    t->h[fd] = h;
    if (h != INVALID_HANDLE_VALUE && fd >= t->n) t->n = fd + 1;
}

/* Запустить процесс: app + cmd, окружение (UTF-16 блок или NULL),
 * таблица дескрипторов, дополнительные наследуемые описатели. */
static int create_proc(const wchar_t *app, wchar_t *cmd, wchar_t *env, fdtab *t,
                       HANDLE *extra, int nextra, DWORD flags, PROCESS_INFORMATION *pi)
{
    HANDLE self = GetCurrentProcess();
    int n = t->n;
    HANDLE *dups = malloc(sizeof(HANDLE) * (n + nextra + 1));
    int nd = 0;
    size_t reslen = 4 + n + n * sizeof(HANDLE);
    uint8_t *res = calloc(1, reslen);
    memcpy(res, &n, 4);
    for (int fd = 0; fd < n; fd++) {
        HANDLE d = INVALID_HANDLE_VALUE;
        uint8_t fl = 0;
        if (t->flags[fd] && DuplicateHandle(self, t->h[fd], self, &d, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
            DWORD ty = GetFileType(d);
            fl = FOPEN | (ty == FILE_TYPE_PIPE ? FPIPE : 0) | (ty == FILE_TYPE_CHAR ? FDEV : 0);
            dups[nd++] = d;
        } else d = INVALID_HANDLE_VALUE;
        t->h[fd] = d;       /* дальше таблица описывает копии */
        res[4 + fd] = fl;
        memcpy(res + 4 + n + fd * sizeof(HANDLE), &d, sizeof d);
    }
    for (int i = 0; i < nextra; i++) dups[nd++] = extra[i];

    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si.StartupInfo;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput  = n > 0 ? t->h[0] : INVALID_HANDLE_VALUE;
    si.StartupInfo.hStdOutput = n > 1 ? t->h[1] : INVALID_HANDLE_VALUE;
    si.StartupInfo.hStdError  = n > 2 ? t->h[2] : INVALID_HANDLE_VALUE;
    si.StartupInfo.cbReserved2 = (WORD)reslen;
    si.StartupInfo.lpReserved2 = res;

    /* Список наследуемых описателей: только наши копии (Vista+) */
    SIZE_T asz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
    LPPROC_THREAD_ATTRIBUTE_LIST al = asz ? malloc(asz) : NULL;
    int use_list = al && nd > 0 && InitializeProcThreadAttributeList(al, 1, 0, &asz)
                   && UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                dups, nd * sizeof(HANDLE), NULL, NULL);
    BOOL ok = FALSE;
    if (use_list) {
        si.StartupInfo.cb = sizeof si;
        si.lpAttributeList = al;
        ok = CreateProcessW(app, cmd, NULL, NULL, TRUE,
                            flags | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                            env, NULL, &si.StartupInfo, pi);
        DeleteProcThreadAttributeList(al);
    }
    if (!ok) {
        si.StartupInfo.cb = sizeof si.StartupInfo;
        ok = CreateProcessW(app, cmd, NULL, NULL, TRUE, flags | CREATE_UNICODE_ENVIRONMENT,
                            env, NULL, &si.StartupInfo, pi);
    }
    DWORD err = GetLastError();
    for (int i = 0; i < nd - nextra; i++) CloseHandle(dups[i]);
    free(dups); free(res); free(al);
    if (!ok) { libsys_set_errno_from_win32(err); return -1; }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Командная строка и окружение Windows                                */
/* ------------------------------------------------------------------ */

typedef struct { wchar_t *p; size_t n, cap; } wbuf;

static void wb_put(wbuf *b, const wchar_t *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->p = realloc(b->p, b->cap * sizeof(wchar_t));
    }
    memcpy(b->p + b->n, s, n * sizeof(wchar_t));
    b->n += n;
    b->p[b->n] = 0;
}
static void wb_c(wbuf *b, wchar_t c) { wb_put(b, &c, 1); }
static void wb_s(wbuf *b, const wchar_t *s) { wb_put(b, s, wcslen(s)); }

/* Аргумент по правилам CommandLineToArgvW / msvcrt */
static void wb_arg(wbuf *b, const wchar_t *a)
{
    if (b->n) wb_c(b, L' ');
    if (*a && !wcspbrk(a, L" \t\n\v\"")) { wb_s(b, a); return; }
    wb_c(b, L'"');
    for (const wchar_t *p = a;; p++) {
        int bs = 0;
        while (*p == L'\\') { p++; bs++; }
        if (!*p) { for (int i = 0; i < bs * 2; i++) wb_c(b, L'\\'); break; }
        if (*p == L'"') { for (int i = 0; i < bs * 2 + 1; i++) wb_c(b, L'\\'); }
        else for (int i = 0; i < bs; i++) wb_c(b, L'\\');
        wb_c(b, *p);
    }
    wb_c(b, L'"');
}

static void wb_arg8(wbuf *b, const char *a) { wchar_t *w = u8_to_w(a); wb_arg(b, w); free(w); }

static int env_has(char *const envp[], const char *name)
{
    size_t n = strlen(name);
    for (int i = 0; envp && envp[i]; i++)
        if (!strncmp(envp[i], name, n) && envp[i][n] == '=') return 1;
    return 0;
}

/* Блок окружения для потомка. win_path: подставить PATH Windows (для .exe) */
static wchar_t *make_env(char *const envp[], int win_path)
{
    wbuf b = {0};
    for (int i = 0; envp && envp[i]; i++) {
        if (!strncmp(envp[i], "MACLOAD_CHILD=", 14)) continue;
        if (win_path && !strncmp(envp[i], "PATH=", 5)) continue;
        wchar_t *w = u8_to_w(envp[i]);
        wb_put(&b, w, wcslen(w) + 1);
        free(w);
    }
    if (!env_has(envp, "MACLOAD_ROOT") && posixfs_root()) {
        wb_s(&b, L"MACLOAD_ROOT=");
        wb_put(&b, posixfs_root(), wcslen(posixfs_root()) + 1);
    }
    if (win_path) {
        const char *wp = libsys_getenv("MACLOAD_WINPATH");
        if (wp) {
            wchar_t *w = u8_to_w(wp);
            wb_s(&b, L"PATH=");
            wb_put(&b, w, wcslen(w) + 1);
            free(w);
        }
    }
    wb_put(&b, L"MACLOAD_CHILD=1", 16);
    wchar_t num[48];
    if (sig_ignored_mask()) { swprintf(num, 48, L"MACLOAD_SIGIGN=%lx", (unsigned long)sig_ignored_mask()); wb_put(&b, num, wcslen(num) + 1); }
    if (sig_blocked_mask()) { swprintf(num, 48, L"MACLOAD_SIGMASK=%lx", (unsigned long)sig_blocked_mask()); wb_put(&b, num, wcslen(num) + 1); }
    wb_c(&b, 0);
    return b.p;
}

/* ------------------------------------------------------------------ */
/* Запуск программы (общая часть exec и posix_spawn)                   */
/* ------------------------------------------------------------------ */

static int is_macho(const uint8_t *h, DWORD n)
{
    if (n < 4) return 0;
    uint32_t m = h[0] | h[1] << 8 | h[2] << 16 | (uint32_t)h[3] << 24;
    return m == 0xfeedfacf || m == 0xfeedface || m == 0xbebafeca || m == 0xbfbafeca;
}

static int spawn_image(const char *path, char *const argv[], char *const envp[], fdtab *ft,
                       DWORD flags, PROCESS_INFORMATION *pi, int depth)
{
    if (!path || !*path) { SET_ERRNO(M_ENOENT); return -1; }
    if (depth > 4) { SET_ERRNO(M_ENOEXEC); return -1; }
    wchar_t *wp = path_to_win(path);
    DWORD attr = GetFileAttributesW(wp);
    if (attr == INVALID_FILE_ATTRIBUTES) { libsys_set_errno_from_win32(GetLastError()); free(wp); return -1; }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) { SET_ERRNO(M_EACCES); free(wp); return -1; }
    uint8_t head[512];
    DWORD got = 0;
    HANDLE f = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { libsys_set_errno_from_win32(GetLastError()); free(wp); return -1; }
    ReadFile(f, head, sizeof head - 1, &got, NULL);
    CloseHandle(f);
    head[got] = 0;

    if (got >= 2 && head[0] == '#' && head[1] == '!') {
        /* #!интерпретатор [один аргумент] */
        char *s = (char *)head + 2, *e;
        while (*s == ' ' || *s == '\t') s++;
        e = s;
        while (*e && *e != ' ' && *e != '\t' && *e != '\n' && *e != '\r') e++;
        char interp[512], arg[512];
        snprintf(interp, sizeof interp, "%.*s", (int)(e - s), s);
        while (*e == ' ' || *e == '\t') e++;
        char *ae = e;
        while (*ae && *ae != '\n' && *ae != '\r') ae++;
        while (ae > e && (ae[-1] == ' ' || ae[-1] == '\t')) ae--;
        snprintf(arg, sizeof arg, "%.*s", (int)(ae - e), e);
        free(wp);
        if (!interp[0]) { SET_ERRNO(M_ENOEXEC); return -1; }
        int argc = 0;
        while (argv && argv[argc]) argc++;
        char **nv = calloc(argc + 4, sizeof(char *));
        int k = 0;
        nv[k++] = interp;
        if (arg[0]) nv[k++] = arg;
        nv[k++] = (char *)path;
        for (int i = 1; i < argc; i++) nv[k++] = argv[i];
        int r = spawn_image(interp, nv, envp, ft, flags, pi, depth + 1);
        free(nv);
        return r;
    }

    wbuf cmd = {0};
    const wchar_t *app;
    int win = 0;
    if (is_macho(head, got)) {
        app = self_exe();
        wb_arg(&cmd, app);
        wb_arg(&cmd, L"--argv0");
        wb_arg8(&cmd, argv && argv[0] ? argv[0] : path);
        wb_arg(&cmd, L"--");
        wb_arg8(&cmd, path);
        for (int i = 1; argv && argv[0] && argv[i]; i++) wb_arg8(&cmd, argv[i]);
    } else if (got >= 2 && head[0] == 'M' && head[1] == 'Z') {
        app = wp;
        win = 1;
        if (argv && argv[0]) for (int i = 0; argv[i]; i++) wb_arg8(&cmd, argv[i]);
        else wb_arg(&cmd, wp);
    } else {
        free(wp);
        SET_ERRNO(M_ENOEXEC);
        return -1;
    }
    wchar_t *env = make_env(envp ? envp : libsys_environ(), win);
    int r = create_proc(app, cmd.p, env, ft, NULL, 0, flags, pi);
    free(env); free(cmd.p); free(wp);
    return r;
}

static void add_kid(int pid, HANDLE h)
{
    if (g_nkids < (int)(sizeof g_kids / sizeof g_kids[0])) {
        g_kids[g_nkids].pid = pid;
        g_kids[g_nkids].h = h;
        g_kids[g_nkids].notified = 0;
        g_nkids++;
    } else CloseHandle(h);
}

/* Для SIGCHLD: сколько потомков завершилось с прошлого вызова */
int proc_poll_exited(void)
{
    int n = 0;
    for (int i = 0; i < g_nkids; i++)
        if (!g_kids[i].notified && WaitForSingleObject(g_kids[i].h, 0) == WAIT_OBJECT_0) {
            g_kids[i].notified = 1;
            n++;
        }
    return n;
}

int proc_child_handles(void **hs, int max)
{
    int n = 0;
    for (int i = 0; i < g_nkids && n < max; i++)
        if (!g_kids[i].notified) hs[n++] = g_kids[i].h;
    return n;
}

/* Код выхода процесса Windows -> статус wait() macOS */
static int status_of(DWORD code)
{
    if ((code & 0xFFFF0000u) == SIG_EXIT_MARK) return (int)(code & 0x7f);
    switch (code) {
    case 0xC000013A: return 2;                    /* Ctrl+C          -> SIGINT  */
    case 0xC0000005: case 0xC00000FD: return 11;  /* access violation -> SIGSEGV */
    case 0xC000001D: case 0xC0000096: return 4;   /* SIGILL  */
    case 0xC0000094: case 0xC000008E: return 8;   /* SIGFPE  */
    case 0xC0000409: return 6;                    /* SIGABRT */
    default: return (int)((code & 0xff) << 8);
    }
}

/* Код, с которым выйти процессу верхнего уровня, если ждали потомка */
int exec_wait_exit_code(unsigned long code)
{
    int st = status_of((DWORD)code);
    if ((st & 0x7f) == 0) return (st >> 8) & 0xff;
    return g_is_child ? (int)(SIG_EXIT_MARK | (st & 0x7f)) : 128 + (st & 0x7f);
}

/* ------------------------------------------------------------------ */
/* exec                                                                */
/* ------------------------------------------------------------------ */

static int do_exec(const char *path, char *const argv[], char *const envp[], fdtab *ft)
{
    PROCESS_INFORMATION pi;
    fflush(NULL);
    if (spawn_image(path, argv, envp, ft, CREATE_SUSPENDED, &pi, 0) < 0) return -1;

    /* Если нас (ждущего) убьют — пусть умрёт и программа */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                              JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
        AssignProcessToJobObject(job, pi.hProcess);
    }
    sig_forward_to(pi.dwProcessId);         /* сигналы нам — ей */
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    /* Свои дескрипторы закрываем: иначе, например, конвейер не увидит конца данных */
    for (int fd = 0; fd < MAXFD; fd++)
        if (_get_osfhandle(fd) != -1) _close(fd);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    console_restore();
    ExitProcess(g_is_child ? code : (DWORD)exec_wait_exit_code(code));
}

SYSV static int m_execve(const char *path, char *const argv[], char *const envp[])
{
    fdtab *ft = malloc(sizeof *ft);
    fdtab_current(ft, 1);
    do_exec(path, argv, envp, ft);
    free(ft);
    return -1;
}

SYSV static int m_execv(const char *path, char *const argv[])
{
    return m_execve(path, argv, libsys_environ());
}

/* Поиск в PATH (для execvp, posix_spawnp) */
static char *search_path(const char *file)
{
    if (strchr(file, '/')) return strdup(file);
    const char *p = libsys_getenv("PATH");
    if (!p) p = "/usr/bin:/bin";
    size_t fl = strlen(file);
    while (1) {
        const char *e = strchr(p, ':');
        size_t dl = e ? (size_t)(e - p) : strlen(p);
        char *cand = malloc(dl + fl + 3);
        if (dl) { memcpy(cand, p, dl); cand[dl] = '/'; memcpy(cand + dl + 1, file, fl + 1); }
        else memcpy(cand, file, fl + 1);
        wchar_t *w = path_to_win(cand);
        DWORD a = GetFileAttributesW(w);
        free(w);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return cand;
        free(cand);
        if (!e) break;
        p = e + 1;
    }
    return NULL;
}

SYSV static int m_execvp(const char *file, char *const argv[])
{
    char *p = search_path(file);
    if (!p) { SET_ERRNO(M_ENOENT); return -1; }
    m_execve(p, argv, libsys_environ());
    free(p);
    return -1;
}

/* execl/execlp/execle — вариадические: thunks.S сохраняет регистры */
static char **collect_args(uint64_t *regs, uint8_t *ovf, int first, int *next)
{
    int cap = 16, n = 0, k = first;
    char **v = malloc(cap * sizeof(char *));
    for (;; k++) {
        char *a = (char *)(k < 6 ? regs[k] : ((uint64_t *)ovf)[k - 6]);
        if (n + 1 >= cap) v = realloc(v, (cap *= 2) * sizeof(char *));
        v[n++] = a;
        if (!a) break;
    }
    if (next) *next = k + 1;
    return v;
}
static uint64_t arg_at(uint64_t *regs, uint8_t *ovf, int k) { return k < 6 ? regs[k] : ((uint64_t *)ovf)[k - 6]; }

int impl_execl(uint64_t *regs, uint8_t *ovf)
{
    char **v = collect_args(regs, ovf, 1, NULL);
    m_execve((const char *)regs[0], v, libsys_environ());
    free(v);
    return -1;
}
int impl_execlp(uint64_t *regs, uint8_t *ovf)
{
    char **v = collect_args(regs, ovf, 1, NULL);
    m_execvp((const char *)regs[0], v);
    free(v);
    return -1;
}
int impl_execle(uint64_t *regs, uint8_t *ovf)
{
    int next;
    char **v = collect_args(regs, ovf, 1, &next);
    m_execve((const char *)regs[0], v, (char *const *)arg_at(regs, ovf, next));
    free(v);
    return -1;
}
int thunk_execl(void), thunk_execlp(void), thunk_execle(void);

/* ------------------------------------------------------------------ */
/* posix_spawn                                                         */
/* ------------------------------------------------------------------ */

enum { FA_CLOSE, FA_DUP2, FA_OPEN, FA_INHERIT };
typedef struct { int op, fd, newfd, oflag, mode; char *path; } fa_item;
typedef struct { int n, cap; fa_item *a; } spawn_fa;
typedef struct { short flags; int pgroup; } spawn_attr;

#define POSIX_SPAWN_SETEXEC 0x40

SYSV static int m_posix_spawn_file_actions_init(spawn_fa **fa) { *fa = calloc(1, sizeof **fa); return *fa ? 0 : M_ENOMEM; }
SYSV static int m_posix_spawn_file_actions_destroy(spawn_fa **fa)
{
    if (*fa) {
        for (int i = 0; i < (*fa)->n; i++) free((*fa)->a[i].path);
        free((*fa)->a); free(*fa); *fa = NULL;
    }
    return 0;
}
static fa_item *fa_add(spawn_fa *fa)
{
    if (fa->n >= fa->cap) fa->a = realloc(fa->a, (fa->cap = fa->cap ? fa->cap * 2 : 8) * sizeof(fa_item));
    fa_item *it = &fa->a[fa->n++];
    memset(it, 0, sizeof *it);
    return it;
}
SYSV static int m_posix_spawn_file_actions_addclose(spawn_fa **fa, int fd)
{ if (fd < 0 || fd >= MAXFD) return M_EBADF; fa_item *i = fa_add(*fa); i->op = FA_CLOSE; i->fd = fd; return 0; }
SYSV static int m_posix_spawn_file_actions_adddup2(spawn_fa **fa, int fd, int nfd)
{ if (fd < 0 || nfd < 0 || nfd >= MAXFD) return M_EBADF; fa_item *i = fa_add(*fa); i->op = FA_DUP2; i->fd = fd; i->newfd = nfd; return 0; }
SYSV static int m_posix_spawn_file_actions_addinherit_np(spawn_fa **fa, int fd)
{ if (fd < 0 || fd >= MAXFD) return M_EBADF; fa_item *i = fa_add(*fa); i->op = FA_INHERIT; i->fd = fd; return 0; }
SYSV static int m_posix_spawn_file_actions_addopen(spawn_fa **fa, int fd, const char *path, int oflag, int mode)
{
    if (fd < 0 || fd >= MAXFD) return M_EBADF;
    fa_item *i = fa_add(*fa);
    i->op = FA_OPEN; i->fd = fd; i->path = strdup(path); i->oflag = oflag; i->mode = mode;
    return 0;
}

SYSV static int m_posix_spawnattr_init(spawn_attr **a) { *a = calloc(1, sizeof **a); return *a ? 0 : M_ENOMEM; }
SYSV static int m_posix_spawnattr_destroy(spawn_attr **a) { free(*a); *a = NULL; return 0; }
SYSV static int m_posix_spawnattr_setflags(spawn_attr **a, short f) { (*a)->flags = f; return 0; }
SYSV static int m_posix_spawnattr_getflags(spawn_attr **a, short *f) { *f = (*a)->flags; return 0; }
SYSV static int m_posix_spawnattr_setpgroup(spawn_attr **a, int g) { (*a)->pgroup = g; return 0; }
SYSV static int m_posix_spawnattr_getpgroup(spawn_attr **a, int *g) { *g = (*a)->pgroup; return 0; }
SYSV static int m_posix_spawnattr_setsigmask(spawn_attr **a, const void *m) { return 0; }
SYSV static int m_posix_spawnattr_setsigdefault(spawn_attr **a, const void *m) { return 0; }

SYSV static int m_posix_spawn(int *pid, const char *path, spawn_fa **fap, spawn_attr **attrp,
                              char *const argv[], char *const envp[])
{
    fdtab *ft = malloc(sizeof *ft);
    fdtab_current(ft, 1);
    int opened[64], nopened = 0, err = 0;
    spawn_fa *fa = fap ? *fap : NULL;
    for (int k = 0; fa && k < fa->n && !err; k++) {
        fa_item *it = &fa->a[k];
        switch (it->op) {
        case FA_CLOSE: fdtab_set(ft, it->fd, INVALID_HANDLE_VALUE); break;
        case FA_DUP2:
            if (it->fd >= ft->n || !ft->flags[it->fd]) { err = M_EBADF; break; }
            fdtab_set(ft, it->newfd, ft->h[it->fd]);
            break;
        case FA_INHERIT: {
            intptr_t h = _get_osfhandle(it->fd);
            if (h == -1) { err = M_EBADF; break; }
            fdtab_set(ft, it->fd, (HANDLE)h);
            break;
        }
        case FA_OPEN: {
            int fd = libsys_open(it->path, it->oflag, it->mode);
            if (fd < 0) { err = *libsys_errno_ptr(); break; }
            if (nopened < 64) opened[nopened++] = fd;
            fdtab_set(ft, it->fd, (HANDLE)_get_osfhandle(fd));
            break;
        }
        }
    }
    int r = 0;
    if (!err) {
        if (attrp && *attrp && ((*attrp)->flags & POSIX_SPAWN_SETEXEC)) {
            do_exec(path, argv, envp, ft);
            err = *libsys_errno_ptr();
        } else {
            PROCESS_INFORMATION pi;
            fflush(NULL);
            if (spawn_image(path, argv, envp, ft, 0, &pi, 0) < 0) err = *libsys_errno_ptr();
            else {
                CloseHandle(pi.hThread);
                add_kid((int)pi.dwProcessId, pi.hProcess);
                if (pid) *pid = (int)pi.dwProcessId;
            }
        }
    }
    for (int i = 0; i < nopened; i++) _close(opened[i]);
    free(ft);
    r = err;
    return r;
}

SYSV static int m_posix_spawnp(int *pid, const char *file, spawn_fa **fa, spawn_attr **attr,
                               char *const argv[], char *const envp[])
{
    char *p = search_path(file);
    if (!p) return M_ENOENT;
    int r = m_posix_spawn(pid, p, fa, attr, argv, envp);
    free(p);
    return r;
}

/* ------------------------------------------------------------------ */
/* fork                                                                */
/* ------------------------------------------------------------------ */

int m_fork(void);                       /* thunks.S: сохраняет регистры и зовёт fork_parent */
void fork_resume(struct fork_ctx *c) __attribute__((noreturn));

int fork_parent(void)
{
    uintptr_t rsp = g_fork_ctx.rsp;
    if (!vm_fork_ready() || rsp < g_stack_lo || rsp > g_stack_hi) {
        SET_ERRNO(M_ENOSYS);            /* fork не из главного потока программы */
        return -1;
    }
    g_fork_ctx.ts = ts_get();
    fflush(NULL);       /* буферы stdio (msvcrt) в потомка не попадут */

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE ev[2];
    ev[0] = CreateEventW(&sa, TRUE, FALSE, NULL);   /* потомок готов */
    ev[1] = CreateEventW(&sa, TRUE, FALSE, NULL);   /* память скопирована */
    wchar_t num[64];
    wbuf cmd = {0};
    wb_arg(&cmd, self_exe());
    wb_arg(&cmd, L"--fork-child");
    swprintf(num, 64, L"%llx", (unsigned long long)vm_base()); wb_arg(&cmd, num);
    swprintf(num, 64, L"%llx", (unsigned long long)(uintptr_t)ev[0]); wb_arg(&cmd, num);
    swprintf(num, 64, L"%llx", (unsigned long long)(uintptr_t)ev[1]); wb_arg(&cmd, num);

    fdtab *ft = malloc(sizeof *ft);
    fdtab_current(ft, 0);
    PROCESS_INFORMATION pi;
    int r = create_proc(self_exe(), cmd.p, NULL, ft, ev, 2, 0, &pi);
    free(ft); free(cmd.p);
    if (r < 0) { CloseHandle(ev[0]); CloseHandle(ev[1]); SET_ERRNO(M_EAGAIN); return -1; }

    HANDLE w[2] = { ev[0], pi.hProcess };
    DWORD wr = WaitForMultipleObjects(2, w, FALSE, 60000);
    int ok = wr == WAIT_OBJECT_0 &&
             vm_copy_to(pi.hProcess, g_stack_lo, rsp > g_stack_lo + 4096 ? rsp - 4096 : g_stack_lo) == 0;
    if (ok) SetEvent(ev[1]);
    else {
        if (g_verbose) fprintf(stderr, "[macload] fork: потомок не принял память (%lu)\n", GetLastError());
        TerminateProcess(pi.hProcess, 127);
    }
    CloseHandle(ev[0]); CloseHandle(ev[1]);
    CloseHandle(pi.hThread);
    if (!ok) { CloseHandle(pi.hProcess); SET_ERRNO(M_EAGAIN); return -1; }
    add_kid((int)pi.dwProcessId, pi.hProcess);
    return (int)pi.dwProcessId;
}

/* Потомок: macload.exe --fork-child <арена> <готов> <начать>. Не возвращается. */
int fork_child_main(int argc, char **argv_unused)
{
    (void)argv_unused;
    int wargc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargc < 5) ExitProcess(127);
    uintptr_t base = (uintptr_t)wcstoull(wargv[2], NULL, 16);
    HANDLE ready = (HANDLE)(uintptr_t)wcstoull(wargv[3], NULL, 16);
    HANDLE go    = (HANDLE)(uintptr_t)wcstoull(wargv[4], NULL, 16);
    LocalFree(wargv);
    if (vm_init(base) < 0) ExitProcess(127);
    SetEvent(ready);
    if (WaitForSingleObject(go, 120000) != WAIT_OBJECT_0) ExitProcess(127);
    CloseHandle(ready); CloseHandle(go);

    /* Память — копия родительской. Чиним то, что принадлежит процессу. */
    g_is_child = 1;
    g_nkids = 0;                     /* чужие дети нам не дети */
    ts_set(g_fork_ctx.ts);
    pthread_after_fork_child();
    sig_after_fork_child();
    sock_init();
    _setmode(0, _O_BINARY); _setmode(1, _O_BINARY); _setmode(2, _O_BINARY);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    tib->StackBase = (void *)g_stack_hi;
    tib->StackLimit = (void *)g_stack_lo;
    fork_resume(&g_fork_ctx);
}

/* ------------------------------------------------------------------ */
/* wait                                                                */
/* ------------------------------------------------------------------ */

#define WNOHANG 1

static void kid_remove(int i)
{
    CloseHandle(g_kids[i].h);
    g_kids[i] = g_kids[--g_nkids];
}

static int do_wait(int pid, int *status, int options, void *rusage)
{
    if (rusage) memset(rusage, 0, 144);
    int idx = -1;
    if (pid > 0) {
        for (int i = 0; i < g_nkids; i++) if (g_kids[i].pid == pid) idx = i;
        if (idx < 0) { SET_ERRNO(M_ECHILD); return -1; }
        DWORD r = sig_wait(1, &g_kids[idx].h, (options & WNOHANG) ? 0 : INFINITE);
        if (r == (DWORD)-1) { SET_ERRNO(M_EINTR); return -1; }
        if (r == WAIT_TIMEOUT) return 0;
    } else {
        /* -1, 0, -pgid: группы процессов не различаем — любой потомок */
        if (!g_nkids) { SET_ERRNO(M_ECHILD); return -1; }
        HANDLE hs[MAXIMUM_WAIT_OBJECTS];
        int n = g_nkids < MAXIMUM_WAIT_OBJECTS - 1 ? g_nkids : MAXIMUM_WAIT_OBJECTS - 1;
        for (int i = 0; i < n; i++) hs[i] = g_kids[i].h;
        DWORD r = sig_wait(n, hs, (options & WNOHANG) ? 0 : INFINITE);
        if (r == (DWORD)-1) { SET_ERRNO(M_EINTR); return -1; }
        if (r == WAIT_TIMEOUT) return 0;
        if (r >= WAIT_OBJECT_0 + (DWORD)n) { SET_ERRNO(M_EINVAL); return -1; }
        idx = (int)(r - WAIT_OBJECT_0);
    }
    DWORD code = 0;
    GetExitCodeProcess(g_kids[idx].h, &code);
    int got = g_kids[idx].pid;
    if (status) *status = status_of(code);
    kid_remove(idx);
    return got;
}

SYSV static int m_waitpid(int pid, int *st, int opt) { return do_wait(pid, st, opt, NULL); }
SYSV static int m_wait(int *st) { return do_wait(-1, st, 0, NULL); }
SYSV static int m_wait3(int *st, int opt, void *ru) { return do_wait(-1, st, opt, ru); }
SYSV static int m_wait4(int pid, int *st, int opt, void *ru) { return do_wait(pid, st, opt, ru); }

/* ------------------------------------------------------------------ */
/* kill, идентификаторы                                                */
/* ------------------------------------------------------------------ */

static int kill_one(int pid, int sig)
{
    if (pid == (int)GetCurrentProcessId()) return sig_raise_self(sig);
    if (sig != 0 && sig_send(pid, sig) == 0) return 0;     /* процесс macload: сам решит */
    HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) { SET_ERRNO(GetLastError() == ERROR_ACCESS_DENIED ? M_EPERM : M_ESRCH); return -1; }
    DWORD code;
    if (GetExitCodeProcess(h, &code) && code != STILL_ACTIVE) { CloseHandle(h); SET_ERRNO(M_ESRCH); return -1; }
    int r = 0;
    if (sig != 0 && !sig_default_ignored(sig))
        if (!TerminateProcess(h, SIG_EXIT_MARK | (unsigned)sig)) { SET_ERRNO(M_EPERM); r = -1; }
    CloseHandle(h);
    return r;
}

SYSV static int m_kill(int pid, int sig)
{
    if (sig < 0 || sig > 31) { SET_ERRNO(M_EINVAL); return -1; }
    if (pid > 0) return kill_one(pid, sig);
    /* группа процессов: все наши потомки */
    int any = 0;
    for (int i = 0; i < g_nkids; i++)
        if (kill_one(g_kids[i].pid, sig) == 0) any = 1;
    if (pid == 0 || pid == -1) return 0;
    if (!any) { SET_ERRNO(M_ESRCH); return -1; }
    return 0;
}
SYSV static int m_killpg(int pg, int sig) { return m_kill(pg > 1 ? -pg : pg, sig); }

typedef LONG (NTAPI *nqip_t)(HANDLE, int, void *, ULONG, ULONG *);
SYSV static int m_getppid(void)
{
    struct { void *r1, *peb, *r2[2]; ULONG_PTR pid, ppid; } pbi;
    nqip_t q = (nqip_t)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationProcess");
    if (q && q(GetCurrentProcess(), 0, &pbi, sizeof pbi, NULL) == 0) return (int)pbi.ppid;
    return 1;
}
SYSV static int m_getpgrp(void) { return (int)GetCurrentProcessId(); }
SYSV static int m_getpgid(int pid) { return pid ? pid : (int)GetCurrentProcessId(); }
SYSV static int m_setpgid(int pid, int pg) { return 0; }
SYSV static int m_setsid(void) { return (int)GetCurrentProcessId(); }
SYSV static int m_getsid(int pid) { return pid ? pid : (int)GetCurrentProcessId(); }

/* ------------------------------------------------------------------ */
/* Дескрипторы: pipe, dup, fcntl                                       */
/* ------------------------------------------------------------------ */

SYSV static int m_pipe(int fds[2])
{
    if (_pipe(fds, 65536, _O_BINARY | _O_NOINHERIT) < 0) { SET_ERRNO(M_EMFILE); return -1; }
    fd_set_cloexec(fds[0], 0);
    fd_set_cloexec(fds[1], 0);
    return 0;
}

SYSV static int m_dup(int fd)
{
    int r = _dup(fd);
    if (r < 0) { SET_ERRNO(M_EBADF); return -1; }
    fd_noinherit(r);
    sock_dup(fd, r);
    dirfd_dup(fd, r);
    fd_set_cloexec(r, 0);
    fd_set_nonblock(r, fd_nonblock(fd));
    return r;
}

SYSV static int m_dup2(int fd, int nfd)
{
    if (_get_osfhandle(fd) == -1 || nfd < 0 || nfd >= MAXFD) { SET_ERRNO(M_EBADF); return -1; }
    if (fd == nfd) return nfd;
    if (sock_is(nfd)) sock_forget(nfd);
    if (_dup2(fd, nfd) < 0) { SET_ERRNO(M_EBADF); return -1; }
    fd_noinherit(nfd);
    sock_dup(fd, nfd);
    dirfd_dup(fd, nfd);
    fd_set_cloexec(nfd, 0);
    fd_set_nonblock(nfd, fd_nonblock(fd));
    return nfd;
}

#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define F_DUPFD_CLOEXEC 67

SYSV static int m_fcntl(int fd, int cmd, long arg)
{
    if (_get_osfhandle(fd) == -1) { SET_ERRNO(M_EBADF); return -1; }
    switch (cmd) {
    case F_DUPFD: case F_DUPFD_CLOEXEC:
        for (int k = arg < 0 ? 0 : (int)arg; k < MAXFD; k++)
            if (_get_osfhandle(k) == -1) {
                if (_dup2(fd, k) < 0) break;
                fd_noinherit(k);
                sock_dup(fd, k);
                dirfd_dup(fd, k);
                fd_set_cloexec(k, cmd == F_DUPFD_CLOEXEC);
                fd_set_nonblock(k, fd_nonblock(fd));
                return k;
            }
        SET_ERRNO(M_EMFILE);
        return -1;
    case F_GETFD: return fd < MAXFD ? g_cloexec[fd] : 0;
    case F_SETFD: fd_set_cloexec(fd, (int)(arg & 1)); return 0;
    case F_GETFL: {
        if (sock_is(fd)) return sock_getfl(fd);
        /* режим доступа не узнать — отвечаем «чтение и запись» */
        DWORD ty = GetFileType((HANDLE)_get_osfhandle(fd));
        (void)ty;
        return 2 | (fd_nonblock(fd) ? 4 : 0);
    }
    case F_SETFL:
        if (sock_is(fd)) return sock_setfl(fd, arg);
        fd_set_nonblock(fd, (arg & 4) != 0);             /* O_NONBLOCK macOS = 4 */
        return 0;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ */

void proc_init(void)
{
    sig_init();
    sock_init();
    /* Признак «нас запустил macload» — и убрать его из окружения программы */
    wchar_t v[8];
    if (GetEnvironmentVariableW(L"MACLOAD_CHILD", v, 8)) {
        g_is_child = 1;
        SetEnvironmentVariableW(L"MACLOAD_CHILD", NULL);
    }
    /* PATH Windows (C:\...;C:\...) программе macOS бесполезен: даём
     * привычный, а исходный сохраняем для запуска .exe */
    DWORD n = GetEnvironmentVariableW(L"PATH", NULL, 0);
    wchar_t *p = n ? malloc(n * sizeof(wchar_t)) : NULL;
    if (p && GetEnvironmentVariableW(L"PATH", p, n) && (wcschr(p, L';') || wcschr(p, L'\\'))) {
        SetEnvironmentVariableW(L"MACLOAD_WINPATH", p);
        SetEnvironmentVariableW(L"PATH", L"/opt/local/bin:/opt/local/sbin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    } else if (!n) SetEnvironmentVariableW(L"PATH", L"/opt/local/bin:/opt/local/sbin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    free(p);
}


/* ------------------------------------------------------------------ */
/* system, popen, pclose: через /bin/sh -c                             */
/* ------------------------------------------------------------------ */

SYSV static int m_system(const char *cmd)
{
    if (!cmd) return 1;                      /* оболочка есть */
    char *argv[] = { "sh", "-c", (char *)cmd, NULL };
    int pid = 0, st = 0;
    int e = m_posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, libsys_environ());
    if (e == M_ENOENT) e = m_posix_spawn(&pid, "/usr/local/bin/bash", NULL, NULL, argv, libsys_environ());
    if (e) { st = 127 << 8; return st; }
    if (do_wait(pid, &st, 0, NULL) < 0) return -1;
    return st;
}

static struct { void *f; int pid; } g_popen[64];

SYSV static void *m_popen(const char *cmd, const char *mode)
{
    if (!cmd || !mode || (mode[0] != 'r' && mode[0] != 'w')) { SET_ERRNO(M_EINVAL); return NULL; }
    int rd = mode[0] == 'r', fds[2];
    if (m_pipe(fds) < 0) return NULL;
    int mine = rd ? fds[0] : fds[1], theirs = rd ? fds[1] : fds[0], target = rd ? 1 : 0;
    spawn_fa *fa = NULL;
    m_posix_spawn_file_actions_init(&fa);
    m_posix_spawn_file_actions_adddup2(&fa, theirs, target);
    m_posix_spawn_file_actions_addclose(&fa, mine);
    if (theirs != target) m_posix_spawn_file_actions_addclose(&fa, theirs);
    char *argv[] = { "sh", "-c", (char *)cmd, NULL };
    int pid = 0;
    int e = m_posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, libsys_environ());
    free(fa->a); free(fa);
    _close(theirs);
    if (e) { _close(mine); SET_ERRNO(e); return NULL; }
    FILE *u = _fdopen(mine, rd ? "rb" : "wb");
    if (!u) { _close(mine); SET_ERRNO(M_EBADF); return NULL; }
    void *f = mf_wrap(u, mode);
    for (int i = 0; i < 64; i++) if (!g_popen[i].f) { g_popen[i].f = f; g_popen[i].pid = pid; break; }
    return f;
}

SYSV static int m_pclose(void *f)
{
    int pid = 0;
    for (int i = 0; i < 64; i++) if (g_popen[i].f == f) { pid = g_popen[i].pid; g_popen[i].f = NULL; }
    FILE *u = mf_u(f);
    if (!u || !pid) { SET_ERRNO(M_ECHILD); return -1; }
    fclose(u);
    mf_release(f);
    int st = 0;
    if (do_wait(pid, &st, 0, NULL) < 0) return -1;
    return st;
}

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry process_shims[] = {
    F(_fork, m_fork), F(_vfork, m_fork),
    F(_execve, m_execve), F(_execv, m_execv), F(_execvp, m_execvp),
    F(_execl, thunk_execl), F(_execlp, thunk_execlp), F(_execle, thunk_execle),
    F(_posix_spawn, m_posix_spawn), F(_posix_spawnp, m_posix_spawnp),
    F(_posix_spawn_file_actions_init, m_posix_spawn_file_actions_init),
    F(_posix_spawn_file_actions_destroy, m_posix_spawn_file_actions_destroy),
    F(_posix_spawn_file_actions_addclose, m_posix_spawn_file_actions_addclose),
    F(_posix_spawn_file_actions_adddup2, m_posix_spawn_file_actions_adddup2),
    F(_posix_spawn_file_actions_addopen, m_posix_spawn_file_actions_addopen),
    F(_posix_spawn_file_actions_addinherit_np, m_posix_spawn_file_actions_addinherit_np),
    F(_posix_spawnattr_init, m_posix_spawnattr_init),
    F(_posix_spawnattr_destroy, m_posix_spawnattr_destroy),
    F(_posix_spawnattr_setflags, m_posix_spawnattr_setflags),
    F(_posix_spawnattr_getflags, m_posix_spawnattr_getflags),
    F(_posix_spawnattr_setpgroup, m_posix_spawnattr_setpgroup),
    F(_posix_spawnattr_getpgroup, m_posix_spawnattr_getpgroup),
    F(_posix_spawnattr_setsigmask, m_posix_spawnattr_setsigmask),
    F(_posix_spawnattr_setsigdefault, m_posix_spawnattr_setsigdefault),
    F(_system, m_system), F(_popen, m_popen), F(_pclose, m_pclose),
    F(_waitpid, m_waitpid), F(_wait, m_wait), F(_wait3, m_wait3), F(_wait4, m_wait4),
    F(_kill, m_kill), F(_killpg, m_killpg),
    F(_getppid, m_getppid), F(_getpgrp, m_getpgrp), F(_getpgid, m_getpgid),
    F(_setpgid, m_setpgid), F(_setsid, m_setsid), F(_getsid, m_getsid),
    F(_pipe, m_pipe), F(_dup, m_dup), F(_dup2, m_dup2), F(_fcntl, m_fcntl),
    { NULL, NULL }
};
