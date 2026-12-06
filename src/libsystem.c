/*
 * libsystem.c — наша (HLE) замена /usr/lib/libSystem.B.dylib.
 *
 * Каждая функция здесь:
 *   1) помечена SYSV — её вызывает macOS-код по System V ABI;
 *   2) переводит семантику macOS в Windows: LP64 -> LLP64 (long!),
 *      флаги open(), коды errno, текстовый/бинарный режим, CLOCKS_PER_SEC…
 *
 * Таблица shims[] внизу — единственный источник правды: из неё же
 * tools/gen_tbd.sh генерирует libSystem.tbd для линковки тестов.
 */
#define __USE_MINGW_ANSI_STDIO 1
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <math.h>
#include <time.h>
#include "loader.h"
#include "mac_printf.h"

/* ------------------------------------------------------------------ */
/* errno: номера macOS и MS CRT совпадают до 34, кроме EAGAIN/EDEADLK  */
/* ------------------------------------------------------------------ */

#define mac_errno (ts_get()->err)

static int win2mac_errno(int e)
{
    switch (e) {
    case 11: return 35;   /* EAGAIN       */
    case 36: return 11;   /* EDEADLK      */
    case 38: return 63;   /* ENAMETOOLONG */
    case 39: return 77;   /* ENOLCK       */
    case 40: return 78;   /* ENOSYS       */
    case 41: return 66;   /* ENOTEMPTY    */
    case 42: return 92;   /* EILSEQ       */
    default: return e;
    }
}

__attribute__((unused)) static int mac2win_errno(int e)
{
    switch (e) {
    case 35: return 11; case 11: return 36; case 63: return 38; case 77: return 39;
    case 78: return 40; case 66: return 41; case 92: return 42;
    default: return e;
    }
}

static void set_err(void) { mac_errno = win2mac_errno(errno); }

int *libsys_errno_ptr(void) { return &mac_errno; }

/* Ошибки WinAPI -> errno macOS */
void libsys_set_errno_from_win32(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME:
    case ERROR_BAD_NETPATH:    case ERROR_INVALID_DRIVE:  mac_errno = 2;  break;  /* ENOENT */
    case ERROR_ACCESS_DENIED:  case ERROR_SHARING_VIOLATION: mac_errno = 13; break; /* EACCES */
    case ERROR_FILE_EXISTS:    case ERROR_ALREADY_EXISTS: mac_errno = 17; break;  /* EEXIST */
    case ERROR_INVALID_HANDLE: mac_errno = 9;  break;                             /* EBADF */
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: mac_errno = 12; break;  /* ENOMEM */
    case ERROR_DIR_NOT_EMPTY:  mac_errno = 66; break;                             /* ENOTEMPTY */
    case ERROR_FILENAME_EXCED_RANGE: mac_errno = 63; break;                       /* ENAMETOOLONG */
    case ERROR_DIRECTORY:      mac_errno = 20; break;                             /* ENOTDIR */
    default:                   mac_errno = 5;  break;                             /* EIO */
    }
}

SYSV static int *m___error(void) { return &mac_errno; }

/* ------------------------------------------------------------------ */
/* Данные                                                              */
/* ------------------------------------------------------------------ */

static void *mac_stdinp, *mac_stdoutp, *mac_stderrp;   /* FILE Apple (macfile.c) */
static uint64_t mac_stack_chk_guard;

SYSV static void m___stack_chk_fail(void)
{
    fflush(stdout);
    fprintf(stderr, "*** stack smashing detected ***\n");
    exit_signal(6);
}

/* ------------------------------------------------------------------ */
/* Процесс                                                             */
/* ------------------------------------------------------------------ */

typedef void (SYSV *mac_vfn)(void);
static mac_vfn atexit_fns[128];
static int n_atexit;

SYSV static int m_atexit(mac_vfn f)
{
    if (n_atexit >= 128) return -1;
    atexit_fns[n_atexit++] = f;
    return 0;
}

/* __cxa_atexit(fn, arg, dso): деструкторы C++ (static) и thread-local */
typedef struct { void *fn, *arg; } cxa_entry;
static cxa_entry cxa_fns[256];
static int n_cxa;
SYSV static int m___cxa_atexit(void *fn, void *arg, void *dso)
{
    if (n_cxa >= 256) return -1;
    cxa_fns[n_cxa].fn = fn;
    cxa_fns[n_cxa++].arg = arg;
    return 0;
}
SYSV static void m___cxa_finalize(void *dso) {}
SYSV static int m___tlv_atexit(void *fn, void *arg) { return m___cxa_atexit(fn, arg, NULL); }

void libsys_exit(int code)
{
    trace_note("=== exit(%d)", code);
    while (n_atexit > 0) atexit_fns[--n_atexit]();
    while (n_cxa > 0) { cxa_entry e = cxa_fns[--n_cxa]; sysv_call2(e.fn, e.arg, NULL); }
    fflush(NULL);
    exit(code);
}

SYSV static void m_exit(int c)  { libsys_exit(c); }
SYSV static void m__exit(int c) { trace_note("=== _exit(%d)", c); console_restore(); _exit(c); }
SYSV static void m_abort(void)
{
    fflush(stdout);
    fprintf(stderr, "Abort trap: 6\n");
    exit_signal(6);   /* 128 + SIGABRT, как увидит shell на macOS */
}

/* ------------------------------------------------------------------ */
/* UTF-8 <-> UTF-16. macOS везде использует UTF-8, Windows — UTF-16.   */
/* ------------------------------------------------------------------ */

wchar_t *u8_to_w(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = malloc(n * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

char *w_to_u8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = malloc(n);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

/* Окружение храним сами, в UTF-8: это и есть environ macOS-программы */
static char **mac_environ, **own_env;
static int n_env, cap_env;

char **libsys_environ(void) { return mac_environ; }

static void env_init(void)
{
    wchar_t *block = GetEnvironmentStringsW();
    cap_env = 64;
    mac_environ = malloc(cap_env * sizeof(char *));
    for (wchar_t *p = block; *p; p += wcslen(p) + 1) {
        if (*p == L'=') continue;                /* служебные "=C:=C:\..." */
        if (n_env + 1 >= cap_env) mac_environ = realloc(mac_environ, (cap_env *= 2) * sizeof(char *));
        mac_environ[n_env++] = w_to_u8(p);
    }
    mac_environ[n_env] = NULL;
    own_env = mac_environ;
    FreeEnvironmentStringsW(block);
    /* Без PATH (например, bash его не экспортировал) программы не найдут ни одной команды */
    int pi_ = -1;
    for (int i = 0; i < n_env; i++) if (!strncmp(mac_environ[i], "PATH=", 5)) pi_ = i;
    if (pi_ < 0) {
        if (n_env + 2 >= cap_env) mac_environ = realloc(mac_environ, (cap_env += 4) * sizeof(char *));
        mac_environ[n_env++] = strdup("PATH=/opt/local/bin:/opt/local/sbin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
        mac_environ[n_env] = NULL;
    }
}

static void env_sync(void)
{
    /* программа может сама подменить environ (bash так делает): считаем по NULL */
    int n = 0;
    if (mac_environ) while (mac_environ[n]) n++;
    n_env = n;
}

static int env_find(const char *n, size_t nl)
{
    env_sync();
    for (int i = 0; i < n_env; i++)
        if (!strncmp(mac_environ[i], n, nl) && mac_environ[i][nl] == '=') return i;
    return -1;
}

SYSV static char *m_getenv(const char *n)
{
    int i = env_find(n, strlen(n));
    return i < 0 ? NULL : mac_environ[i] + strlen(n) + 1;
}

SYSV static int m_setenv(const char *n, const char *v, int overwrite)
{
    size_t nl = strlen(n);
    if (!nl || strchr(n, '=')) { mac_errno = 22; return -1; }
    int i = env_find(n, nl);
    if (i >= 0 && !overwrite) return 0;
    char *s = malloc(nl + strlen(v) + 2);
    sprintf(s, "%s=%s", n, v);
    if (i >= 0) mac_environ[i] = s;   /* старую строку не освобождаем: на неё могли сохранить указатель */
    else {
        if (n_env + 1 >= cap_env || !own_env || mac_environ != own_env) {
            /* массив мог прийти от программы: не realloc, а своя копия */
            cap_env = (n_env + 1) * 2 + 8;
            char **ne = malloc(cap_env * sizeof(char *));
            memcpy(ne, mac_environ, (size_t)n_env * sizeof(char *));
            mac_environ = own_env = ne;
        }
        mac_environ[n_env++] = s;
        mac_environ[n_env] = NULL;
    }
    wchar_t *wn = u8_to_w(n), *wv = u8_to_w(v);   /* для дочерних процессов */
    SetEnvironmentVariableW(wn, wv);
    free(wn); free(wv);
    return 0;
}

SYSV static int m_unsetenv(const char *n)
{
    int i = env_find(n, strlen(n));
    if (i >= 0) {
        mac_environ[i] = mac_environ[--n_env];
        mac_environ[n_env] = NULL;
    }
    wchar_t *wn = u8_to_w(n);
    SetEnvironmentVariableW(wn, NULL);
    free(wn);
    return 0;
}

const char *libsys_getenv(const char *n)
{
    int i = env_find(n, strlen(n));
    return i < 0 ? NULL : mac_environ[i] + strlen(n) + 1;
}

SYSV static char ***m__NSGetEnviron(void) { return &mac_environ; }

/* Задать переменную, только если её ещё нет (значения по умолчанию для macOS) */
int libsys_setenv_default(const char *name, const char *value) { return m_setenv(name, value, 0); }
int libsys_setenv(const char *name, const char *value) { return m_setenv(name, value, 1); }

SYSV static int m_getpid(void) { return (int)GetCurrentProcessId(); }
SYSV static unsigned m_sleep(unsigned s)
{
    ULONGLONG end = GetTickCount64() + (ULONGLONG)s * 1000;
    if (sig_wait(0, NULL, s * 1000) == (DWORD)-1) {
        ULONGLONG now = GetTickCount64();
        return now < end ? (unsigned)((end - now + 999) / 1000) : 0;
    }
    return 0;
}
SYSV static int m_usleep(unsigned us)
{
    if (sig_wait(0, NULL, (us + 999) / 1000) == (DWORD)-1) { mac_errno = 4; return -1; }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Память                                                              */
/* ------------------------------------------------------------------ */

#define MP_FN __attribute__((optimize("no-omit-frame-pointer")))
MP_FN SYSV static void *m_malloc(size_t n) { if (g_memprof) memprof_record(n); void *p = malloc(n); if (!p) mac_errno = 12; return p; }
MP_FN SYSV static void *m_calloc(size_t a, size_t b) { if (g_memprof) memprof_record(a * b); return calloc(a, b); }
MP_FN SYSV static void *m_realloc(void *p, size_t n) { if (g_memprof) memprof_record(n); return realloc(p, n); }
SYSV static void  m_free(void *p) { free(p); }

/* ------------------------------------------------------------------ */
/* Строки и память                                                     */
/* ------------------------------------------------------------------ */

SYSV static size_t m_strlen(const char *s) { return strlen(s); }
SYSV static size_t m_strnlen(const char *s, size_t n) { const char *z = memchr(s, 0, n); return z ? (size_t)(z - s) : n; }
SYSV static int    m_strcmp(const char *a, const char *b) { return strcmp(a, b); }
SYSV static int    m_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
SYSV static int    m_strcasecmp(const char *a, const char *b) { return _stricmp(a, b); }
SYSV static int    m_strncasecmp(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n); }
SYSV static char  *m_strcpy(char *d, const char *s) { return strcpy(d, s); }
SYSV static char  *m_strncpy(char *d, const char *s, size_t n) { return strncpy(d, s, n); }
SYSV static char  *m_strcat(char *d, const char *s) { return strcat(d, s); }
SYSV static char  *m_strncat(char *d, const char *s, size_t n) { return strncat(d, s, n); }
SYSV static char  *m_strchr(const char *s, int c) { return strchr(s, c); }
SYSV static char  *m_strrchr(const char *s, int c) { return strrchr(s, c); }
SYSV static char  *m_strstr(const char *a, const char *b) { return strstr(a, b); }
SYSV static size_t m_strspn(const char *a, const char *b) { return strspn(a, b); }
SYSV static size_t m_strcspn(const char *a, const char *b) { return strcspn(a, b); }
SYSV static char  *m_strpbrk(const char *a, const char *b) { return strpbrk(a, b); }
SYSV static char  *m_strtok(char *s, const char *d) { return strtok(s, d); }
SYSV static char  *m_strdup(const char *s) { size_t n = strlen(s) + 1; char *d = malloc(n); if (d) memcpy(d, s, n); return d; }
SYSV static char  *m_strndup(const char *s, size_t n) { size_t l = m_strnlen(s, n); char *d = malloc(l + 1); if (d) { memcpy(d, s, l); d[l] = 0; } return d; }
SYSV static size_t m_strlcpy(char *d, const char *s, size_t n)
{
    size_t l = strlen(s);
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; }
    return l;
}
SYSV static size_t m_strlcat(char *d, const char *s, size_t n)
{
    size_t dl = m_strnlen(d, n);
    if (dl == n) return n + strlen(s);
    return dl + m_strlcpy(d + dl, s, n - dl);
}

SYSV static void *m_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
SYSV static void *m_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
SYSV static void *m_memset(void *d, int c, size_t n) { return memset(d, c, n); }
SYSV static int   m_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
SYSV static void *m_memchr(const void *s, int c, size_t n) { return memchr(s, c, n); }
SYSV static void  m_bzero(void *d, size_t n) { memset(d, 0, n); }
SYSV static void  m_memset_pattern16(void *d, const void *pat, size_t n)
{
    /* специфичная для Darwin функция: clang подставляет её при оптимизации */
    uint8_t *p = d;
    while (n >= 16) { memcpy(p, pat, 16); p += 16; n -= 16; }
    memcpy(p, pat, n);
}

/* _FORTIFY_SOURCE: Apple clang с -O вызывает *_chk-версии */
SYSV static void *m___memcpy_chk(void *d, const void *s, size_t n, size_t dl) { if (n > dl) m_abort(); return memcpy(d, s, n); }
SYSV static void *m___memmove_chk(void *d, const void *s, size_t n, size_t dl) { if (n > dl) m_abort(); return memmove(d, s, n); }
SYSV static void *m___memset_chk(void *d, int c, size_t n, size_t dl) { if (n > dl) m_abort(); return memset(d, c, n); }
SYSV static char *m___strcpy_chk(char *d, const char *s, size_t dl) { if (strlen(s) >= dl) m_abort(); return strcpy(d, s); }
SYSV static char *m___strcat_chk(char *d, const char *s, size_t dl) { if (strlen(d) + strlen(s) >= dl) m_abort(); return strcat(d, s); }

/* ------------------------------------------------------------------ */
/* Числа. ВАЖНО: на macOS long = 64 бита, на Windows — 32.            */
/* ------------------------------------------------------------------ */

SYSV static int       m_atoi(const char *s) { return atoi(s); }
SYSV static long long m_atol(const char *s) { return atoll(s); }
SYSV static double    m_atof(const char *s) { return atof(s); }
SYSV static long long m_strtol(const char *s, char **e, int b)  { errno = 0; long long r = strtoll(s, e, b); if (errno) set_err(); return r; }
SYSV static unsigned long long m_strtoul(const char *s, char **e, int b) { errno = 0; unsigned long long r = strtoull(s, e, b); if (errno) set_err(); return r; }
SYSV static double    m_strtod(const char *s, char **e) { errno = 0; double r = strtod(s, e); if (errno) set_err(); return r; }
SYSV static int       m_abs(int x) { return x < 0 ? -x : x; }
SYSV static long long m_labs(long long x) { return x < 0 ? -x : x; }

/* qsort/bsearch: компаратор — SysV-функция, а msvcrt вызовет его по Win64.
 * Нужен переходник: нативный компаратор, который зовёт macOS-компаратор. */
typedef int (SYSV *mac_cmp)(const void *, const void *);
#define cur_cmp (*(mac_cmp *)&ts_get()->cmp)
static int cmp_tramp(const void *a, const void *b) { return sysv_call2(ts_get()->cmp, a, b); }

SYSV static void m_qsort(void *base, size_t n, size_t sz, mac_cmp cmp)
{
    mac_cmp saved = cur_cmp;           /* на случай вложенного qsort из компаратора */
    cur_cmp = cmp;
    qsort(base, n, sz, cmp_tramp);
    cur_cmp = saved;
}

SYSV static void *m_bsearch(const void *key, const void *base, size_t n, size_t sz, mac_cmp cmp)
{
    mac_cmp saved = cur_cmp;
    cur_cmp = cmp;
    void *r = bsearch(key, base, n, sz, cmp_tramp);
    cur_cmp = saved;
    return r;
}

/* ------------------------------------------------------------------ */
/* stdio                                                               */
/* ------------------------------------------------------------------ */

/* open с FILE_SHARE_DELETE: как на POSIX, открытый файл можно переименовать и удалить
 * (clang переименовывает временный файл, пока он ещё открыт) */
static int open_sharing(const wchar_t *wp, int w, int pm)
{
    DWORD acc = (w & 3) == _O_RDONLY ? GENERIC_READ : (w & 3) == _O_WRONLY ? GENERIC_WRITE : (GENERIC_READ | GENERIC_WRITE);
    DWORD disp;
    if ((w & _O_CREAT) && (w & _O_EXCL)) disp = CREATE_NEW;
    else if ((w & _O_CREAT) && (w & _O_TRUNC)) disp = CREATE_ALWAYS;
    else if (w & _O_CREAT) disp = OPEN_ALWAYS;
    else if (w & _O_TRUNC) disp = TRUNCATE_EXISTING;
    else disp = OPEN_EXISTING;
    DWORD attrs = ((w & _O_CREAT) && !(pm & _S_IWRITE)) ? FILE_ATTRIBUTE_READONLY : FILE_ATTRIBUTE_NORMAL;
    HANDLE h = CreateFileW(wp, acc, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, disp, attrs, NULL);
    if (h == INVALID_HANDLE_VALUE) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    int fd = _open_osfhandle((intptr_t)h, w & (_O_APPEND | _O_BINARY | _O_RDONLY));
    if (fd < 0) { CloseHandle(h); mac_errno = 24; return -1; }
    return fd;
}

SYSV static void *m_fopen(const char *path, const char *mode)
{
    /* на macOS нет «текстового режима»: всегда открываем бинарно */
    char m[16];
    size_t l = strlen(mode);
    if (l > 12) l = 12;
    memcpy(m, mode, l); m[l] = 0;
    if (!strchr(m, 'b')) strcat(m, "b");
    wchar_t *wp = path_to_win(path), *wm = u8_to_w(m);
    if (strpbrk(m, "wa+") && !fs_may_modify(wp, FSM_FOLLOW)) { free(wp); free(wm); return NULL; }
    int ow = _O_BINARY, plus = strchr(m, '+') != NULL;
    if (m[0] == 'r') ow |= plus ? _O_RDWR : _O_RDONLY;
    else if (m[0] == 'w') ow |= (plus ? _O_RDWR : _O_WRONLY) | _O_CREAT | _O_TRUNC;
    else if (m[0] == 'a') ow |= (plus ? _O_RDWR : _O_WRONLY) | _O_CREAT | _O_APPEND;
    else { free(wp); free(wm); mac_errno = 22; return NULL; }
    if (m[0] == 'w' && strchr(m, 'x')) ow |= _O_EXCL;
    FILE *f = NULL;
    DWORD fa = GetFileAttributesW(wp);
    if (fa != INVALID_FILE_ATTRIBUTES && (fa & FILE_ATTRIBUTE_DIRECTORY)) f = _wfopen(wp, wm);   /* каталог — как раньше */
    else {
        int fd = open_sharing(wp, ow, _S_IREAD | _S_IWRITE);
        if (fd >= 0 && !(f = _wfdopen(fd, wm))) _close(fd);
        if (fd >= 0 && f) { fd_noinherit(fd); free(wp); free(wm); return mf_wrap(f, mode); }
        free(wp); free(wm);
        return mf_wrap(NULL, mode);
    }
    if (!f) set_err();
    else fd_noinherit(_fileno(f));
    free(wp); free(wm);
    return mf_wrap(f, mode);
}

/* Все функции ниже получают FILE Apple (macfile.c); U(f) — поток msvcrt внутри */
#define U(f) mf_u(f)
/* Запись через stdio в закрытый pipe: на macOS — SIGPIPE (по умолчанию смерть без сообщений),
 * иначе EPIPE; msvcrt оставляет errno пустым, и bash писал «write error: Undefined error: 0» */
int sig_raise_self(int s);
static void pipe_err_u(FILE *u)
{
    if (!u || !ferror(u)) return;
    if (errno && errno != EPIPE && errno != EINVAL) return;
    int fd = _fileno(u);
    if (fd < 0 || GetFileType((HANDLE)_get_osfhandle(fd)) != FILE_TYPE_PIPE) return;
    mac_errno = 32;
    sig_raise_self(13);
}
static void stdio_pipe_err(void *f) { pipe_err_u(mf_u(f)); }
#define SYNC_RET(T, expr) do { T r_ = (expr); mf_sync(f); stdio_pipe_err(f); return r_; } while (0)
SYSV static int    m_fclose(void *f)
{
    FILE *u = U(f);
    if (!u) { mac_errno = 9; return -1; }
    int r = fclose(u);
    mf_release(f);
    return r;
}
SYSV static int    m_fflush(void *f) { if (!f) return fflush(NULL); SYNC_RET(int, fflush(U(f))); }
SYSV static int    m_fputs(const char *s, void *f) { SYNC_RET(int, fputs(s, U(f))); }
SYSV static int    m_puts(const char *s) { return puts(s); }
SYSV static int    m_fputc(int c, void *f) { SYNC_RET(int, fputc(c, U(f))); }
SYSV static int    m_putchar(int c) { return putchar(c); }
SYSV static int    m_fgetc(void *f) { SYNC_RET(int, fgetc(U(f))); }
SYSV static int    m_getchar(void) { return getchar(); }
SYSV static int    m_ungetc(int c, void *f) { SYNC_RET(int, ungetc(c, U(f))); }
SYSV static char  *m_fgets(char *s, int n, void *f) { SYNC_RET(char *, fgets(s, n, U(f))); }
SYSV static size_t m_fwrite(const void *p, size_t a, size_t b, void *f) { SYNC_RET(size_t, fwrite(p, a, b, U(f))); }
SYSV static size_t m_fread(void *p, size_t a, size_t b, void *f) { SYNC_RET(size_t, fread(p, a, b, U(f))); }
SYSV static int    m_feof(void *f) { return feof(U(f)); }
SYSV static int    m_ferror(void *f) { return ferror(U(f)); }
SYSV static void   m_clearerr(void *f) { clearerr(U(f)); mf_sync(f); }
SYSV static int    m_fileno(void *f) { return _fileno(U(f)); }
SYSV static int    m_fseek(void *f, long long off, int wh) { SYNC_RET(int, _fseeki64(U(f), off, wh)); }  /* long! */
SYSV static long long m_ftell(void *f) { return _ftelli64(U(f)); }
SYSV static int m_fgetpos(void *f, long long *pos) { long long p = _ftelli64(U(f)); if (p < 0) return -1; *pos = p; return 0; }
SYSV static int m_fsetpos(void *f, const long long *pos) { SYNC_RET(int, _fseeki64(U(f), *pos, SEEK_SET)); }
SYSV static void   m_rewind(void *f) { rewind(U(f)); mf_sync(f); }
static int unlink_w(const wchar_t *w);
SYSV static int    m_remove(const char *p)
{
    /* remove: файл — как unlink, пустая папка — как rmdir */
    wchar_t *w = path_to_win(p);
    if (!fs_may_modify(w, 0)) { free(w); return -1; }
    DWORD a = GetFileAttributesW(w);
    int r;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
        r = RemoveDirectoryW(w) ? 0 : -1;
        if (r) libsys_set_errno_from_win32(GetLastError());
    } else {
        r = unlink_w(w);
        if (r) set_err();
    }
    free(w);
    return r;
}
SYSV static int    m_rename(const char *a, const char *b)
{
    /* POSIX rename заменяет существующий файл, Windows — нет */
    wchar_t *wa = path_to_win(a), *wb = path_to_win(b);
    if (!fs_may_modify(wa, 0) || !fs_may_modify(wb, 0)) { free(wa); free(wb); return -1; }
    BOOL ok = MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING);
    if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
        /* заменяемый файл «только для чтения»: POSIX это не мешает */
        DWORD at = GetFileAttributesW(wb);
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_READONLY) && !(at & FILE_ATTRIBUTE_DIRECTORY) &&
            SetFileAttributesW(wb, at & ~FILE_ATTRIBUTE_READONLY)) {
            ok = MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING);
            if (!ok) { DWORD e = GetLastError(); SetFileAttributesW(wb, at); SetLastError(e); }
        }
    }
    free(wa); free(wb);
    if (ok) return 0;
    mac_errno = GetLastError() == ERROR_ACCESS_DENIED ? 13 : 2;
    return -1;
}
SYSV static int m_setvbuf(void *f, char *buf, int mode, size_t sz)
{
    int w = mode == 0 ? _IOFBF : mode == 1 ? _IOLBF : _IONBF;   /* константы разные! */
    return setvbuf(U(f), buf, w, sz);
}

SYSV static void m_perror(const char *s)
{
    const char *msg = mac_strerror(mac_errno);
    fflush(stdout);
    if (s && *s) fprintf(stderr, "%s: %s\n", s, msg);
    else fprintf(stderr, "%s\n", msg);
}
static const char *const mac_errmsg[] = {
    "Undefined error: 0", "Operation not permitted", "No such file or directory", "No such process",
    "Interrupted system call", "Input/output error", "Device not configured", "Argument list too long",
    "Exec format error", "Bad file descriptor", "No child processes", "Resource deadlock avoided",
    "Cannot allocate memory", "Permission denied", "Bad address", "Block device required",
    "Resource busy", "File exists", "Cross-device link", "Operation not supported by device",
    "Not a directory", "Is a directory", "Invalid argument", "Too many open files in system",
    "Too many open files", "Inappropriate ioctl for device", "Text file busy", "File too large",
    "No space left on device", "Illegal seek", "Read-only file system", "Too many links",
    "Broken pipe", "Numerical argument out of domain", "Result too large",
    "Resource temporarily unavailable", "Operation now in progress", "Operation already in progress",
    "Socket operation on non-socket", "Destination address required", "Message too long",
    "Protocol wrong type for socket", "Protocol not available", "Protocol not supported",
    "Socket type not supported", "Operation not supported", "Protocol family not supported",
    "Address family not supported by protocol family", "Address already in use",
    "Can't assign requested address", "Network is down", "Network is unreachable",
    "Network dropped connection on reset", "Software caused connection abort",
    "Connection reset by peer", "No buffer space available", "Socket is already connected",
    "Socket is not connected", "Can't send after socket shutdown", "Too many references",
    "Operation timed out", "Connection refused", "Too many levels of symbolic links",
    "File name too long", "Host is down", "No route to host", "Directory not empty",
};
const char *mac_strerror(int e)
{
    static char buf[32];
    if (e >= 0 && e < (int)(sizeof mac_errmsg / sizeof mac_errmsg[0])) return mac_errmsg[e];
    if (e == 92) return "Illegal byte sequence";
    snprintf(buf, sizeof buf, "Unknown error: %d", e);
    return buf;
}
SYSV static const char *m_strerror(int e) { return mac_strerror(e); }

/* --- printf-семейство: вызываются из ассемблерных thunk_* --- */

static int out_file(FILE *f, char *s, size_t n)
{
    size_t w = fwrite(s, 1, n, f);
    free(s);
    if (w != n) pipe_err_u(f);
    return w == n ? (int)n : -1;
}

static int out_buf(char *buf, size_t size, char *s, size_t n)
{
    if (size) {
        size_t c = n < size - 1 ? n : size - 1;
        memcpy(buf, s, c);
        buf[c] = 0;
    }
    free(s);
    return (int)n;
}

#define VA_AT(ngp) sysv_va va = { (ngp) * 8, 48, ovf, (uint8_t *)regs }

int impl_printf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(1); size_t n;
    char *s = mac_vformat((const char *)regs[0], &va, &n);
    return out_file(stdout, s, n);
}
int impl_fprintf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(2); size_t n;
    char *s = mac_vformat((const char *)regs[1], &va, &n);
    int r = out_file(mf_u((void *)regs[0]), s, n);
    mf_sync((void *)regs[0]);
    return r;
}
int impl_dprintf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(2); size_t n;
    char *s = mac_vformat((const char *)regs[1], &va, &n);
    int r = _write((int)regs[0], s, (unsigned)n);
    free(s);
    return r;
}
int impl_sprintf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(2); size_t n;
    char *s = mac_vformat((const char *)regs[1], &va, &n);
    return out_buf((char *)regs[0], (size_t)-1, s, n);
}
int impl_snprintf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(3); size_t n;
    char *s = mac_vformat((const char *)regs[2], &va, &n);
    return out_buf((char *)regs[0], (size_t)regs[1], s, n);
}
/* __sprintf_chk(buf, flag, buflen, fmt, ...) */
int impl_sprintf_chk(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(4); size_t n;
    char *s = mac_vformat((const char *)regs[3], &va, &n);
    if (n >= (size_t)regs[2]) m_abort();
    return out_buf((char *)regs[0], (size_t)regs[2], s, n);
}
/* __snprintf_chk(buf, maxlen, flag, buflen, fmt, ...) */
int impl_snprintf_chk(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(5); size_t n;
    if ((size_t)regs[1] > (size_t)regs[3]) m_abort();
    char *s = mac_vformat((const char *)regs[4], &va, &n);
    return out_buf((char *)regs[0], (size_t)regs[1], s, n);
}
const char *libsys_progname(void);
static void do_warn(const char *fmt, sysv_va *va, int with_errno)
{
    int e = mac_errno;
    fflush(stdout);
    fprintf(stderr, "%s: ", libsys_progname());
    if (fmt) {
        size_t n; char *s = mac_vformat(fmt, va, &n);
        fputs(s, stderr);
        free(s);
        if (with_errno) fputs(": ", stderr);
    }
    if (with_errno) fputs(mac_strerror(e), stderr);
    fputc('\n', stderr);
    fflush(stderr);
}
int impl_warn(uint64_t *regs, uint8_t *ovf)  { VA_AT(1); do_warn((const char *)regs[0], &va, 1); return 0; }
int impl_warnx(uint64_t *regs, uint8_t *ovf) { VA_AT(1); do_warn((const char *)regs[0], &va, 0); return 0; }
int impl_err(uint64_t *regs, uint8_t *ovf)   { VA_AT(2); do_warn((const char *)regs[1], &va, 1); libsys_exit((int)regs[0]); return 0; }
int impl_errx(uint64_t *regs, uint8_t *ovf)  { VA_AT(2); do_warn((const char *)regs[1], &va, 0); libsys_exit((int)regs[0]); return 0; }
SYSV static void m_vwarn(const char *fmt, sysv_va *ap)  { do_warn(fmt, ap, 1); }
SYSV static void m_vwarnx(const char *fmt, sysv_va *ap) { do_warn(fmt, ap, 0); }
SYSV static void m_verr(int ev, const char *fmt, sysv_va *ap)  { do_warn(fmt, ap, 1); libsys_exit(ev); }
SYSV static void m_verrx(int ev, const char *fmt, sysv_va *ap) { do_warn(fmt, ap, 0); libsys_exit(ev); }

/* swprintf: wchar_t macOS — 32 бита; форматируем как UTF-8 и переводим обратно */
int impl_swprintf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(3);
    uint32_t *out = (uint32_t *)regs[0];
    size_t cap = (size_t)regs[1];
    const uint32_t *wf = (const uint32_t *)regs[2];
    size_t fl = 0;
    while (wf[fl]) fl++;
    char *f8 = malloc(fl * 4 + 1), *q = f8;
    for (size_t i = 0; i < fl; i++) {
        uint32_t c = wf[i];
        if (c < 0x80) *q++ = (char)c;
        else if (c < 0x800) { *q++ = (char)(0xc0 | c >> 6); *q++ = (char)(0x80 | (c & 0x3f)); }
        else if (c < 0x10000) { *q++ = (char)(0xe0 | c >> 12); *q++ = (char)(0x80 | ((c >> 6) & 0x3f)); *q++ = (char)(0x80 | (c & 0x3f)); }
        else { *q++ = (char)(0xf0 | c >> 18); *q++ = (char)(0x80 | ((c >> 12) & 0x3f)); *q++ = (char)(0x80 | ((c >> 6) & 0x3f)); *q++ = (char)(0x80 | (c & 0x3f)); }
    }
    *q = 0;
    size_t n; char *s = mac_vformat(f8, &va, &n);
    free(f8);
    size_t o = 0;
    for (size_t i = 0; i < n; ) {
        unsigned char b = (unsigned char)s[i];
        uint32_t c; int l;
        if (b < 0x80) { c = b; l = 1; }
        else if ((b >> 5) == 6) { c = b & 0x1f; l = 2; }
        else if ((b >> 4) == 14) { c = b & 0x0f; l = 3; }
        else { c = b & 0x07; l = 4; }
        for (int k = 1; k < l && i + (size_t)k < n; k++) c = c << 6 | ((unsigned char)s[i + (size_t)k] & 0x3f);
        i += (size_t)l;
        if (o + 1 >= cap) { free(s); if (cap) out[cap - 1] = 0; return -1; }
        out[o++] = c;
    }
    free(s);
    if (cap) out[o] = 0;
    return (int)o;
}

int impl_asprintf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(2); size_t n;
    *(char **)regs[0] = mac_vformat((const char *)regs[1], &va, &n);
    return (int)n;
}
int impl_sscanf(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(2);
    return mac_vsscanf((const char *)regs[0], (const char *)regs[1], &va);
}

/* Варианты с локалью (libc++): локаль пропускаем */
int impl_asprintf_l(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(3); size_t n;
    *(char **)regs[0] = mac_vformat((const char *)regs[2], &va, &n);
    return (int)n;
}
int impl_snprintf_l(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(4); size_t n;
    char *s = mac_vformat((const char *)regs[3], &va, &n);
    return out_buf((char *)regs[0], (size_t)regs[1], s, n);
}
int impl_sscanf_l(uint64_t *regs, uint8_t *ovf)
{
    VA_AT(3);
    return mac_vsscanf((const char *)regs[0], (const char *)regs[2], &va);
}

/* Точки входа из ассемблера (thunks.S) */
int thunk_printf(void), thunk_fprintf(void), thunk_sprintf(void), thunk_snprintf(void),
    thunk_dprintf(void), thunk_sscanf(void), thunk_asprintf(void), thunk_asprintf_l(void), thunk_snprintf_l(void), thunk_sscanf_l(void),
    thunk_warn(void), thunk_warnx(void), thunk_err(void), thunk_errx(void), thunk_swprintf(void), thunk_sprintf_chk(void), thunk_snprintf_chk(void);
void m_chkstk_darwin(void);

/* v-версии получают va_list от приложения: на macOS это указатель на sysv_va */
SYSV static int m_vprintf(const char *fmt, sysv_va *ap)
{
    size_t n; char *s = mac_vformat(fmt, ap, &n);
    return out_file(stdout, s, n);
}
SYSV static int m_vfprintf(void *f, const char *fmt, sysv_va *ap)
{
    size_t n; char *s = mac_vformat(fmt, ap, &n);
    int r = out_file(mf_u(f), s, n);
    mf_sync(f);
    return r;
}
SYSV static int m_vsprintf(char *buf, const char *fmt, sysv_va *ap)
{
    size_t n; char *s = mac_vformat(fmt, ap, &n);
    return out_buf(buf, (size_t)-1, s, n);
}
SYSV static int m_vsnprintf(char *buf, size_t size, const char *fmt, sysv_va *ap)
{
    size_t n; char *s = mac_vformat(fmt, ap, &n);
    return out_buf(buf, size, s, n);
}
SYSV static int m___vsnprintf_chk(char *buf, size_t size, int flag, size_t slen, const char *fmt, sysv_va *ap)
{
    if (size > slen) m_abort();
    size_t n; char *s = mac_vformat(fmt, ap, &n);
    return out_buf(buf, size, s, n);
}
SYSV static int m___vsprintf_chk(char *buf, int flag, size_t slen, const char *fmt, sysv_va *ap)
{
    size_t n; char *s = mac_vformat(fmt, ap, &n);
    if (n >= slen) m_abort();
    return out_buf(buf, (size_t)-1, s, n);
}
SYSV static int m_vasprintf(char **out, const char *fmt, sysv_va *ap)
{
    size_t n;
    *out = mac_vformat(fmt, ap, &n);
    return (int)n;
}
SYSV static int m_vsscanf(const char *str, const char *fmt, sysv_va *ap)
{
    return mac_vsscanf(str, fmt, ap);
}

/* ------------------------------------------------------------------ */
/* POSIX I/O                                                           */
/* ------------------------------------------------------------------ */

int libsys_open(const char *path, int flags, int mode)
{
    /* open() вариадический, но целые аргументы в SysV лежат в тех же
     * регистрах, что и у обычной функции, — thunk не нужен. */
    int w;
    switch (flags & 3) {
    case 0:  w = _O_RDONLY; break;
    case 1:  w = _O_WRONLY; break;
    default: w = _O_RDWR;   break;
    }
    if (flags & 0x0008) w |= _O_APPEND;   /* macOS O_APPEND = 0x8   (совпадает) */
    if (flags & 0x0200) w |= _O_CREAT;    /* macOS O_CREAT  = 0x200 (Win: 0x100) */
    if (flags & 0x0400) w |= _O_TRUNC;    /* macOS O_TRUNC  = 0x400 (Win: 0x200) */
    if (flags & 0x0800) w |= _O_EXCL;     /* macOS O_EXCL   = 0x800 (Win: 0x400) */
    w |= _O_BINARY;
    int pm = _S_IREAD | ((mode & 0222) ? _S_IWRITE : 0);
    wchar_t *wp = path_to_win(path);
    if (((flags & 3) || (flags & 0x0e08)) && !fs_may_modify(wp, FSM_FOLLOW)) { free(wp); return -1; }   /* запись, O_APPEND/CREAT/TRUNC/EXCL */
    DWORD attr = GetFileAttributesW(wp);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        /* каталог: fd для fstat, fchdir, fdopendir и *at-функций */
        int fd = (flags & 3) ? (mac_errno = 21, -1) : dirfd_open_w(wp);   /* EISDIR на запись */
        free(wp);
        return fd;
    }
    int r = open_sharing(wp, w, pm);
    if (r >= 0) {
        fd_noinherit(r);
        fd_set_cloexec(r, (flags & 0x1000000) != 0);   /* O_CLOEXEC */
    }
    free(wp);
    return r;
}
SYSV static int m_open(const char *path, int flags, int mode) { return libsys_open(path, flags, mode); }

/* read/write — безопасные точки для сигналов; чтение можно прервать (EINTR) */
SYSV static long long m_read(int fd, void *b, size_t n)
{
    if (sock_is(fd)) {
        if (sig_deliverable() && sig_check() == 2) { mac_errno = 4; return -1; }
        return sock_read(fd, b, (unsigned)(n > 0x7fffffff ? 0x7fffffff : n));
    }
    if (fd_nonblock(fd)) {
        /* неблокирующий pipe: данных нет — EAGAIN, другая сторона закрыта — конец */
        HANDLE h = (HANDLE)_get_osfhandle(fd);
        if (GetFileType(h) == FILE_TYPE_PIPE) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) return 0;
            if (!avail) { mac_errno = 35; return -1; }
            if (n > avail) n = avail;
        }
    }
    for (;;) {
        if (sig_deliverable() && sig_check() == 2) { mac_errno = 4; return -1; }
        if (n > 0x7fffffff) n = 0x7fffffff;
        sig_io_begin();
        int r = tty_read(fd, b, (unsigned)n);
        sig_io_end();
        if (r < 0) set_err();
        if (r <= 0 && sig_deliverable()) {      /* прервали сигналом (Ctrl+C, kill) */
            int s = sig_check();
            if (s == 2) { mac_errno = 4; return -1; }
            if (s == 1) continue;
        }
        if (r < 0 && errno == EPIPE) return 0;  /* закрытый с другой стороны pipe — конец данных */
        return r;
    }
}
SYSV static long long m_write(int fd, const void *b, size_t n)
{
    if (sig_deliverable() && sig_check() == 2) { mac_errno = 4; return -1; }
    if (n > 0x7fffffff) n = 0x7fffffff;
    if (sock_is(fd)) return sock_write(fd, b, (unsigned)n);
    int r = _write(fd, b, (unsigned)n);
    if (r < 0) {
        set_err();
        if (errno == EPIPE || errno == EINVAL) {
            /* писатель в закрытый pipe: SIGPIPE (по умолчанию — смерть) */
            DWORD ty = GetFileType((HANDLE)_get_osfhandle(fd));
            if (ty == FILE_TYPE_PIPE) { mac_errno = 32; sig_raise_self(13); }
        }
    }
    return r;
}
SYSV static int  m_close(int fd)
{
    if (sock_is(fd)) { fd_set_cloexec(fd, 0); return sock_close(fd); }
    dirfd_forget(fd);
    int r = _close(fd);
    if (r < 0) set_err(); else fd_set_cloexec(fd, 0);
    return r;
}
SYSV static long long m_lseek(int fd, long long off, int wh) { long long r = _lseeki64(fd, off, wh); if (r < 0) set_err(); return r; }
/* На Mac удалить можно и файл без права записи (важны права папки), а Windows
 * не даёт удалить файл с атрибутом «только чтение»: снимаем его и пробуем снова */
static int unlink_w(const wchar_t *w)
{
    int r = _wunlink(w);
    if (r < 0 && errno == EACCES) {
        DWORD a = GetFileAttributesW(w);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY) && !(a & FILE_ATTRIBUTE_DIRECTORY) &&
            SetFileAttributesW(w, a & ~FILE_ATTRIBUTE_READONLY)) {
            r = _wunlink(w);
            if (r < 0) { int e = errno; SetFileAttributesW(w, a); errno = e; }
        }
    }
    return r;
}
SYSV static int  m_unlink(const char *p) { wchar_t *w = path_to_win(p); if (!fs_may_modify(w, 0)) { free(w); return -1; } int r = unlink_w(w); if (r < 0) set_err(); free(w); return r; }
int path_looks_executable(const wchar_t *w);
SYSV static int  m_access(const char *p, int m)
{
    wchar_t *w = path_to_win(p);
    int r = _waccess(w, m & 6);
    if (r < 0) set_err();
    else if ((m & 2) && !fs_may_modify(w, FSM_FOLLOW | FSM_QUIET)) { mac_errno = 13; r = -1; }   /* W_OK */
    else if ((m & 1) && !path_looks_executable(w)) { mac_errno = 13; r = -1; }   /* X_OK */
    free(w);
    return r;
}

/* ------------------------------------------------------------------ */
/* Время и математика                                                  */
/* ------------------------------------------------------------------ */

SYSV static long long m_time(long long *t) { long long r = _time64(NULL); if (t) *t = r; return r; }
SYSV static unsigned long long m_clock(void)
{
    /* CLOCKS_PER_SEC: macOS 1 000 000, Windows 1 000 */
    return (unsigned long long)clock() * (1000000 / CLOCKS_PER_SEC);
}

SYSV static double m_sqrt(double x) { return sqrt(x); }
SYSV static double m_sin(double x) { return sin(x); }
SYSV static double m_cos(double x) { return cos(x); }
SYSV static double m_tan(double x) { return tan(x); }
SYSV static double m_atan2(double y, double x) { return atan2(y, x); }
SYSV static double m_pow(double x, double y) { return pow(x, y); }
SYSV static double m_exp(double x) { return exp(x); }
SYSV static double m_log(double x) { return log(x); }
SYSV static double m_log10(double x) { return log10(x); }
SYSV static double m_floor(double x) { return floor(x); }
SYSV static double m_ceil(double x) { return ceil(x); }
SYSV static double m_round(double x) { return round(x); }
SYSV static double m_fabs(double x) { return fabs(x); }
SYSV static double m_fmod(double x, double y) { return fmod(x, y); }

/* Darwin-специфика: sin и cos одним вызовом, результат в xmm0/xmm1 */
typedef struct { double s, c; } sincos_ret;
SYSV static sincos_ret m___sincos_stret(double x) { sincos_ret r = { sin(x), cos(x) }; return r; }

/* ------------------------------------------------------------------ */
/* Таблица экспорта                                                    */
/* ------------------------------------------------------------------ */

#define F(sym, fn) { #sym, (void *)(fn) }

static const struct { const char *name; void *addr; } shims[] = {
    /* данные */
    F(___stdinp, &mac_stdinp),
    F(___stdoutp, &mac_stdoutp),
    F(___stderrp, &mac_stderrp),
    F(___stack_chk_guard, &mac_stack_chk_guard),
    /* процесс */
    F(___stack_chk_fail, m___stack_chk_fail),
    F(____chkstk_darwin, m_chkstk_darwin),   /* C-имя ___chkstk_darwin + '_' от Mach-O */
    F(___error, m___error),
    F(_exit, m_exit),
    F(__exit, m__exit),
    F(_abort, m_abort),
    F(_atexit, m_atexit), F(___cxa_atexit, m___cxa_atexit), F(___cxa_finalize, m___cxa_finalize),
    F(__tlv_atexit, m___tlv_atexit),
    F(_getenv, m_getenv),
    F(_setenv, m_setenv),
    F(_unsetenv, m_unsetenv),
    F(__NSGetEnviron, m__NSGetEnviron),
    F(_environ, &mac_environ),
    F(_getpid, m_getpid),
    F(_sleep, m_sleep),
    F(_usleep, m_usleep),
    /* память */
    F(_malloc, m_malloc),
    F(_calloc, m_calloc),
    F(_realloc, m_realloc),
    F(_free, m_free),
    /* строки */
    F(_strlen, m_strlen),
    F(_strnlen, m_strnlen),
    F(_strcmp, m_strcmp),
    F(_strncmp, m_strncmp),
    F(_strcasecmp, m_strcasecmp),
    F(_strncasecmp, m_strncasecmp),
    F(_strcpy, m_strcpy),
    F(_strncpy, m_strncpy),
    F(_strcat, m_strcat),
    F(_strncat, m_strncat),
    F(_strchr, m_strchr),
    F(_strrchr, m_strrchr),
    F(_strstr, m_strstr),
    F(_strspn, m_strspn),
    F(_strcspn, m_strcspn),
    F(_strpbrk, m_strpbrk),
    F(_strtok, m_strtok),
    F(_strdup, m_strdup),
    F(_strndup, m_strndup),
    F(_strlcpy, m_strlcpy),
    F(_strlcat, m_strlcat),
    F(_strerror, m_strerror),
    F(_memcpy, m_memcpy),
    F(_memmove, m_memmove),
    F(_memset, m_memset),
    F(_memcmp, m_memcmp),
    F(_memchr, m_memchr),
    F(_bzero, m_bzero),
    F(___bzero, m_bzero),
    F(_memset_pattern16, m_memset_pattern16),
    F(___memcpy_chk, m___memcpy_chk),
    F(___memmove_chk, m___memmove_chk),
    F(___memset_chk, m___memset_chk),
    F(___strcpy_chk, m___strcpy_chk),
    F(___strcat_chk, m___strcat_chk),
    /* числа */
    F(_atoi, m_atoi),
    F(_atol, m_atol),
    F(_atoll, m_atol),
    F(_atof, m_atof),
    F(_strtol, m_strtol),
    F(_strtoll, m_strtol),
    F(_strtoul, m_strtoul),
    F(_strtoull, m_strtoul),
    F(_strtod, m_strtod),
    F(_abs, m_abs),
    F(_labs, m_labs),
    F(_llabs, m_labs),
    F(_qsort, m_qsort),
    F(_bsearch, m_bsearch),
    /* stdio */
    F(_fopen, m_fopen),
    F(_fclose, m_fclose),
    F(_fflush, m_fflush),
    F(_fputs, m_fputs),
    F(_puts, m_puts),
    F(_fputc, m_fputc),
    F(_putc, m_fputc),
    F(_putchar, m_putchar),
    F(_fgetc, m_fgetc),
    F(_getc, m_fgetc),
    F(_getchar, m_getchar),
    F(_ungetc, m_ungetc),
    F(_fgets, m_fgets),
    F(_fwrite, m_fwrite),
    F(_fread, m_fread),
    F(_feof, m_feof),
    F(_ferror, m_ferror),
    F(_clearerr, m_clearerr),
    F(_fileno, m_fileno),
    F(_fseek, m_fseek),
    F(_fseeko, m_fseek),
    F(_ftell, m_ftell),
    F(_ftello, m_ftell),
    F(_rewind, m_rewind),
    F(_remove, m_remove),
    F(_rename, m_rename),
    F(_setvbuf, m_setvbuf),
    F(_perror, m_perror),
    F(_printf, thunk_printf),
    F(_fprintf, thunk_fprintf),
    F(_sprintf, thunk_sprintf),
    F(_snprintf, thunk_snprintf),
    F(_dprintf, thunk_dprintf),
    F(_sscanf, thunk_sscanf), F(_asprintf, thunk_asprintf),
    F(_asprintf_l, thunk_asprintf_l), F(_snprintf_l, thunk_snprintf_l), F(_sscanf_l, thunk_sscanf_l),
    F(_warn, thunk_warn), F(_warnx, thunk_warnx), F(_err, thunk_err), F(_errx, thunk_errx), F(_swprintf, thunk_swprintf),
    F(_vwarn, m_vwarn), F(_vwarnx, m_vwarnx), F(_verr, m_verr), F(_verrx, m_verrx),
    F(___sprintf_chk, thunk_sprintf_chk),
    F(___snprintf_chk, thunk_snprintf_chk),
    F(_vprintf, m_vprintf),
    F(_vfprintf, m_vfprintf),
    F(_vsprintf, m_vsprintf),
    F(_vsnprintf, m_vsnprintf),
    F(_vasprintf, m_vasprintf), F(___vsnprintf_chk, m___vsnprintf_chk), F(___vsprintf_chk, m___vsprintf_chk),
    F(_fgetpos, m_fgetpos), F(_fsetpos, m_fsetpos), F(__Exit, m__exit),
    F(_vsscanf, m_vsscanf),
    /* POSIX I/O */
    F(_open, m_open),
    F(_read, m_read),
    F(_write, m_write),
    F(_close, m_close),
    F(_lseek, m_lseek),
    F(_unlink, m_unlink),
    F(_access, m_access),
    /* время, математика */
    F(_time, m_time),
    F(_clock, m_clock),
    F(_sqrt, m_sqrt),
    F(_sin, m_sin),
    F(_cos, m_cos),
    F(_tan, m_tan),
    F(_atan2, m_atan2),
    F(_pow, m_pow),
    F(_exp, m_exp),
    F(_log, m_log),
    F(_log10, m_log10),
    F(_floor, m_floor),
    F(_ceil, m_ceil),
    F(_round, m_round),
    F(_fabs, m_fabs),
    F(_fmod, m_fmod),
    F(___sincos_stret, m___sincos_stret),
};

static void *shim_lookup_exact(const char *name)
{
    for (size_t i = 0; i < sizeof shims / sizeof shims[0]; i++)
        if (!strcmp(shims[i].name, name)) return shims[i].addr;
    for (const struct shim_entry *e = pthread_shims; e->name; e++)
        if (!strcmp(e->name, name)) return e->addr;
    for (const struct shim_entry *e = extra_shims; e->name; e++)
        if (!strcmp(e->name, name)) return e->addr;
    for (const struct shim_entry *e = posixfs_shims; e->name; e++)
        if (!strcmp(e->name, name)) return e->addr;
    const struct shim_entry *const more[] = {
        sock_shims, at_shims, process_shims, signal_shims, tty_shims, unix_shims, unix_shims2, wchar_shims, regex_shims, iconv_shims, getopt_shims, more_shims
    };
    for (size_t t = 0; t < sizeof more / sizeof more[0]; t++)
        for (const struct shim_entry *e = more[t]; e->name; e++)
            if (!strcmp(e->name, name)) return e->addr;
    for (const struct shim_entry *e = dyld_shims; e->name; e++)
        if (!strcmp(e->name, name)) return e->addr;
    return NULL;
}

/*
 * Apple помечает варианты функций суффиксами: _fopen$DARWIN_EXTSN,
 * _realpath$DARWIN_EXTSN, _write$UNIX2003… Это та же функция с POSIX-
 * поведением, и наша реализация подходит. Исключение — $INODE64:
 * такие варианты работают с другой раскладкой struct stat/dirent,
 * их нужно реализовывать отдельно.
 */
void *shim_lookup(const char *name)
{
    void *a = shim_lookup_exact(name);
    if (a) return a;
    /* xxx_l(..., locale): локаль идёт последним аргументом, лишний аргумент SysV-функции не мешает —
     * берём xxx. printf/scanf-семейство (локаль в середине) сюда не относится: у них свои входы. */
    size_t nl_ = strlen(name);
    if (nl_ > 3 && nl_ < 120 && !strcmp(name + nl_ - 2, "_l") && !strstr(name, "printf") && !strstr(name, "scanf")) {
        char base[128];
        memcpy(base, name, nl_ - 2);
        base[nl_ - 2] = 0;
        if ((a = shim_lookup_exact(base))) return a;
    }
    const char *dollar = strchr(name, '$');
    if (!dollar || strstr(dollar, "INODE64")) return NULL;
    char base[128];
    size_t n = (size_t)(dollar - name);
    if (n >= sizeof base) return NULL;
    memcpy(base, name, n);
    base[n] = 0;
    return shim_lookup_exact(base);
}

void libsys_init(void)
{
    memprof_init();
    proc_init();
    env_init();
    tty_init();
    posixfs_init();
    libc_extra_init();

    /* macOS не превращает \n в \r\n — переводим стандартные потоки в бинарный режим */
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    mac_stdinp = mf_std(0);
    mac_stdoutp = mf_std(1);
    mac_stderrp = mf_std(2);

    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    mac_stack_chk_guard = ((uint64_t)t.QuadPart * 0x9E3779B97F4A7C15ull ^ (uintptr_t)&t) & ~0xFFull;
}
