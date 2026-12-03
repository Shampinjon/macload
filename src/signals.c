/*
 * signals.c — сигналы POSIX поверх Windows.
 *
 * В Windows нет асинхронной доставки сигналов в поток, поэтому:
 *   - сигнал помечается «ожидающим» (g_sig_pending), а обработчик
 *     вызывается в безопасной точке — при входе в наши функции и на
 *     выходе из блокирующих (read, waitpid, select, sleep…). Блокирующий
 *     вызов при этом прерывается и возвращает EINTR (или повторяется при
 *     SA_RESTART);
 *   - сигнал с действием по умолчанию «завершить» завершает процесс сразу,
 *     из любого потока (код 0x4D4C0000 | сигнал — см. process.c);
 *   - другой процесс macload получает сигнал через именованную
 *     разделяемую память Local\macload-sig-<pid> и событие: kill() из
 *     process.c сначала пробует этот путь, а для чужих процессов (и SIGKILL)
 *     — TerminateProcess;
 *   - Ctrl+C в консоли — SIGINT; alarm/setitimer — SIGALRM от таймера Windows.
 *
 * Обработчики и маска наследуются при fork (лежат в копируемых переменных),
 * при exec игнорируемые сигналы остаются игнорируемыми (MACLOAD_SIGIGN).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int *libsys_errno_ptr(void);

#define NSIG_MAC 32
#define SIG_DFL_ 0
#define SIG_IGN_ 1
#define SA_RESTART   0x0002
#define SA_RESETHAND 0x0004
#define SA_NODEFER   0x0010
#define SA_SIGINFO   0x0040

#define SIGINT_  2
#define SIGKILL_ 9
#define SIGALRM_ 14
#define SIGCHLD_ 20

typedef struct { uintptr_t handler; uint32_t mask; int32_t flags; } mac_sigaction;   /* 16 байт */

static struct { uintptr_t handler; uint32_t mask; int flags; } g_act[NSIG_MAC + 1];
uint32_t g_sig_blocked;                 /* маска (thunks.S: sigsetjmp) */
static volatile LONG g_sig_pending;

/* у каждого процесса свои */
NOFORK static HANDLE g_sig_event;        /* будит блокирующие ожидания */
NOFORK static HANDLE g_ipc_map, g_ipc_event;
NOFORK static volatile LONG *g_ipc_pending;
NOFORK static HANDLE g_prog_thread;      /* поток программы — для CancelSynchronousIo */
NOFORK static volatile LONG g_in_io;
NOFORK static volatile DWORD g_forward_pid;   /* exec: пересылать сигналы программе */

static uint32_t bit(int s) { return 1u << (s - 1); }

int sig_default_ignored(int s)
{
    return s == 16 || s == 17 || s == 18 || s == 19 || s == SIGCHLD_ || s == 21 || s == 22 ||
           s == 23 || s == 28 || s == 29;
}

/* Обработчик программы для сигнала (0 — нет: по умолчанию или игнор) */
static uintptr_t handler_of(int s) { return (s > 0 && s <= NSIG_MAC) ? g_act[s].handler : 0; }
static int is_handled(int s) { uintptr_t h = handler_of(s); return h != SIG_DFL_ && h != SIG_IGN_; }

HANDLE sig_event(void) { return g_sig_event; }
static void sig_tables_init(void);

/* Есть ли сигнал, который пора доставить */
int sig_deliverable(void)
{
    uint32_t p = (uint32_t)g_sig_pending & ~g_sig_blocked;
    return p != 0;
}

/* Сигнал пришёл «снаружи» (другой поток, процесс, консоль, таймер) */
void sig_raise_async(int s)
{
    if (s <= 0 || s > NSIG_MAC) return;
    if (g_forward_pid && s != SIGKILL_) {           /* мы ждём exec-программу — ей и отдаём */
        sig_send((int)g_forward_pid, s);
        return;
    }
    uintptr_t h = handler_of(s);
    if (s == SIGKILL_ || (h == SIG_DFL_ && !sig_default_ignored(s))) {
        if (!(g_sig_blocked & bit(s)) || s == SIGKILL_) {
            console_restore();
            ExitProcess(g_is_child ? (0x4D4C0000u | (unsigned)s) : 128u + (unsigned)s);
        }
        InterlockedOr(&g_sig_pending, (LONG)bit(s));   /* заблокирован — подождёт */
        return;
    }
    if (h == SIG_IGN_ || (h == SIG_DFL_ && sig_default_ignored(s))) return;
    InterlockedOr(&g_sig_pending, (LONG)bit(s));
    if (g_sig_event) SetEvent(g_sig_event);
    if (g_in_io && g_prog_thread) CancelSynchronousIo(g_prog_thread);
}

/* Доставить ожидающие сигналы. Возвращает: 0 — ничего, 1 — был обработчик
 * с SA_RESTART, 2 — был обработчик без SA_RESTART (вызов должен дать EINTR). */
int sig_check(void)
{
    if (is_handled(SIGCHLD_) && proc_poll_exited())
        InterlockedOr(&g_sig_pending, (LONG)bit(SIGCHLD_));
    int result = 0;
    for (;;) {
        uint32_t p = (uint32_t)g_sig_pending & ~g_sig_blocked;
        if (!p) break;
        int s = __builtin_ctz(p) + 1;
        InterlockedAnd(&g_sig_pending, ~(LONG)bit(s));
        uintptr_t h = handler_of(s);
        if (h == SIG_IGN_ || (h == SIG_DFL_ && sig_default_ignored(s))) continue;
        if (h == SIG_DFL_) exit_signal(s);
        int flags = g_act[s].flags;
        uint32_t saved = g_sig_blocked;
        g_sig_blocked |= g_act[s].mask | ((flags & SA_NODEFER) ? 0 : bit(s));
        if (flags & SA_RESETHAND) { g_act[s].handler = SIG_DFL_; g_act[s].flags = 0; }
        if (flags & SA_SIGINFO) {
            uint8_t info[104];
            memset(info, 0, sizeof info);
            memcpy(info, &s, 4);
            sysv_call3((void *)h, (void *)(intptr_t)s, info, NULL);
        } else sysv_call3((void *)h, (void *)(intptr_t)s, NULL, NULL);
        g_sig_blocked = saved;
        int r = (flags & SA_RESTART) ? 1 : 2;
        if (r > result) result = r;
    }
    return result;
}

/* Для блокирующих вызовов: помечаем, что поток в вводе-выводе */
void sig_io_begin(void) { g_in_io = 1; }
void sig_io_end(void) { g_in_io = 0; }

/* Подождать описатель с учётом сигналов. -1 — прерваны сигналом (EINTR). */
DWORD sig_wait(int n, const HANDLE *hs, DWORD ms)
{
    ULONGLONG deadline = ms == INFINITE ? 0 : GetTickCount64() + ms;
    for (;;) {
        /* ждём: свои описатели, событие сигналов и — если ждут SIGCHLD — потомков */
        HANDLE all[MAXIMUM_WAIT_OBJECTS];
        int k = 0;
        for (int i = 0; i < n && k < MAXIMUM_WAIT_OBJECTS - 1; i++) all[k++] = hs[i];
        int ev = -1, kids = k;
        if (g_sig_event) { ev = k; all[k++] = g_sig_event; }
        kids = k;
        if (is_handled(SIGCHLD_)) k += proc_child_handles(all + k, MAXIMUM_WAIT_OBJECTS - k);
        if (sig_deliverable() || (k > kids && proc_poll_exited() &&
                                  (InterlockedOr(&g_sig_pending, (LONG)bit(SIGCHLD_)), 1))) {
            if (sig_check() == 2) return (DWORD)-1;
            continue;
        }
        DWORD left = INFINITE;
        if (ms != INFINITE) {
            ULONGLONG now = GetTickCount64();
            left = now >= deadline ? 0 : (DWORD)(deadline - now);
        }
        DWORD w = WaitForMultipleObjects(k, all, FALSE, left);
        if (w == WAIT_TIMEOUT || w == WAIT_FAILED) return w;
        DWORD idx = w - WAIT_OBJECT_0;
        if (idx < (DWORD)n) return w;
        if (ms != INFINITE && left == 0) return WAIT_TIMEOUT;
        /* событие сигнала или завершился потомок — на новый круг */
        (void)ev;
    }
}

/* ------------------------------------------------------------------ */
/* Сигналы между процессами                                            */
/* ------------------------------------------------------------------ */

static DWORD WINAPI ipc_watcher(void *unused)
{
    (void)unused;
    for (;;) {
        if (WaitForSingleObject(g_ipc_event, INFINITE) != WAIT_OBJECT_0) return 0;
        LONG p = InterlockedExchange(g_ipc_pending, 0);
        for (int s = 1; s <= NSIG_MAC; s++)
            if (p & (LONG)bit(s)) sig_raise_async(s);
    }
}

static void ipc_create(void)
{
    wchar_t name[64];
    DWORD pid = GetCurrentProcessId();
    swprintf(name, 64, L"Local\\macload-sig-%lu", pid);
    g_ipc_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, name);
    if (!g_ipc_map) return;
    g_ipc_pending = MapViewOfFile(g_ipc_map, FILE_MAP_ALL_ACCESS, 0, 0, 4096);
    swprintf(name, 64, L"Local\\macload-sigev-%lu", pid);
    g_ipc_event = CreateEventW(NULL, FALSE, FALSE, name);
    if (!g_ipc_pending || !g_ipc_event) return;
    HANDLE t = CreateThread(NULL, 64 * 1024, ipc_watcher, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) CloseHandle(t);
}

/* Послать сигнал процессу macload. 0 — доставлено, -1 — это не процесс macload. */
int sig_send(int pid, int s)
{
    if (s == SIGKILL_) return -1;
    wchar_t name[64];
    swprintf(name, 64, L"Local\\macload-sig-%lu", (unsigned long)pid);
    HANDLE m = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!m) return -1;
    volatile LONG *p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 4096);
    swprintf(name, 64, L"Local\\macload-sigev-%lu", (unsigned long)pid);
    HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
    int r = -1;
    if (p && e) {
        InterlockedOr(p, (LONG)bit(s));
        SetEvent(e);
        r = 0;
    }
    if (p) UnmapViewOfFile((void *)p);
    if (e) CloseHandle(e);
    CloseHandle(m);
    return r;
}

void sig_forward_to(DWORD pid) { g_forward_pid = pid; }

/* Ctrl+C / Ctrl+Break */
static BOOL WINAPI sig_ctrl_handler(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    int s = type == CTRL_C_EVENT ? SIGINT_ : 3;
    if (g_forward_pid) return TRUE;          /* программа получит Ctrl+C сама */
    uintptr_t h = handler_of(s);
    if (h == SIG_IGN_) return TRUE;
    if (h == SIG_DFL_) { console_restore(); return FALSE; }   /* стандартное завершение */
    sig_raise_async(s);
    return TRUE;
}

/* Вызывается при старте процесса (и в потомке fork) */
void sig_init(void)
{
    if (!g_sig_event) g_sig_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    sig_tables_init();
    ipc_create();
    SetConsoleCtrlHandler(sig_ctrl_handler, TRUE);
    /* exec: игнорируемые сигналы остаются игнорируемыми */
    wchar_t v[32];
    if (GetEnvironmentVariableW(L"MACLOAD_SIGIGN", v, 32)) {
        uint32_t ign = (uint32_t)wcstoul(v, NULL, 16);
        for (int s = 1; s <= NSIG_MAC; s++)
            if (ign & bit(s)) g_act[s].handler = SIG_IGN_;
        SetEnvironmentVariableW(L"MACLOAD_SIGIGN", NULL);
    }
    if (GetEnvironmentVariableW(L"MACLOAD_SIGMASK", v, 32)) {
        g_sig_blocked = (uint32_t)wcstoul(v, NULL, 16);
        SetEnvironmentVariableW(L"MACLOAD_SIGMASK", NULL);
    }
}

/* Поток, в котором работает программа: его будим CancelSynchronousIo */
void sig_bind_thread(void)
{
    HANDLE th;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &th, 0, FALSE,
                        DUPLICATE_SAME_ACCESS))
        g_prog_thread = th;
}

/* Потомок fork: ожидающие сигналы не наследуются, объекты Windows — свои */
void sig_after_fork_child(void)
{
    g_sig_pending = 0;
    g_sig_event = NULL;
    sig_init();
    sig_bind_thread();
}

/* Для exec: какие сигналы игнорируются и маска */
uint32_t sig_ignored_mask(void)
{
    uint32_t m = 0;
    for (int s = 1; s <= NSIG_MAC; s++) if (g_act[s].handler == SIG_IGN_) m |= bit(s);
    return m;
}
uint32_t sig_blocked_mask(void) { return g_sig_blocked; }

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

SYSV static int m_sigaction(int s, const mac_sigaction *act, mac_sigaction *old)
{
    if (s <= 0 || s > NSIG_MAC || (act && (s == SIGKILL_ || s == 17))) { SET_ERRNO(22); return -1; }
    if (old) { old->handler = g_act[s].handler; old->mask = g_act[s].mask; old->flags = g_act[s].flags; }
    if (act) {
        g_act[s].handler = act->handler;
        g_act[s].mask = act->mask;
        g_act[s].flags = act->flags;
        if (act->handler == SIG_IGN_) InterlockedAnd(&g_sig_pending, ~(LONG)bit(s));
    }
    return 0;
}

SYSV static uintptr_t m_signal(int s, uintptr_t h)
{
    if (s <= 0 || s > NSIG_MAC || s == SIGKILL_ || s == 17) { SET_ERRNO(22); return (uintptr_t)-1; }
    uintptr_t old = g_act[s].handler;
    g_act[s].handler = h;
    g_act[s].mask = 0;
    g_act[s].flags = SA_RESTART;          /* signal() на macOS — BSD-семантика */
    return old;
}

SYSV static int m_sigprocmask(int how, const uint32_t *set, uint32_t *old)
{
    if (old) *old = g_sig_blocked;
    if (set) {
        uint32_t m = *set & ~(bit(SIGKILL_) | bit(17));
        if (how == 1) g_sig_blocked |= m;
        else if (how == 2) g_sig_blocked &= ~m;
        else if (how == 3) g_sig_blocked = m;
        else { SET_ERRNO(22); return -1; }
    }
    if (sig_deliverable()) sig_check();
    return 0;
}

SYSV static int m_sigpending(uint32_t *set) { *set = (uint32_t)g_sig_pending; return 0; }

SYSV static int m_sigsuspend(const uint32_t *mask)
{
    uint32_t saved = g_sig_blocked;
    g_sig_blocked = *mask;
    for (;;) {
        if (is_handled(SIGCHLD_) && proc_poll_exited())
            InterlockedOr(&g_sig_pending, (LONG)bit(SIGCHLD_));
        if (sig_deliverable()) { sig_check(); break; }
        /* потомки тоже будят: SIGCHLD */
        HANDLE hs[MAXIMUM_WAIT_OBJECTS];
        int n = is_handled(SIGCHLD_) ? proc_child_handles(hs, MAXIMUM_WAIT_OBJECTS - 1) : 0;
        hs[n++] = g_sig_event;
        WaitForMultipleObjects(n, hs, FALSE, INFINITE);
    }
    g_sig_blocked = saved;
    SET_ERRNO(4);
    return -1;
}

SYSV static int m_pause(void) { uint32_t m = g_sig_blocked; return m_sigsuspend(&m); }

SYSV static int m_sigemptyset(uint32_t *s) { *s = 0; return 0; }
SYSV static int m_sigfillset(uint32_t *s) { *s = 0xffffffffu; return 0; }
SYSV static int m_sigaddset(uint32_t *s, int n) { if (n <= 0 || n > NSIG_MAC) { SET_ERRNO(22); return -1; } *s |= bit(n); return 0; }
SYSV static int m_sigdelset(uint32_t *s, int n) { if (n <= 0 || n > NSIG_MAC) { SET_ERRNO(22); return -1; } *s &= ~bit(n); return 0; }
SYSV static int m_sigismember(const uint32_t *s, int n) { if (n <= 0 || n > NSIG_MAC) { SET_ERRNO(22); return -1; } return (*s & bit(n)) != 0; }
SYSV static int m_sigaltstack(const void *ss, void *old) { if (old) memset(old, 0, 24); return 0; }
SYSV static int m_siginterrupt(int s, int flag)
{
    if (s <= 0 || s > NSIG_MAC) { SET_ERRNO(22); return -1; }
    if (flag) g_act[s].flags &= ~SA_RESTART; else g_act[s].flags |= SA_RESTART;
    return 0;
}

/* raise: себе — синхронно */
int sig_raise_self(int s)
{
    if (s < 0 || s > NSIG_MAC) { SET_ERRNO(22); return -1; }
    if (s == 0) return 0;
    if (s == SIGKILL_) exit_signal(s);
    uintptr_t h = handler_of(s);
    if (h == SIG_IGN_ || (h == SIG_DFL_ && sig_default_ignored(s))) return 0;
    InterlockedOr(&g_sig_pending, (LONG)bit(s));
    if (h == SIG_DFL_ && !(g_sig_blocked & bit(s))) exit_signal(s);
    sig_check();
    return 0;
}
SYSV static int m_raise(int s) { fflush(NULL); return sig_raise_self(s); }

static const char *const sig_names[NSIG_MAC] = {
    "Hangup", "Interrupt", "Quit", "Illegal instruction", "Trace/BPT trap", "Abort trap",
    "EMT trap", "Floating point exception", "Killed", "Bus error", "Segmentation fault",
    "Bad system call", "Broken pipe", "Alarm clock", "Terminated", "Urgent I/O condition",
    "Suspended (signal)", "Suspended", "Continued", "Child exited", "Stopped (tty input)",
    "Stopped (tty output)", "I/O possible", "Cputime limit exceeded", "Filesize limit exceeded",
    "Virtual timer expired", "Profiling timer expired", "Window size changes",
    "Information request", "User defined signal 1", "User defined signal 2", "Unknown signal"
};
SYSV static const char *m_strsignal(int s)
{
    static char buf[32];
    if (s > 0 && s < NSIG_MAC) return sig_names[s - 1];
    snprintf(buf, sizeof buf, "Unknown signal: %d", s);
    return buf;
}
SYSV static void m_psignal(int s, const char *msg)
{
    fflush(stdout);
    if (msg && *msg) fprintf(stderr, "%s: %s\n", msg, m_strsignal(s));
    else fprintf(stderr, "%s\n", m_strsignal(s));
}

/* sys_siglist / sys_signame — массивы указателей */
static const char *mac_sys_siglist[NSIG_MAC];
static const char *mac_sys_signame[NSIG_MAC] = {
    "Signal 0", "hup", "int", "quit", "ill", "trap", "abrt", "emt", "fpe", "kill", "bus", "segv",
    "sys", "pipe", "alrm", "term", "urg", "stop", "tstp", "cont", "chld", "ttin", "ttou", "io",
    "xcpu", "xfsz", "vtalrm", "prof", "winch", "info", "usr1", "usr2"
};

/* ------------------------------------------------------------------ */
/* Таймеры: alarm, setitimer (только ITIMER_REAL)                     */
/* ------------------------------------------------------------------ */

typedef struct { int64_t sec; int32_t usec; int32_t pad; } mac_timeval;
typedef struct { mac_timeval interval, value; } mac_itimerval;

NOFORK static HANDLE g_timer;
NOFORK static ULONGLONG g_timer_due, g_timer_period;   /* мс */

static VOID CALLBACK timer_fired(void *p, BOOLEAN f)
{
    (void)p; (void)f;
    g_timer_due = g_timer_period ? GetTickCount64() + g_timer_period : 0;
    sig_raise_async(SIGALRM_);
}

static void timer_set(ULONGLONG ms, ULONGLONG period)
{
    if (g_timer) { DeleteTimerQueueTimer(NULL, g_timer, NULL); g_timer = NULL; }
    g_timer_due = 0;
    g_timer_period = period;
    if (!ms) return;
    if (CreateTimerQueueTimer(&g_timer, NULL, timer_fired, NULL, (DWORD)ms, (DWORD)period,
                              WT_EXECUTEDEFAULT))
        g_timer_due = GetTickCount64() + ms;
}

static ULONGLONG timer_left(void)
{
    if (!g_timer_due) return 0;
    ULONGLONG now = GetTickCount64();
    return g_timer_due > now ? g_timer_due - now : 1;
}

SYSV static unsigned m_alarm(unsigned secs)
{
    ULONGLONG left = timer_left();
    timer_set((ULONGLONG)secs * 1000, 0);
    return (unsigned)((left + 999) / 1000);
}

SYSV static int m_setitimer(int which, const mac_itimerval *v, mac_itimerval *old)
{
    if (which != 0) { SET_ERRNO(22); return -1; }     /* только ITIMER_REAL */
    if (old) {
        ULONGLONG l = timer_left();
        memset(old, 0, sizeof *old);
        old->value.sec = (int64_t)(l / 1000); old->value.usec = (int32_t)(l % 1000 * 1000);
        old->interval.sec = (int64_t)(g_timer_period / 1000);
        old->interval.usec = (int32_t)(g_timer_period % 1000 * 1000);
    }
    if (v) {
        ULONGLONG ms = (ULONGLONG)v->value.sec * 1000 + (ULONGLONG)(v->value.usec + 999) / 1000;
        ULONGLONG per = (ULONGLONG)v->interval.sec * 1000 + (ULONGLONG)(v->interval.usec + 999) / 1000;
        timer_set(ms, per);
    }
    return 0;
}

SYSV static int m_getitimer(int which, mac_itimerval *old) { return m_setitimer(which, NULL, old); }

/* ------------------------------------------------------------------ */

void m_sigsetjmp(void), m_siglongjmp(void), m_setjmp(void), m_longjmp(void);

static void sig_tables_init(void)
{
    for (int i = 0; i < NSIG_MAC; i++) mac_sys_siglist[i] = i ? sig_names[i - 1] : "Signal 0";
}

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry signal_shims[] = {
    F(_sigaction, m_sigaction), F(_signal, m_signal), F(_sigprocmask, m_sigprocmask),
    F(_pthread_sigmask, m_sigprocmask),
    F(_sigpending, m_sigpending), F(_sigsuspend, m_sigsuspend), F(_pause, m_pause),
    F(_sigemptyset, m_sigemptyset), F(_sigfillset, m_sigfillset), F(_sigaddset, m_sigaddset),
    F(_sigdelset, m_sigdelset), F(_sigismember, m_sigismember), F(_sigaltstack, m_sigaltstack),
    F(_siginterrupt, m_siginterrupt), F(_raise, m_raise),
    F(_strsignal, m_strsignal), F(_psignal, m_psignal),
    F(_sys_siglist, mac_sys_siglist), F(_sys_signame, mac_sys_signame),
    F(_alarm, m_alarm), F(_setitimer, m_setitimer), F(_getitimer, m_getitimer),
    F(_sigsetjmp, m_sigsetjmp), F(_siglongjmp, m_siglongjmp),
    F(_setjmp, m_setjmp), F(_longjmp, m_longjmp), F(__setjmp, m_setjmp), F(__longjmp, m_longjmp),
    { NULL, NULL }
};
