/*
 * tty.c — терминал: termios, ioctl, select/poll и чтение консоли.
 *
 * Консоль Windows умеет почти всё, что нужно readline и ncurses:
 *   - режим «построчно с эхом» (ICANON|ECHO) = ENABLE_LINE_INPUT|ENABLE_ECHO_INPUT;
 *   - «сырой» режим без ICANON + ENABLE_VIRTUAL_TERMINAL_INPUT: стрелки и
 *     прочие клавиши приходят escape-последовательностями, как в xterm;
 *   - вывод с ENABLE_VIRTUAL_TERMINAL_PROCESSING понимает ANSI-последовательности.
 * Сам struct termios храним у себя и переводим его флаги в режимы консоли.
 * Ввод читаем через ReadConsoleW и отдаём программе в UTF-8.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int *libsys_errno_ptr(void);

#define M_EBADF  9
#define M_EINTR  4
#define M_EINVAL 22
#define M_ENOTTY 25

/* struct termios macOS: tcflag_t и speed_t — unsigned long (8 байт) */
typedef struct {
    uint64_t iflag, oflag, cflag, lflag;
    uint8_t  cc[20];
    uint32_t pad;
    uint64_t ispeed, ospeed;
} mac_termios;
_Static_assert(sizeof(mac_termios) == 72, "termios");

#define ICRNL   0x100
#define IXON    0x200
#define OPOST   0x1
#define ONLCR   0x2
#define CS8     0x300
#define CREAD   0x800
#define HUPCL   0x4000
#define ECHOKE  0x1
#define ECHOE   0x2
#define ECHOK   0x4
#define ECHO    0x8
#define ECHOCTL 0x40
#define ISIG    0x80
#define ICANON  0x100
#define IEXTEN  0x400
enum { VEOF = 0, VEOL = 1, VEOL2 = 2, VERASE = 3, VWERASE = 4, VKILL = 5, VREPRINT = 6,
       VINTR = 8, VQUIT = 9, VSUSP = 10, VDSUSP = 11, VSTART = 12, VSTOP = 13, VLNEXT = 14,
       VDISCARD = 15, VMIN = 16, VTIME = 17, VSTATUS = 18 };

static mac_termios g_tio;
static int g_tio_ready;

/* Исходные режимы консоли — вернуть при выходе (только у процесса, который их менял) */
NOFORK static DWORD g_orig_in, g_orig_out;
NOFORK static int g_have_orig_in, g_have_orig_out;
NOFORK static int g_in_changed;

/* Недочитанный ввод консоли (UTF-8) */
static char g_con_buf[64];
static int g_con_len;
static WCHAR g_con_hi;          /* первая половина суррогатной пары */

static void tio_default(void)
{
    if (g_tio_ready) return;
    memset(&g_tio, 0, sizeof g_tio);
    g_tio.iflag = ICRNL | IXON;
    g_tio.oflag = OPOST | ONLCR;
    g_tio.cflag = CS8 | CREAD | HUPCL;
    g_tio.lflag = ICANON | ECHO | ECHOE | ECHOK | ECHOKE | ECHOCTL | ISIG | IEXTEN;
    static const uint8_t cc[20] = {
        [VEOF] = 4, [VEOL] = 0xff, [VEOL2] = 0xff, [VERASE] = 0x7f, [VWERASE] = 0x17, [VKILL] = 0x15,
        [VREPRINT] = 0x12, [VINTR] = 3, [VQUIT] = 0x1c, [VSUSP] = 0x1a, [VDSUSP] = 0x19,
        [VSTART] = 0x11, [VSTOP] = 0x13, [VLNEXT] = 0x16, [VDISCARD] = 0x0f, [VMIN] = 1,
        [VTIME] = 0, [VSTATUS] = 0x14,
    };
    memcpy(g_tio.cc, cc, 20);
    g_tio.ispeed = g_tio.ospeed = 38400;
    g_tio_ready = 1;
}

static HANDLE fd_handle(int fd)
{
    intptr_t h = _get_osfhandle(fd);
    return h == -1 || h == -2 ? INVALID_HANDLE_VALUE : (HANDLE)h;
}

/* Консоль ли это (ввод или вывод) */
static int is_console(HANDLE h, DWORD *mode)
{
    DWORD m;
    if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &m)) return 0;
    if (mode) *mode = m;
    return 1;
}

static int is_console_input(HANDLE h)
{
    DWORD n;
    return is_console(h, NULL) && GetNumberOfConsoleInputEvents(h, &n);
}

static HANDLE con_in(void)
{
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    if (is_console_input(h)) return h;
    return CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, 0, NULL);
}

void tty_init(void)
{
    tio_default();
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD m;
    /* ANSI-последовательности в выводе */
    if (is_console(out, &m) || is_console(err, &m)) {
        HANDLE h = is_console(out, NULL) ? out : err;
        GetConsoleMode(h, &m);
        if (!g_have_orig_out) { g_orig_out = m; g_have_orig_out = 1; }
        SetConsoleMode(h, m | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (is_console(in, &m) && !g_have_orig_in) { g_orig_in = m; g_have_orig_in = 1; }
}

void tty_restore(void)
{
    if (g_have_orig_in && g_in_changed) {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (is_console(in, NULL)) SetConsoleMode(in, g_orig_in);
    }
    if (g_have_orig_out) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!is_console(out, NULL)) out = GetStdHandle(STD_ERROR_HANDLE);
        if (is_console(out, NULL)) SetConsoleMode(out, g_orig_out);
    }
}

/* termios -> режим ввода консоли */
static void apply_input_mode(HANDLE h)
{
    DWORD m;
    if (!GetConsoleMode(h, &m)) return;
    if (!g_have_orig_in) { g_orig_in = m; g_have_orig_in = 1; }
    m &= ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT |
                  ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT);
    if (g_tio.lflag & ICANON) {
        m |= ENABLE_LINE_INPUT;
        if (g_tio.lflag & ECHO) m |= ENABLE_ECHO_INPUT;
    } else m |= ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT;
    if (g_tio.lflag & ISIG) m |= ENABLE_PROCESSED_INPUT;
    if (SetConsoleMode(h, m)) g_in_changed = 1;
}

/* ------------------------------------------------------------------ */
/* Чтение                                                              */
/* ------------------------------------------------------------------ */

static void con_put(uint32_t cp)
{
    char *o = g_con_buf + g_con_len;
    if (cp < 0x80) *o++ = (char)cp;
    else if (cp < 0x800) { *o++ = (char)(0xC0 | cp >> 6); *o++ = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { *o++ = (char)(0xE0 | cp >> 12); *o++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *o++ = (char)(0x80 | (cp & 0x3F)); }
    else { *o++ = (char)(0xF0 | cp >> 18); *o++ = (char)(0x80 | ((cp >> 12) & 0x3F)); *o++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *o++ = (char)(0x80 | (cp & 0x3F)); }
    g_con_len = (int)(o - g_con_buf);
}

static int con_read(HANDLE h, char *buf, unsigned n)
{
    tio_default();
    while (g_con_len == 0) {
        WCHAR w[16];
        DWORD got = 0;
        int canon = (g_tio.lflag & ICANON) != 0;
        if (!ReadConsoleW(h, w, canon ? 16 : 1, &got, NULL)) {
            SET_ERRNO(GetLastError() == ERROR_OPERATION_ABORTED ? M_EINTR : 5);
            return -1;
        }
        if (got == 0) return 0;                  /* Ctrl+C в построчном режиме */
        for (DWORD i = 0; i < got; i++) {
            uint32_t c = w[i];
            if (c >= 0xD800 && c < 0xDC00) { g_con_hi = (WCHAR)c; continue; }
            if (c >= 0xDC00 && c < 0xE000 && g_con_hi) { c = 0x10000 + ((g_con_hi - 0xD800u) << 10) + (c - 0xDC00); g_con_hi = 0; }
            if (canon) {
                if (c == '\r') continue;             /* консоль отдаёт \r\n */
                if ((c == 4 || c == 26) && g_con_len == 0) return 0;   /* Ctrl+D / Ctrl+Z — конец ввода */
            } else if (c == '\r' && (g_tio.iflag & ICRNL)) c = '\n';
            if (g_con_len + 4 < (int)sizeof g_con_buf) con_put(c);
        }
        if (!canon && (g_tio.lflag & ECHO) && g_con_len) {
            HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
            DWORD wr;
            WriteFile(out, g_con_buf, g_con_len, &wr, NULL);
        }
    }
    int k = g_con_len < (int)n ? g_con_len : (int)n;
    memcpy(buf, g_con_buf, k);
    memmove(g_con_buf, g_con_buf + k, g_con_len - k);
    g_con_len -= k;
    return k;
}

int tty_read(int fd, void *buf, unsigned n)
{
    HANDLE h = fd_handle(fd);
    if (n && is_console_input(h)) return con_read(h, buf, n);
    return _read(fd, buf, n);
}

/* ------------------------------------------------------------------ */
/* termios                                                             */
/* ------------------------------------------------------------------ */

static int tty_fd(int fd)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { SET_ERRNO(M_EBADF); return 0; }
    if (!is_console(h, NULL)) { SET_ERRNO(M_ENOTTY); return 0; }
    return 1;
}

SYSV static int m_tcgetattr(int fd, mac_termios *t)
{
    if (!tty_fd(fd)) return -1;
    tio_default();
    *t = g_tio;
    return 0;
}

SYSV static int m_tcsetattr(int fd, int act, const mac_termios *t)
{
    if (!tty_fd(fd)) return -1;
    tio_default();
    g_tio = *t;
    HANDLE h = fd_handle(fd);
    if (!is_console_input(h)) h = con_in();
    apply_input_mode(h);
    if (act == 2) FlushConsoleInputBuffer(h);       /* TCSAFLUSH */
    return 0;
}

SYSV static int m_isatty(int fd)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { SET_ERRNO(M_EBADF); return 0; }
    if (is_console(h, NULL)) return 1;
    SET_ERRNO(M_ENOTTY);
    return 0;
}

SYSV static int m_tcgetpgrp(int fd) { if (!tty_fd(fd)) return -1; return (int)GetCurrentProcessId(); }
SYSV static int m_tcsetpgrp(int fd, int pg) { if (!tty_fd(fd)) return -1; return 0; }
SYSV static int m_tcflush(int fd, int q)
{
    if (!tty_fd(fd)) return -1;
    if (q == 1 || q == 3) { FlushConsoleInputBuffer(con_in()); g_con_len = 0; }   /* TCIFLUSH / TCIOFLUSH */
    return 0;
}
SYSV static int m_tcdrain(int fd) { return tty_fd(fd) ? 0 : -1; }
SYSV static int m_tcflow(int fd, int a) { return tty_fd(fd) ? 0 : -1; }
SYSV static int m_tcsendbreak(int fd, int d) { return tty_fd(fd) ? 0 : -1; }
SYSV static uint64_t m_cfgetospeed(const mac_termios *t) { return t->ospeed; }
SYSV static uint64_t m_cfgetispeed(const mac_termios *t) { return t->ispeed; }
SYSV static int m_cfsetospeed(mac_termios *t, uint64_t s) { t->ospeed = s; return 0; }
SYSV static int m_cfsetispeed(mac_termios *t, uint64_t s) { t->ispeed = s; return 0; }
SYSV static int m_cfsetspeed(mac_termios *t, uint64_t s) { t->ispeed = t->ospeed = s; return 0; }
SYSV static void m_cfmakeraw(mac_termios *t)
{
    t->iflag &= ~(uint64_t)(0x1 | 0x2 | 0x8 | 0x20 | 0x40 | ICRNL | IXON);
    t->oflag &= ~(uint64_t)OPOST;
    t->lflag &= ~(uint64_t)(ECHO | 0x10 | ICANON | ISIG | IEXTEN);
    t->cflag &= ~(uint64_t)(0x300 | 0x1000);
    t->cflag |= CS8;
    t->cc[VMIN] = 1; t->cc[VTIME] = 0;
}

static char g_ttyname[] = "/dev/ttys000";
SYSV static char *m_ttyname(int fd) { return m_isatty(fd) ? g_ttyname : NULL; }
SYSV static int m_ttyname_r(int fd, char *buf, size_t n)
{
    if (!m_isatty(fd)) return M_ENOTTY;
    if (n < sizeof g_ttyname) return 34;
    memcpy(buf, g_ttyname, sizeof g_ttyname);
    return 0;
}
SYSV static char *m_ctermid(char *buf) { static char t[] = "/dev/tty"; if (buf) { strcpy(buf, t); return buf; } return t; }

/* ------------------------------------------------------------------ */
/* ioctl                                                               */
/* ------------------------------------------------------------------ */

static int window_size(uint16_t *rows, uint16_t *cols)
{
    CONSOLE_SCREEN_BUFFER_INFO bi;
    HANDLE hs[3] = { GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE), NULL };
    for (int i = 0; i < 2; i++)
        if (GetConsoleScreenBufferInfo(hs[i], &bi)) goto ok;
    hs[2] = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
    if (hs[2] == INVALID_HANDLE_VALUE) return 0;
    BOOL r = GetConsoleScreenBufferInfo(hs[2], &bi);
    CloseHandle(hs[2]);
    if (!r) return 0;
ok:
    *rows = (uint16_t)(bi.srWindow.Bottom - bi.srWindow.Top + 1);
    *cols = (uint16_t)(bi.srWindow.Right - bi.srWindow.Left + 1);
    return 1;
}

static int bytes_available(int fd)
{
    HANDLE h = fd_handle(fd);
    if (sock_is(fd)) return sock_nread(fd);
    DWORD avail = 0, ty = GetFileType(h);
    if (is_console_input(h)) {
        DWORD n = 0;
        GetNumberOfConsoleInputEvents(h, &n);
        return g_con_len + (int)n;
    }
    if (ty == FILE_TYPE_PIPE) { PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL); return (int)avail; }
    if (ty == FILE_TYPE_DISK) {
        long long pos = _lseeki64(fd, 0, SEEK_CUR), end = _filelengthi64(fd);
        return pos >= 0 && end > pos ? (int)(end - pos) : 0;
    }
    return 0;
}

SYSV static int m_ioctl(int fd, unsigned long req, void *arg)
{
    if (fd_handle(fd) == INVALID_HANDLE_VALUE) { SET_ERRNO(M_EBADF); return -1; }
    switch ((uint32_t)req) {
    case 0x40087468: {                              /* TIOCGWINSZ */
        uint16_t *ws = arg, r, c;
        if (!tty_fd(fd)) return -1;
        if (!window_size(&r, &c)) { r = 24; c = 80; }
        ws[0] = r; ws[1] = c; ws[2] = ws[3] = 0;
        return 0;
    }
    case 0x80087467: return tty_fd(fd) ? 0 : -1;    /* TIOCSWINSZ */
    case 0x4004667f: *(int *)arg = bytes_available(fd); return 0;   /* FIONREAD */
    case 0x8004667e:                                /* FIONBIO */
        return sock_is(fd) ? sock_fionbio(fd, *(int *)arg) : 0;
    case 0x20006601: fd_set_cloexec(fd, 1); return 0;   /* FIOCLEX */
    case 0x20006602: fd_set_cloexec(fd, 0); return 0;   /* FIONCLEX */
    case 0x40047477:                                /* TIOCGPGRP */
        if (!tty_fd(fd)) return -1;
        *(int *)arg = (int)GetCurrentProcessId();
        return 0;
    case 0x80047476: case 0x20007461: case 0x20007471:   /* TIOCSPGRP, TIOCSCTTY, TIOCNOTTY */
        return tty_fd(fd) ? 0 : -1;
    case 0x40487413: return m_tcgetattr(fd, arg);   /* TIOCGETA */
    case 0x80487414: return m_tcsetattr(fd, 0, arg);
    case 0x80487415: return m_tcsetattr(fd, 1, arg);
    case 0x80487416: return m_tcsetattr(fd, 2, arg);
    default:
        SET_ERRNO(M_ENOTTY);
        return -1;
    }
}

/* ------------------------------------------------------------------ */
/* select / pselect / poll                                             */
/* ------------------------------------------------------------------ */

#define FDSET_WORDS 32
typedef struct { uint32_t bits[FDSET_WORDS]; } mac_fd_set;
typedef struct { int64_t sec; int32_t usec; int32_t pad; } mac_timeval;
typedef struct { int64_t sec; int64_t nsec; } mac_timespec;

static int fs_isset(const mac_fd_set *s, int fd) { return s && (s->bits[fd / 32] >> (fd % 32)) & 1; }
static void fs_set(mac_fd_set *s, int fd) { s->bits[fd / 32] |= 1u << (fd % 32); }

static void kill_self_winch(void) { sig_raise_async(28); }   /* SIGWINCH */

/* Можно ли читать без блокировки */
static int read_ready(int fd, HANDLE *wait_on)
{
    HANDLE h = fd_handle(fd);
    *wait_on = NULL;
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (sock_is(fd)) return (sock_ready(fd) & 5) != 0;    /* данные, конец или ошибка */
    if (is_console_input(h)) {
        if (g_con_len) return 1;
        INPUT_RECORD rec[32];
        DWORD n = 0;
        for (;;) {
            if (!PeekConsoleInputW(h, rec, 32, &n) || n == 0) break;
            /* ненужные события (отпускание клавиш, мышь, фокус) выбрасываем:
             * иначе описатель консоли «готов» вечно */
            DWORD i = 0;
            for (; i < n; i++) {
                if (rec[i].EventType == KEY_EVENT && rec[i].Event.KeyEvent.bKeyDown &&
                    rec[i].Event.KeyEvent.uChar.UnicodeChar) return 1;
                if (rec[i].EventType == WINDOW_BUFFER_SIZE_EVENT) {
                    DWORD got;
                    ReadConsoleInputW(h, rec, 1, &got);
                    kill_self_winch();
                    break;
                }
            }
            if (i < n) continue;
            DWORD got;
            ReadConsoleInputW(h, rec, n, &got);
        }
        *wait_on = h;
        return 0;
    }
    DWORD ty = GetFileType(h);
    if (ty == FILE_TYPE_PIPE) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) return 1;   /* закрыт — EOF */
        return avail > 0;
    }
    return 1;
}

static int do_select(int nfds, mac_fd_set *r, mac_fd_set *w, mac_fd_set *e, long long timeout_ms)
{
    if (nfds < 0 || nfds > FDSET_WORDS * 32) { SET_ERRNO(M_EINVAL); return -1; }
    ULONGLONG start = GetTickCount64();
    for (;;) {
        mac_fd_set ro, wo, eo;
        memset(&ro, 0, sizeof ro); memset(&wo, 0, sizeof wo); memset(&eo, 0, sizeof eo);
        HANDLE waits[MAXIMUM_WAIT_OBJECTS];
        int nw = 0, count = 0, polling = 0;
        for (int fd = 0; fd < nfds; fd++) {
            if (fs_isset(r, fd)) {
                HANDLE wo_h;
                int k = read_ready(fd, &wo_h);
                if (k < 0) { SET_ERRNO(M_EBADF); return -1; }
                if (k) { fs_set(&ro, fd); count++; }
                else if (wo_h && nw < MAXIMUM_WAIT_OBJECTS - 2) waits[nw++] = wo_h;
                else polling = 1;
            }
            if (fs_isset(w, fd)) {
                if (fd_handle(fd) == INVALID_HANDLE_VALUE) { SET_ERRNO(M_EBADF); return -1; }
                if (!sock_is(fd) || (sock_ready(fd) & 6)) { fs_set(&wo, fd); count++; }
                else polling = 1;                /* connect ещё идёт */
            }
            if (fs_isset(e, fd) && sock_is(fd) && (sock_ready(fd) & 4)) { fs_set(&eo, fd); count++; }
        }
        if (count || timeout_ms == 0) {
            if (r) *r = ro;
            if (w) *w = wo;
            if (e) *e = eo;
            return count;
        }
        long long left = INFINITE;
        if (timeout_ms > 0) {
            long long el = (long long)(GetTickCount64() - start);
            if (el >= timeout_ms) {
                if (r) memset(r, 0, sizeof *r);
                if (w) memset(w, 0, sizeof *w);
                if (e) memset(e, 0, sizeof *e);
                return 0;
            }
            left = timeout_ms - el;
        }
        DWORD ms = polling ? 10 : (left == INFINITE ? INFINITE : (DWORD)left);
        if (polling && left != INFINITE && left < 10) ms = (DWORD)left;
        if (sig_wait(nw, waits, ms) == (DWORD)-1) { SET_ERRNO(M_EINTR); return -1; }
    }
}

SYSV static int m_select(int n, mac_fd_set *r, mac_fd_set *w, mac_fd_set *e, mac_timeval *tv)
{
    long long ms = tv ? tv->sec * 1000 + (tv->usec + 999) / 1000 : -1;
    return do_select(n, r, w, e, ms);
}

SYSV static int m_pselect(int n, mac_fd_set *r, mac_fd_set *w, mac_fd_set *e,
                          const mac_timespec *ts, const uint32_t *mask)
{
    extern uint32_t g_sig_blocked;
    uint32_t saved = g_sig_blocked;
    if (mask) g_sig_blocked = *mask;
    long long ms = ts ? ts->sec * 1000 + (ts->nsec + 999999) / 1000000 : -1;
    int res = do_select(n, r, w, e, ms);
    g_sig_blocked = saved;
    return res;
}

typedef struct { int fd; short events, revents; } mac_pollfd;
#define POLLIN 0x1
#define POLLPRI 0x2
#define POLLOUT 0x4
#define POLLRDNORM 0x40
#define POLLWRNORM POLLOUT
#define POLLHUP 0x10
#define POLLNVAL 0x20

SYSV static int m_poll(mac_pollfd *fds, unsigned n, int timeout)
{
    ULONGLONG start = GetTickCount64();
    for (;;) {
        int count = 0, polling = 0, nw = 0;
        HANDLE waits[MAXIMUM_WAIT_OBJECTS];
        for (unsigned i = 0; i < n; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0) continue;
            if (fd_handle(fds[i].fd) == INVALID_HANDLE_VALUE) { fds[i].revents = POLLNVAL; count++; continue; }
            if (fds[i].events & (POLLIN | POLLRDNORM | POLLPRI)) {
                HANDLE wo;
                int k = read_ready(fds[i].fd, &wo);
                if (k > 0) fds[i].revents |= fds[i].events & (POLLIN | POLLRDNORM);
                else if (wo && nw < MAXIMUM_WAIT_OBJECTS - 2) waits[nw++] = wo;
                else polling = 1;
            }
            if (sock_is(fds[i].fd)) {
                int st = sock_ready(fds[i].fd);
                if (st & 4) fds[i].revents |= 0x8;               /* POLLERR */
                if ((fds[i].events & POLLOUT) && (st & 6)) fds[i].revents |= POLLOUT;
                if (!fds[i].revents) polling = 1;
            } else if (fds[i].events & POLLOUT) fds[i].revents |= POLLOUT;
            if (fds[i].revents) count++;
        }
        if (count || timeout == 0) return count;
        long long left = INFINITE;
        if (timeout > 0) {
            long long el = (long long)(GetTickCount64() - start);
            if (el >= timeout) return 0;
            left = timeout - el;
        }
        DWORD ms = polling ? 10 : (left == INFINITE ? INFINITE : (DWORD)left);
        if (polling && left != INFINITE && left < 10) ms = (DWORD)left;
        if (sig_wait(nw, waits, ms) == (DWORD)-1) { SET_ERRNO(M_EINTR); return -1; }
    }
}

SYSV static int m_check_fd_set_overflow(int fd, const void *set, int unlimited) { return fd >= 0 && fd < FDSET_WORDS * 32; }

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry tty_shims[] = {
    F(_tcgetattr, m_tcgetattr), F(_tcsetattr, m_tcsetattr), F(_isatty, m_isatty),
    F(_tcgetpgrp, m_tcgetpgrp), F(_tcsetpgrp, m_tcsetpgrp), F(_tcflush, m_tcflush),
    F(_tcdrain, m_tcdrain), F(_tcflow, m_tcflow), F(_tcsendbreak, m_tcsendbreak),
    F(_cfgetospeed, m_cfgetospeed), F(_cfgetispeed, m_cfgetispeed), F(_cfsetospeed, m_cfsetospeed),
    F(_cfsetispeed, m_cfsetispeed), F(_cfsetspeed, m_cfsetspeed), F(_cfmakeraw, m_cfmakeraw),
    F(_ttyname, m_ttyname), F(_ttyname_r, m_ttyname_r), F(_ctermid, m_ctermid),
    F(_ioctl, m_ioctl),
    F(_select, m_select), F(_pselect, m_pselect), F(_poll, m_poll),
    F(___darwin_check_fd_set_overflow, m_check_fd_set_overflow),
    { NULL, NULL }
};
