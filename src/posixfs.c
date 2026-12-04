/*
 * posixfs.c — пути macOS поверх файловой системы Windows и работа с каталогами.
 *
 * Песочница: ВСЕ абсолютные пути macOS ведут внутрь корня macload
 * (MACLOAD_ROOT или папка root\ рядом с macload.exe) и никогда — в
 * реальные системные папки:
 *   /tmp, /private/tmp,
 *   /var/tmp              ->  <корень>\tmp
 *   /dev/null, /dev/tty   ->  NUL, CON
 *   /остальное            <-> <корень>\остальное   (в т.ч. /Users/<имя> — домашний каталог)
 * Снаружи песочницы программа видит только то, что ей явно дали:
 *   C:\..., \\server\...  ->  как есть (путь Windows из командной строки)
 *   относительные пути    ->  как есть (от текущей папки)
 * Обратно (getcwd, realpath): путь внутри корня -> путь macOS, путь снаружи ->
 * путь Windows с прямыми слешами ("C:/Users/имя/Desktop"), который снова
 * принимается на вход.
 * Абсолютные POSIX-пути сначала нормализуются (".", "..", "//"), поэтому
 * "/../../x" — это "/x", и за пределы корня не выйти.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <io.h>
#include "loader.h"

int  *libsys_errno_ptr(void);
void  libsys_set_errno_from_win32(DWORD err);
int   libsys_setenv_default(const char *name, const char *value);
int   libsys_setenv(const char *name, const char *value);
const char *libsys_getenv(const char *name);
#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))

#define M_ENOENT   2
#define M_EBADF    9
#define M_ENOMEM   12
#define M_EACCES   13
#define M_EEXIST   17
#define M_ENOTDIR  20
#define M_EINVAL   22
#define M_ERANGE   34

/* ------------------------------------------------------------------ */
/* Корень и известные каталоги                                         */
/* ------------------------------------------------------------------ */

static wchar_t g_root[MAX_PATH];       /* без завершающего '\' */
static char    g_user[256] = "user";
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static void make_dirs(const wchar_t *path)
{
    wchar_t buf[MAX_PATH * 2];
    wcsncpy(buf, path, MAX_PATH * 2 - 1);
    buf[MAX_PATH * 2 - 1] = 0;
    for (wchar_t *p = buf + 3; *p; p++) {
        if (*p == L'\\') { *p = 0; CreateDirectoryW(buf, NULL); *p = L'\\'; }
    }
    CreateDirectoryW(buf, NULL);
}

static BOOL CALLBACK init_paths(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    const char *env = getenv("MACLOAD_ROOT");
    if (env && *env) {
        wchar_t *w = u8_to_w(env);
        GetFullPathNameW(w, MAX_PATH, g_root, NULL);
        free(w);
    } else {
        GetModuleFileNameW(NULL, g_root, MAX_PATH);
        wchar_t *slash = wcsrchr(g_root, L'\\');
        if (slash) wcscpy(slash + 1, L"root");
    }
    size_t n = wcslen(g_root);
    while (n > 3 && (g_root[n - 1] == L'\\' || g_root[n - 1] == L'/')) g_root[--n] = 0;

    /* имя пользователя — только для /Users/<имя> внутри песочницы */
    wchar_t name[256];
    DWORD nn = 256;
    if (GetUserNameW(name, &nn)) {
        char *u = w_to_u8(name);
        snprintf(g_user, sizeof g_user, "%s", u);
        free(u);
    }
    return TRUE;
}

static void paths_init(void) { InitOnceExecuteOnce(&g_once, init_paths, NULL, NULL); }

/* ------------------------------------------------------------------ */
/* POSIX -> Windows                                                    */
/* ------------------------------------------------------------------ */

/* Лексическая нормализация абсолютного пути: результат начинается с '/' */
static char *normalize_abs(const char *path)
{
    size_t len = strlen(path);
    char *out = malloc(len + 2), *o = out;
    *o++ = '/';
    const char *p = path;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/' && *p != '\\') p++;
        size_t n = (size_t)(p - s);
        if (n == 1 && s[0] == '.') continue;
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (o > out + 1) { o--; while (o > out + 1 && o[-1] != '/') o--; }
            continue;
        }
        if (o > out + 1) *o++ = '/';
        memcpy(o, s, n);
        o += n;
        if (o > out + 1 && o[-1] == '/') o--;
    }
    if (o > out + 1 && o[-1] == '/') o--;
    *o = 0;
    return out;
}

/* "/tmp/x" совпадает с префиксом "/tmp"? Возвращает остаток ("" или "/x") */
static const char *after_prefix(const char *p, const char *prefix)
{
    size_t n = strlen(prefix);
    if (strncmp(p, prefix, n)) return NULL;
    if (p[n] == 0 || p[n] == '/') return p + n;
    return NULL;
}

static wchar_t *join_w(const wchar_t *base, const char *rest)
{
    wchar_t *wr = u8_to_w(rest);
    size_t bl = wcslen(base), rl = wcslen(wr);
    wchar_t *out = malloc((bl + rl + 2) * sizeof(wchar_t));
    wcscpy(out, base);
    for (size_t i = 0; i < rl; i++) out[bl + i] = wr[i] == L'/' ? L'\\' : wr[i];
    out[bl + rl] = 0;
    if (bl + rl == 2 && out[1] == L':') { out[2] = L'\\'; out[3] = 0; }   /* "C:" -> "C:\" */
    free(wr);
    return out;
}

static const wchar_t *under(const wchar_t *w, const wchar_t *base);
wchar_t *path_to_win(const char *path)
{
    if (!path) return NULL;
    paths_init();
    /* уже путь Windows: "C:..." или "\\server\..." — как есть */
    if ((((path[0] | 0x20) >= 'a' && (path[0] | 0x20) <= 'z') && path[1] == ':') ||
        (path[0] == '\\' && path[1] == '\\'))
        return u8_to_w(path);
    if (path[0] != '/') {                               /* относительный */
        /* Текущая папка в песочнице — считаем от неё как от пути macOS, тогда
         * ".." выше "/" не поднимется (иначе "cd .." из "/" выводил наружу) */
        wchar_t cwd[MAX_PATH * 4];
        if (path[0] && GetCurrentDirectoryW(MAX_PATH * 4, cwd) && under(cwd, g_root)) {
            char *pc = path_from_win(cwd);
            size_t n = strlen(pc) + strlen(path) + 2;
            char *abs = malloc(n);
            snprintf(abs, n, "%s/%s", pc, path);
            free(pc);
            wchar_t *w = path_to_win(abs);
            free(abs);
            return w;
        }
        return u8_to_w(path);
    }

    char *n = normalize_abs(path);
    const char *rest;
    wchar_t *w;
    if (!strcmp(n, "/dev/null")) w = _wcsdup(L"NUL");
    else if (!strcmp(n, "/dev/tty") || !strcmp(n, "/dev/stdout") || !strcmp(n, "/dev/stderr") ||
             !strcmp(n, "/dev/stdin")) w = _wcsdup(L"CON");
    else if ((rest = after_prefix(n, "/tmp")) || (rest = after_prefix(n, "/private/tmp")) ||
             (rest = after_prefix(n, "/var/tmp"))) {
        wchar_t base[MAX_PATH + 8];
        swprintf(base, MAX_PATH + 8, L"%ls\\tmp", g_root);
        w = join_w(base, rest);
    }
    else w = join_w(g_root, strcmp(n, "/") ? n : "");
    free(n);
    return w;
}

/* ------------------------------------------------------------------ */
/* Windows -> POSIX (для getcwd, realpath)                             */
/* ------------------------------------------------------------------ */

/* base — префикс пути w (без учёта регистра, по границе компонента)? */
static const wchar_t *under(const wchar_t *w, const wchar_t *base)
{
    size_t n = wcslen(base);
    if (_wcsnicmp(w, base, n)) return NULL;
    if (w[n] == 0 || w[n] == L'\\' || w[n] == L'/') return w + n;
    return NULL;
}

static char *posix_join(const char *prefix, const wchar_t *rest)
{
    char *r = w_to_u8(rest);
    size_t pl = strlen(prefix), rl = strlen(r);
    char *out = malloc(pl + rl + 2);
    strcpy(out, prefix);
    for (size_t i = 0; i < rl; i++) out[pl + i] = r[i] == '\\' ? '/' : r[i];
    out[pl + rl] = 0;
    if (!*out) strcpy(out, "/");
    size_t l = strlen(out);
    if (l > 1 && out[l - 1] == '/') out[l - 1] = 0;
    free(r);
    return out;
}

char *path_from_win(const wchar_t *win)
{
    paths_init();
    wchar_t full[MAX_PATH * 4];
    if (!GetFullPathNameW(win, MAX_PATH * 4, full, NULL)) return w_to_u8(win);
    const wchar_t *rest;
    wchar_t tmp[MAX_PATH + 8];
    swprintf(tmp, MAX_PATH + 8, L"%ls\\tmp", g_root);
    if ((rest = under(full, tmp))) return posix_join("/tmp", rest);
    if ((rest = under(full, g_root))) return posix_join("", rest);
    /* вне песочницы — честный путь Windows: C:/Users/..., //server/share/... */
    char *u = w_to_u8(full);
    for (char *c = u; *c; c++) if (*c == '\\') *c = '/';
    size_t l = strlen(u);
    if (l > 3 && u[l - 1] == '/') u[l - 1] = 0;
    return u;
}

/* ------------------------------------------------------------------ */
/* Каталоги: struct dirent Apple (64-битный inode, $INODE64)          */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t d_ino;
    uint64_t d_seekoff;
    uint16_t d_reclen;
    uint16_t d_namlen;
    uint8_t  d_type;
    char     d_name[1024];
} mac_dirent;
_Static_assert(__builtin_offsetof(mac_dirent, d_name) == 21, "раскладка struct dirent");

#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8

typedef struct {
    int      dd_fd;            /* первое поле, как __dd_fd у Apple (макрос dirfd) */
    HANDLE   find;
    int      pending;          /* в fd лежит ещё не отданная запись */
    long long pos;
    wchar_t *pattern;
    WIN32_FIND_DATAW fd;
    mac_dirent ent;
} mac_dir;

static int dir_open_find(mac_dir *d)
{
    d->find = FindFirstFileExW(d->pattern, FindExInfoBasic, &d->fd, FindExSearchNameMatch, NULL, 0);
    if (d->find == INVALID_HANDLE_VALUE) return -1;
    d->pending = 1;
    return 0;
}

SYSV static mac_dir *m_opendir(const char *path)
{
    mac_dir *d = calloc(1, sizeof *d);
    if (!d) { SET_ERRNO(M_ENOMEM); return NULL; }
    d->dd_fd = -1;
    wchar_t *w = path_to_win(path && *path ? path : ".");
    DWORD attr = GetFileAttributesW(w);
    if (attr == INVALID_FILE_ATTRIBUTES) { libsys_set_errno_from_win32(GetLastError()); free(w); free(d); return NULL; }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) { SET_ERRNO(M_ENOTDIR); free(w); free(d); return NULL; }
    size_t n = wcslen(w);
    d->pattern = malloc((n + 3) * sizeof(wchar_t));
    wcscpy(d->pattern, w);
    if (n && w[n - 1] != L'\\' && w[n - 1] != L'/') wcscat(d->pattern, L"\\");
    wcscat(d->pattern, L"*");
    free(w);
    if (dir_open_find(d) < 0) { libsys_set_errno_from_win32(GetLastError()); free(d->pattern); free(d); return NULL; }
    /* fd каталога для dirfd(): по нему fts из coreutils делает openat/fstatat */
    wchar_t *wd = path_to_win(path && *path ? path : ".");
    int saved = *libsys_errno_ptr();
    d->dd_fd = dirfd_open_w(wd);
    *libsys_errno_ptr() = saved;
    free(wd);
    return d;
}

static uint64_t name_ino(const char *s)
{
    uint64_t h = 1469598103934665603ULL;          /* FNV-1a: d_ino != 0, иначе записи пропускают */
    while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
    return h | 1;
}

static void fill_ent(mac_dir *d, const char *name, int type)
{
    mac_dirent *e = &d->ent;
    size_t n = strlen(name);
    if (n > 1023) n = 1023;
    memcpy(e->d_name, name, n);
    e->d_name[n] = 0;
    e->d_namlen = (uint16_t)n;
    e->d_type = (uint8_t)type;
    e->d_ino = name_ino(e->d_name);
    e->d_seekoff = (uint64_t)++d->pos;
    e->d_reclen = (uint16_t)((__builtin_offsetof(mac_dirent, d_name) + n + 1 + 7) & ~7);
}

SYSV static mac_dirent *m_readdir(mac_dir *d)
{
    if (!d) { SET_ERRNO(M_EBADF); return NULL; }
    if (d->find == INVALID_HANDLE_VALUE) return NULL;
    if (!d->pending) {
        if (!FindNextFileW(d->find, &d->fd)) return NULL;   /* конец каталога: errno не трогаем */
    }
    d->pending = 0;
    char *u = w_to_u8(d->fd.cFileName);
    fill_ent(d, u, (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? DT_DIR : DT_REG);
    free(u);
    return &d->ent;
}

SYSV static int m_readdir_r(mac_dir *d, mac_dirent *entry, mac_dirent **result)
{
    mac_dirent *e = m_readdir(d);
    if (e) { memcpy(entry, e, sizeof *e); *result = entry; }
    else *result = NULL;
    return 0;
}

SYSV static int m_closedir(mac_dir *d)
{
    if (!d) { SET_ERRNO(M_EBADF); return -1; }
    if (d->find && d->find != INVALID_HANDLE_VALUE) FindClose(d->find);
    if (d->dd_fd >= 0) { dirfd_forget(d->dd_fd); _close(d->dd_fd); }
    free(d->pattern);
    free(d);
    return 0;
}

/* fdopendir: DIR забирает себе уже открытый fd каталога */
void posixfs_dir_adopt_fd(void *dv, int fd)
{
    mac_dir *d = dv;
    if (d->dd_fd >= 0 && d->dd_fd != fd) { dirfd_forget(d->dd_fd); _close(d->dd_fd); }
    d->dd_fd = fd;
}

SYSV static void m_rewinddir(mac_dir *d)
{
    if (!d) return;
    d->pos = 0;
    if (d->find != INVALID_HANDLE_VALUE) FindClose(d->find);
    if (dir_open_find(d) < 0) d->find = INVALID_HANDLE_VALUE;
}

SYSV static long long m_telldir(mac_dir *d) { return d ? d->pos : -1; }

SYSV static void m_seekdir(mac_dir *d, long long loc)
{
    if (!d) return;
    m_rewinddir(d);
    while (d->pos < loc && m_readdir(d)) {}
}

SYSV static int m_dirfd(mac_dir *d) { return d ? d->dd_fd : -1; }

typedef int (SYSV *mac_select_fn)(const mac_dirent *);
typedef int (SYSV *mac_dcmp_fn)(const mac_dirent **, const mac_dirent **);
#define cur_dcmp (*(mac_dcmp_fn *)&ts_get()->dcmp)
static int dcmp_tramp(const void *a, const void *b) { return sysv_call2(ts_get()->dcmp, a, b); }

SYSV static int m_scandir(const char *path, mac_dirent ***list, mac_select_fn sel, mac_dcmp_fn cmp)
{
    mac_dir *d = m_opendir(path);
    if (!d) return -1;
    int n = 0, cap = 32;
    mac_dirent **v = malloc(cap * sizeof *v);
    mac_dirent *e;
    while ((e = m_readdir(d))) {
        if (sel && !sel(e)) continue;
        if (n == cap) v = realloc(v, (cap *= 2) * sizeof *v);
        v[n] = malloc(sizeof *e);
        memcpy(v[n++], e, sizeof *e);
    }
    m_closedir(d);
    if (cmp && n > 1) {
        mac_dcmp_fn saved = cur_dcmp;
        cur_dcmp = cmp;
        qsort(v, n, sizeof *v, dcmp_tramp);
        cur_dcmp = saved;
    }
    *list = v;
    return n;
}

SYSV static int m_alphasort(const mac_dirent **a, const mac_dirent **b) { return strcmp((*a)->d_name, (*b)->d_name); }

/* ------------------------------------------------------------------ */
/* Каталоги и права                                                    */
/* ------------------------------------------------------------------ */

SYSV static int m_mkdir(const char *path, unsigned mode)
{
    (void)mode;
    wchar_t *w = path_to_win(path);
    if (!fs_may_modify(w, 0)) { free(w); return -1; }
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD e = GetLastError();
    free(w);
    if (ok) return 0;
    libsys_set_errno_from_win32(e);
    return -1;
}

SYSV static int m_rmdir(const char *path)
{
    wchar_t *w = path_to_win(path);
    if (!fs_may_modify(w, 0)) { free(w); return -1; }
    BOOL ok = RemoveDirectoryW(w);
    DWORD e = GetLastError();
    free(w);
    if (ok) return 0;
    libsys_set_errno_from_win32(e);
    return -1;
}

SYSV static int m_chdir(const char *path)
{
    wchar_t *w = path_to_win(path);
    DWORD attr = GetFileAttributesW(w);
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) { free(w); SET_ERRNO(M_ENOTDIR); return -1; }
    BOOL ok = SetCurrentDirectoryW(w);
    DWORD e = GetLastError();
    free(w);
    if (ok) return 0;
    libsys_set_errno_from_win32(e);
    return -1;
}

SYSV static char *m_getcwd(char *buf, size_t size)
{
    wchar_t w[MAX_PATH * 4];
    if (!GetCurrentDirectoryW(MAX_PATH * 4, w)) { libsys_set_errno_from_win32(GetLastError()); return NULL; }
    char *p = path_from_win(w);
    size_t n = strlen(p) + 1;
    if (!buf) {
        if (size && size < n) { free(p); SET_ERRNO(M_ERANGE); return NULL; }
        return p;                                   /* size == 0: выделяем сами */
    }
    if (size < n) { free(p); SET_ERRNO(size ? M_ERANGE : M_EINVAL); return NULL; }
    memcpy(buf, p, n);
    free(p);
    return buf;
}

SYSV static char *m_realpath(const char *path, char *resolved)
{
    if (!path) { SET_ERRNO(M_EINVAL); return NULL; }
    if (!*path) { SET_ERRNO(M_ENOENT); return NULL; }
    char *p;
    wchar_t *w = path_to_win(path);
    if (path[0] == '/') {
        /* абсолютный POSIX-путь после нормализации уже канонический */
        p = normalize_abs(path);
        if (strcmp(p, "/") && GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES) {
            libsys_set_errno_from_win32(GetLastError());
            free(w); free(p);
            return NULL;
        }
    } else {
        if (GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES) {
            libsys_set_errno_from_win32(GetLastError());
            free(w);
            return NULL;
        }
        p = path_from_win(w);
    }
    free(w);
    if (strlen(p) >= 1024) { free(p); SET_ERRNO(63); return NULL; }   /* ENAMETOOLONG */
    if (!resolved) return p;
    strcpy(resolved, p);
    free(p);
    return resolved;
}

static unsigned g_umask = 022;
SYSV static unsigned m_umask(unsigned m) { unsigned old = g_umask; g_umask = m & 0777; return old; }

SYSV static int m_chmod(const char *path, unsigned mode)
{
    /* из прав POSIX в Windows переносится только «только для чтения» */
    wchar_t *w = path_to_win(path);
    DWORD attr = GetFileAttributesW(w);
    if (attr == INVALID_FILE_ATTRIBUTES) { libsys_set_errno_from_win32(GetLastError()); free(w); return -1; }
    if (!fs_may_modify(w, FSM_FOLLOW)) { free(w); return -1; }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        attr = (mode & 0222) ? (attr & ~FILE_ATTRIBUTE_READONLY) : (attr | FILE_ATTRIBUTE_READONLY);
        if (!SetFileAttributesW(w, attr ? attr : FILE_ATTRIBUTE_NORMAL)) {
            libsys_set_errno_from_win32(GetLastError()); free(w); return -1;
        }
    }
    free(w);
    return 0;
}

SYSV static long long m_readlink(const char *path, char *buf, size_t size)
{
    /* символических ссылок пока нет: существующий путь — «не ссылка» (EINVAL) */
    (void)buf; (void)size;
    wchar_t *w = path_to_win(path);
    DWORD attr = GetFileAttributesW(w);
    free(w);
    if (attr == INVALID_FILE_ATTRIBUTES) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    SET_ERRNO(M_EINVAL);
    return -1;
}

/* ------------------------------------------------------------------ */
/* Пользователь                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    char *pw_name, *pw_passwd;
    uint32_t pw_uid, pw_gid;
    long long pw_change;
    char *pw_class, *pw_gecos, *pw_dir, *pw_shell;
    long long pw_expire;
} mac_passwd;
_Static_assert(sizeof(mac_passwd) == 72, "struct passwd у Apple — 72 байта");

static mac_passwd g_pw, g_root_pw;
static char g_home[1200];

static void fill_users(void)
{
    paths_init();
    snprintf(g_home, sizeof g_home, "/Users/%s", g_user);
    static char star[] = "*", empty[] = "", shell[] = "/bin/sh", rootname[] = "root", rootdir[] = "/var/root";
    g_pw = (mac_passwd){ g_user, star, 501, 20, 0, empty, g_user, g_home, shell, 0 };
    g_root_pw = (mac_passwd){ rootname, star, 0, 0, 0, empty, rootname, rootdir, shell, 0 };
}

/* Обычно программы работают как uid 501. Команда, запущенная через sudo
 * (MACLOAD_UID=0 в окружении), видит себя root — и её потомки тоже. */
static int is_root(void)
{
    static int v = -1;
    if (v < 0) {
        wchar_t b[8];
        DWORD n = GetEnvironmentVariableW(L"MACLOAD_UID", b, 8);
        v = n == 1 && b[0] == L'0';
    }
    return v;
}
SYSV static unsigned m_getuid(void) { return is_root() ? 0 : 501; }
SYSV static unsigned m_getgid(void) { return is_root() ? 0 : 20; }
SYSV static mac_passwd *m_getpwuid(unsigned uid)
{
    fill_users();
    if (uid == 501) return &g_pw;
    if (uid == 0) return &g_root_pw;
    return NULL;
}
SYSV static mac_passwd *m_getpwnam(const char *name)
{
    fill_users();
    if (name && !strcmp(name, g_user)) return &g_pw;
    if (name && !strcmp(name, "root")) return &g_root_pw;
    return NULL;
}
SYSV static char *m_getlogin(void) { paths_init(); return g_user; }

/* ------------------------------------------------------------------ */

void posixfs_init(void)
{
    paths_init();
    wchar_t tmp[MAX_PATH + 8], home[MAX_PATH + 300];
    swprintf(tmp, MAX_PATH + 8, L"%ls\\tmp", g_root);
    make_dirs(tmp);
    fill_users();
    wchar_t *wh = path_to_win(g_home);           /* /Users/<имя> — внутри песочницы */
    swprintf(home, MAX_PATH + 300, L"%ls", wh);
    free(wh);
    make_dirs(home);
    /* окружение, которого ждут программы macOS (если пользователь не задал своё).
     * HOME/TMPDIR в стиле Windows (C:\Users\...: их ставят, например, Git for Windows)
     * программам macOS не годятся — заменяем путями песочницы. */
    const char *h = libsys_getenv("HOME"), *t = libsys_getenv("TMPDIR");
    if (!h || h[0] != '/') libsys_setenv("HOME", g_home);
    if (!t || t[0] != '/') libsys_setenv("TMPDIR", "/tmp/");
    libsys_setenv_default("USER", g_user);
    libsys_setenv_default("LOGNAME", g_user);
    libsys_setenv_default("SHELL", "/bin/bash");
    /* Программы из --brew: на Mac их находят через символические ссылки и настройки
     * Homebrew, у нас — подсказываем переменными окружения */
    static const char *const hints[][2] = {
        { "/usr/local/etc/ca-certificates/cert.pem", "SSL_CERT_FILE" },
        { "/usr/local/etc/ca-certificates/cert.pem", "CURL_CA_BUNDLE" },
        { "/usr/local/etc/ca-certificates/cert.pem", "GIT_SSL_CAINFO" },
        { "/usr/local/opt/git/libexec/git-core", "GIT_EXEC_PATH" },
        { "/usr/local/opt/git/share/git-core/templates", "GIT_TEMPLATE_DIR" },
    };
    for (size_t i = 0; i < sizeof hints / sizeof hints[0]; i++) {
        wchar_t *w = path_to_win(hints[i][0]);
        if (GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) libsys_setenv_default(hints[i][1], hints[i][0]);
        free(w);
    }
    /* Консоль Windows 10+ понимает последовательности xterm (tty.c включает VT) */
    DWORD cm;
    if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &cm)) libsys_setenv_default("TERM", "xterm-256color");
}

/* Запуск снаружи песочницы (например, из папки macload): программа начинает
 * в домашней папке песочницы, как Терминал на Mac. Иначе текущая папка была бы
 * путём Windows (C:/...), который программы macOS не считают абсолютным.
 * Возвращает 1, если текущая папка сменилась. */
int posixfs_enter_sandbox(void)
{
    paths_init();
    wchar_t cwd[MAX_PATH * 4];
    if (!GetCurrentDirectoryW(MAX_PATH * 4, cwd) || under(cwd, g_root)) return 0;
    const char *home = libsys_getenv("HOME");
    wchar_t *w = path_to_win(home && home[0] == '/' ? home : g_home);
    int ok = SetCurrentDirectoryW(w) != 0;
    free(w);
    return ok;
}

/* getpwuid_r/getpwnam_r: копия записи в буфер программы */
static int pw_copy(const mac_passwd *src, mac_passwd *dst, char *buf, size_t len, mac_passwd **res)
{
    *res = NULL;
    if (!src) return 0;
    const char *f[6] = { src->pw_name, src->pw_passwd, src->pw_class, src->pw_gecos, src->pw_dir, src->pw_shell };
    char *out[6];
    size_t used = 0;
    for (int i = 0; i < 6; i++) {
        size_t n = strlen(f[i] ? f[i] : "") + 1;
        if (used + n > len) return M_ERANGE;
        out[i] = buf + used;
        memcpy(out[i], f[i] ? f[i] : "", n);
        used += n;
    }
    *dst = *src;
    dst->pw_name = out[0]; dst->pw_passwd = out[1]; dst->pw_class = out[2];
    dst->pw_gecos = out[3]; dst->pw_dir = out[4]; dst->pw_shell = out[5];
    *res = dst;
    return 0;
}
SYSV static int m_getpwuid_r(unsigned uid, mac_passwd *pw, char *buf, size_t len, mac_passwd **res)
{
    return pw_copy(m_getpwuid(uid), pw, buf, len, res);
}
SYSV static int m_getpwnam_r(const char *name, mac_passwd *pw, char *buf, size_t len, mac_passwd **res)
{
    return pw_copy(m_getpwnam(name), pw, buf, len, res);
}

/* Перебор пользователей: только текущий */
static int g_pwent_pos;
SYSV static mac_passwd *m_getpwent(void) { return g_pwent_pos++ == 0 ? m_getpwuid(501) : NULL; }
SYSV static void m_setpwent(void) { g_pwent_pos = 0; }
SYSV static void m_endpwent(void) { g_pwent_pos = 0; }

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry posixfs_shims[] = {
    F(_opendir$INODE64, m_opendir), F(_opendir, m_opendir),
    F(_readdir$INODE64, m_readdir), F(_readdir_r$INODE64, m_readdir_r),
    F(_closedir, m_closedir), F(_rewinddir$INODE64, m_rewinddir),
    F(_telldir$INODE64, m_telldir), F(_seekdir$INODE64, m_seekdir), F(_dirfd, m_dirfd),
    F(_scandir$INODE64, m_scandir), F(_alphasort$INODE64, m_alphasort),
    F(_mkdir, m_mkdir), F(_rmdir, m_rmdir), F(_chdir, m_chdir), F(_getcwd, m_getcwd),
    F(_realpath, m_realpath), F(_umask, m_umask), F(_chmod, m_chmod), F(_readlink, m_readlink),
    F(_getuid, m_getuid), F(_geteuid, m_getuid), F(_getgid, m_getgid), F(_getegid, m_getgid),
    F(_getpwuid, m_getpwuid), F(_getpwnam, m_getpwnam), F(_getlogin, m_getlogin),
    F(_getpwuid_r, m_getpwuid_r), F(_getpwnam_r, m_getpwnam_r),
    F(_getpwent, m_getpwent), F(_setpwent, m_setpwent), F(_endpwent, m_endpwent),
    { NULL, NULL }
};

/* ------------------------------------------------------------------ */
/* Защита: менять можно только песочницу, и не её системные папки     */
/* ------------------------------------------------------------------ */

/* Настоящий путь (после ссылок и junction) существующего файла или папки */
static int final_path(const wchar_t *p, wchar_t *out, DWORD n)
{
    HANDLE h = CreateFileW(p, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD r = GetFinalPathNameByHandleW(h, out, n, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    return r > 0 && r < n;
}

/* Убрать последний компонент пути; 0 — дальше некуда */
static int strip_last(wchar_t *p)
{
    size_t n = wcslen(p);
    while (n > 0 && (p[n - 1] == L'\\' || p[n - 1] == L'/')) p[--n] = 0;
    while (n > 0 && p[n - 1] != L'\\' && p[n - 1] != L'/') n--;
    if (n == 0) return 0;
    while (n > 1 && (p[n - 1] == L'\\' || p[n - 1] == L'/') && p[n - 2] != L':') n--;
    p[n] = 0;
    return 1;
}

static int pfx_ci(const char *p, const char *dir)    /* p == dir или внутри dir */
{
    size_t n = strlen(dir);
    return !_strnicmp(p, dir, n) && (p[n] == 0 || p[n] == '/');
}

/* Системные папки песочницы — только для чтения, как на Mac */
static int posix_protected(const char *p)
{
    if (pfx_ci(p, "/bin") || pfx_ci(p, "/sbin") || pfx_ci(p, "/System")) return 1;
    if (pfx_ci(p, "/usr") && _strnicmp(p, "/usr/local/", 11)) return 1;   /* /usr, кроме содержимого /usr/local */
    return 0;
}

static wchar_t g_root_final[MAX_PATH * 4];

/* Можно ли программе изменить (создать, удалить, переписать, переименовать)
 * этот путь. Нет — errno выставлен, возвращаем 0.
 * FSM_FOLLOW: проверять сам объект (запись в файл идёт сквозь ссылку);
 * без него — папку, в которой он лежит (удаление ссылки трогает только её). */
int fs_may_modify(const wchar_t *w, int how)
{
    paths_init();
    if (!w) return 1;
    if (!_wcsicmp(w, L"NUL") || !_wcsicmp(w, L"CON")) return 1;     /* /dev/null, /dev/tty */
    wchar_t full[MAX_PATH * 4], cur[MAX_PATH * 4], fin[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(w, MAX_PATH * 4, full, NULL);
    const wchar_t *rest = (n && n < MAX_PATH * 4 && g_root[0]) ? under(full, g_root) : NULL;
    int inside = rest && rest[0] && !(rest[0] == L'\\' && rest[1] == 0);   /* сам корень — тоже нельзя */
    if (inside) {
        char *px = path_from_win(full);
        int prot = px[0] == '/' && posix_protected(px);
        free(px);
        if (prot) { SET_ERRNO(M_EACCES); return 0; }
        /* настоящее место: ссылка или junction внутри песочницы может вести наружу */
        if (!g_root_final[0] && !final_path(g_root, g_root_final, MAX_PATH * 4)) inside = 0;
        wcscpy(cur, full);
        int ok = (how & FSM_FOLLOW) ? 1 : strip_last(cur);
        while (inside && ok && !final_path(cur, fin, MAX_PATH * 4)) ok = strip_last(cur);
        if (inside && (!ok || !under(fin, g_root_final))) inside = 0;
    }
    if (inside) return 1;
    SET_ERRNO(1);                                               /* EPERM */
    static int warned;
    if (!(how & FSM_QUIET) && !warned) {
        warned = 1;
        char *u = w_to_u8(n ? full : w);
        fprintf(stderr, "macload: вне песочницы файлы можно только читать; изменение запрещено: %s\n", u);
        free(u);
    }
    return 0;
}

/* Корень песочницы не должен накрывать сам диск или папки Windows */
int posixfs_root_safe(void)
{
    paths_init();
    if (!g_root[0]) return 0;
    size_t n = wcslen(g_root);
    if (n <= 3 || (g_root[0] == L'\\' && g_root[1] == L'\\' && wcschr(g_root + 2, L'\\') == wcsrchr(g_root, L'\\')))
        return 0;                                               /* C:\ или \\server\share */
    static const wchar_t *vars[] = { L"SystemRoot", L"windir", L"ProgramFiles", L"ProgramFiles(x86)",
                                     L"ProgramW6432", L"ProgramData", L"USERPROFILE", L"PUBLIC", NULL };
    for (int i = 0; vars[i]; i++) {
        wchar_t v[MAX_PATH * 2], full[MAX_PATH * 2];
        DWORD k = GetEnvironmentVariableW(vars[i], v, MAX_PATH * 2);
        if (!k || k >= MAX_PATH * 2 || !GetFullPathNameW(v, MAX_PATH * 2, full, NULL)) continue;
        if (under(full, g_root)) return 0;                      /* корень — эта папка или выше неё */
        if (i < 2 && under(g_root, full)) return 0;             /* внутри папки Windows */
    }
    wchar_t users[MAX_PATH * 2];
    if (GetEnvironmentVariableW(L"SystemDrive", users, 8)) {
        wcscat(users, L"\\Users");
        if (under(users, g_root)) return 0;
    }
    return 1;
}

/* Корень песочницы — потомкам (exec, posix_spawn) */
const wchar_t *posixfs_root(void)
{
    InitOnceExecuteOnce(&g_once, init_paths, NULL, NULL);
    return g_root[0] ? g_root : NULL;
}
