/*
 * atfuncs.c — дескрипторы каталогов и функции «*at» (openat, fstatat, unlinkat…),
 * а также мелочи для coreutils.
 *
 * open() каталога даёт fd с описателем Windows (FILE_FLAG_BACKUP_SEMANTICS);
 * рядом запоминаем полный путь. По нему *at-функции собирают путь
 * «каталог\имя» и зовут обычные open/stat/unlink/... из libsystem.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int  *libsys_errno_ptr(void);
void  libsys_set_errno_from_win32(DWORD e);
int   libsys_open(const char *path, int flags, int mode);

#define MAXFD 2048
#define AT_FDCWD (-2)
#define AT_EACCESS 0x10
#define AT_SYMLINK_NOFOLLOW 0x20
#define AT_REMOVEDIR 0x80
#define M_ENOTSUP 45

static wchar_t *g_dirpath[MAXFD];     /* fd каталога -> полный путь Windows */

/* Вызвать функцию нашей libSystem по имени (она SysV) */
static intptr_t call(const char *name, const void *a, const void *b, const void *c)
{
    void *f = shim_lookup(name);
    return f ? sysv_call3(f, a, b, c) : -1;
}

int dirfd_open_w(const wchar_t *w)
{
    HANDLE h = CreateFileW(w, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY);
    if (fd < 0 || fd >= MAXFD) { if (fd >= 0) _close(fd); else CloseHandle(h); SET_ERRNO(24); return -1; }
    wchar_t full[MAX_PATH * 4];
    if (!GetFullPathNameW(w, MAX_PATH * 4, full, NULL)) wcsncpy(full, w, MAX_PATH * 4 - 1), full[MAX_PATH * 4 - 1] = 0;
    free(g_dirpath[fd]);
    g_dirpath[fd] = _wcsdup(full);
    fd_set_cloexec(fd, 0);
    return fd;
}

int  dirfd_is(int fd) { return fd >= 0 && fd < MAXFD && g_dirpath[fd]; }
void dirfd_forget(int fd) { if (fd >= 0 && fd < MAXFD) { free(g_dirpath[fd]); g_dirpath[fd] = NULL; } }
void dirfd_dup(int from, int to)
{
    if (to < 0 || to >= MAXFD) return;
    dirfd_forget(to);
    if (dirfd_is(from)) g_dirpath[to] = _wcsdup(g_dirpath[from]);
}
const wchar_t *dirfd_path(int fd) { return dirfd_is(fd) ? g_dirpath[fd] : NULL; }

/* Путь для *at: абсолютный и AT_FDCWD — как есть, иначе «каталог\имя» */
static char *resolve_at(int dirfd, const char *path)
{
    if (!path) { SET_ERRNO(14); return NULL; }
    if (path[0] == '/' || (path[0] && path[1] == ':') || dirfd == AT_FDCWD) return strdup(path);
    if (!dirfd_is(dirfd)) { SET_ERRNO(_get_osfhandle(dirfd) == -1 ? 9 : 20); return NULL; }
    /* папка в песочнице даёт путь macOS ("/Users/x"): ".." выше "/" не уйдёт */
    char *base = path_from_win(g_dirpath[dirfd]);
    char *r = malloc(strlen(base) + strlen(path) + 2);
    sprintf(r, "%s/%s", base, path);
    free(base);
    return r;
}

#define AT_CALL1(expr) do { char *p_ = resolve_at(dirfd, path); if (!p_) return -1; int r_ = (int)(expr); free(p_); return r_; } while (0)

SYSV static int m_openat(int dirfd, const char *path, int flags, int mode)
{ AT_CALL1(libsys_open(p_, flags, mode)); }
SYSV static int m_fstatat(int dirfd, const char *path, void *st, int flag)
{ AT_CALL1(call((flag & AT_SYMLINK_NOFOLLOW) ? "_lstat$INODE64" : "_stat$INODE64", p_, st, NULL)); }
SYSV static int m_unlinkat(int dirfd, const char *path, int flag)
{ AT_CALL1(call((flag & AT_REMOVEDIR) ? "_rmdir" : "_unlink", p_, NULL, NULL)); }
SYSV static int m_mkdirat(int dirfd, const char *path, int mode)
{ AT_CALL1(call("_mkdir", p_, (void *)(intptr_t)mode, NULL)); }
SYSV static long long m_readlinkat(int dirfd, const char *path, char *buf, size_t n)
{ AT_CALL1(call("_readlink", p_, buf, (void *)n)); }
SYSV static int m_fchmodat(int dirfd, const char *path, int mode, int flag)
{ AT_CALL1(call("_chmod", p_, (void *)(intptr_t)mode, NULL)); }
SYSV static int m_faccessat(int dirfd, const char *path, int mode, int flag)
{ AT_CALL1(call("_access", p_, (void *)(intptr_t)mode, NULL)); }
SYSV static int m_fchownat(int dirfd, const char *path, int uid, int gid, int flag)
{
    char st[160];
    AT_CALL1(call((flag & AT_SYMLINK_NOFOLLOW) ? "_lstat$INODE64" : "_stat$INODE64", p_, st, NULL));
}
SYSV static int m_symlinkat(const char *target, int dirfd, const char *path) { SET_ERRNO(1); return -1; }

static int two_paths(int fd1, const char *p1, int fd2, const char *p2, const char *fn)
{
    char *a = resolve_at(fd1, p1);
    if (!a) return -1;
    char *b = resolve_at(fd2, p2);
    if (!b) { free(a); return -1; }
    int r = (int)call(fn, a, b, NULL);
    free(a); free(b);
    return r;
}
SYSV static int m_renameat(int fd1, const char *p1, int fd2, const char *p2) { return two_paths(fd1, p1, fd2, p2, "_rename"); }
SYSV static int m_linkat(int fd1, const char *p1, int fd2, const char *p2, int flag) { return two_paths(fd1, p1, fd2, p2, "_link"); }
SYSV static int m_renameatx_np(int fd1, const char *p1, int fd2, const char *p2, unsigned flags)
{
    if (flags & 2) { SET_ERRNO(M_ENOTSUP); return -1; }      /* RENAME_SWAP */
    if (flags & 4) {                                          /* RENAME_EXCL */
        char *b = resolve_at(fd2, p2);
        if (!b) return -1;
        wchar_t *w = path_to_win(b);
        DWORD at = GetFileAttributesW(w);
        free(w); free(b);
        if (at != INVALID_FILE_ATTRIBUTES) { SET_ERRNO(17); return -1; }
    }
    return m_renameat(fd1, p1, fd2, p2);
}
SYSV static int m_renamex_np(const char *a, const char *b, unsigned flags) { return m_renameatx_np(AT_FDCWD, a, AT_FDCWD, b, flags); }

/* Времена файла: timespec[2] (доступ, изменение), UTIME_NOW = -1, UTIME_OMIT = -2 */
typedef struct { int64_t sec, nsec; } mac_ts;
static int ts_to_ft(const mac_ts *t, FILETIME *ft)
{
    if (t->nsec == -2) return 0;                    /* UTIME_OMIT */
    if (t->nsec == -1) { GetSystemTimeAsFileTime(ft); return 1; }
    ULONGLONG v = (ULONGLONG)(t->sec * 10000000LL + t->nsec / 100 + 116444736000000000LL);
    ft->dwLowDateTime = (DWORD)v; ft->dwHighDateTime = (DWORD)(v >> 32);
    return 1;
}
static int set_handle_times(HANDLE h, const mac_ts *ts)
{
    FILETIME a, m, now;
    int ha, hm;
    if (!ts) { GetSystemTimeAsFileTime(&now); a = m = now; ha = hm = 1; }
    else { ha = ts_to_ft(&ts[0], &a); hm = ts_to_ft(&ts[1], &m); }
    if (!SetFileTime(h, NULL, ha ? &a : NULL, hm ? &m : NULL)) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    return 0;
}
SYSV static int m_utimensat(int dirfd, const char *path, const mac_ts *ts, int flag)
{
    char *p = resolve_at(dirfd, path);
    if (!p) return -1;
    wchar_t *w = path_to_win(p);
    free(p);
    if (!fs_may_modify(w, FSM_FOLLOW)) { free(w); return -1; }
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    int r = set_handle_times(h, ts);
    CloseHandle(h);
    return r;
}
SYSV static int m_futimens(int fd, const mac_ts *ts)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) { SET_ERRNO(9); return -1; }
    HANDLE w = ReOpenFile(h, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          dirfd_is(fd) ? FILE_FLAG_BACKUP_SEMANTICS : 0);
    if (w == INVALID_HANDLE_VALUE) return set_handle_times(h, ts);
    int r = set_handle_times(w, ts);
    CloseHandle(w);
    return r;
}
typedef struct { int64_t sec; int32_t usec; int32_t pad; } mac_tv;
SYSV static int m_futimes(int fd, const mac_tv *tv)
{
    if (!tv) return m_futimens(fd, NULL);
    mac_ts ts[2] = { { tv[0].sec, (int64_t)tv[0].usec * 1000 }, { tv[1].sec, (int64_t)tv[1].usec * 1000 } };
    return m_futimens(fd, ts);
}

/* fdopendir: DIR над уже открытым каталогом; fd переходит к DIR */
void posixfs_dir_adopt_fd(void *d, int fd);
SYSV static void *m_fdopendir(int fd)
{
    if (!dirfd_is(fd)) { SET_ERRNO(_get_osfhandle(fd) == -1 ? 9 : 20); return NULL; }
    char *p = w_to_u8(g_dirpath[fd]);
    void *d = (void *)call("_opendir$INODE64", p, NULL, NULL);
    free(p);
    if (d) posixfs_dir_adopt_fd(d, fd);
    return d;
}
SYSV static int m_fchdir(int fd)
{
    if (!dirfd_is(fd)) { SET_ERRNO(_get_osfhandle(fd) == -1 ? 9 : 20); return -1; }
    if (!SetCurrentDirectoryW(g_dirpath[fd])) { libsys_set_errno_from_win32(GetLastError()); return -1; }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Мелочи для coreutils                                                */
/* ------------------------------------------------------------------ */

SYSV static int m_unsupported(void) { SET_ERRNO(M_ENOTSUP); return -1; }
SYSV static void *m_null_unsupported(void) { SET_ERRNO(M_ENOTSUP); return NULL; }
SYSV static int m_eperm(void) { SET_ERRNO(1); return -1; }
SYSV static int m_zero(void) { return 0; }
SYSV static void m_nothing(void) { }
SYSV static int m_acl_get_entry(void *acl, int id, void **e) { SET_ERRNO(22); return -1; }

SYSV static int m_fdatasync(int fd) { _commit(fd); return 0; }
SYSV static long long m_fpathconf(int fd, int name) { return call("_pathconf", "/", (void *)(intptr_t)name, NULL); }

static char g_progname[256];
SYSV static const char *m_getprogname(void)
{
    if (!g_progname[0]) {
        char ***argvp = (char ***)call("__NSGetArgv", NULL, NULL, NULL);
        const char *a0 = argvp && *argvp && (*argvp)[0] ? (*argvp)[0] : "program";
        const char *s = strrchr(a0, '/'), *b = strrchr(a0, '\\');
        if (b > s) s = b;
        snprintf(g_progname, sizeof g_progname, "%s", s ? s + 1 : a0);
    }
    return g_progname;
}
const char *libsys_progname(void) { return m_getprogname(); }
SYSV static void m_setprogname(const char *n)
{
    const char *s = strrchr(n, '/');
    snprintf(g_progname, sizeof g_progname, "%s", s ? s + 1 : n);
}

SYSV static int m_putc_unlocked(int c, void *f) { int r = fputc(c, mf_u(f)); mf_sync(f); return r; }
SYSV static int m_getc_unlocked(void *f) { int r = fgetc(mf_u(f)); mf_sync(f); return r; }
SYSV static int m_putchar_unlocked(int c) { return fputc(c, stdout); }
SYSV static int m_getchar_unlocked(void) { return fgetc(stdin); }

SYSV static int m_posix_memalign(void **out, size_t align, size_t n)
{
    if (align < sizeof(void *) || (align & (align - 1))) return 22;
    void *p = ml_memalign(align, n ? n : 1);
    if (!p) return 12;
    *out = p;
    return 0;
}
SYSV static void *m_aligned_alloc(size_t align, size_t n) { return ml_memalign(align, n ? n : 1); }
SYSV static void *m_valloc(size_t n) { return ml_memalign(4096, n ? n : 1); }

SYSV static int m_clock_getres(int clk, mac_ts *ts) { if (ts) { ts->sec = 0; ts->nsec = 100; } return 0; }

/* strmode: «drwxr-xr-x » */
SYSV static void m_strmode(int mode, char *p)
{
    switch (mode & 0170000) {
    case 0040000: *p++ = 'd'; break;
    case 0020000: *p++ = 'c'; break;
    case 0060000: *p++ = 'b'; break;
    case 0120000: *p++ = 'l'; break;
    case 0140000: *p++ = 's'; break;
    case 0010000: *p++ = 'p'; break;
    default: *p++ = '-';
    }
    static const char rwx[] = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) *p++ = (mode & (0400 >> i)) ? rwx[i] : '-';
    if (mode & 04000) p[-7] = (mode & 0100) ? 's' : 'S';
    if (mode & 02000) p[-4] = (mode & 010) ? 's' : 'S';
    if (mode & 01000) p[-1] = (mode & 01) ? 't' : 'T';
    *p++ = ' ';
    *p = 0;
}

/* getmntinfo: одна файловая система — корень песочницы */
static uint8_t g_mnt[2168];
SYSV static int m_getmntinfo(void **out, int flags)
{
    if (call("_statfs$INODE64", "/", g_mnt, NULL) != 0) return 0;
    *out = g_mnt;
    return 1;
}

SYSV static int m_getgrouplist(const char *name, int base, int *groups, int *n)
{
    int want = base == 20 ? 1 : 2;
    if (*n < want) { *n = want; return -1; }
    groups[0] = base;
    if (want == 2) groups[1] = 20;
    *n = want;
    return 0;
}
SYSV static long m_gethostid(void) { return 0x7f0101; }
SYSV static float m_strtof(const char *s, char **e) { return strtof(s, e); }
SYSV static double m_strtod_l(const char *s, char **e, void *l) { return strtod(s, e); }
SYSV static long double m_strtold_l(const char *s, char **e, void *l) { return strtold(s, e); }

/* __extendhfsf2: half (младшие 16 бит xmm0) -> float */
SYSV static float m_extendhfsf2(float x)
{
    uint32_t bits;
    memcpy(&bits, &x, 4);
    uint32_t h = bits & 0xffff, s = (h >> 15) << 31, e = (h >> 10) & 0x1f, m = h & 0x3ff, r;
    if (e == 0) {
        if (!m) r = s;
        else { e = 127 - 15 + 1; while (!(m & 0x400)) { m <<= 1; e--; } m &= 0x3ff; r = s | e << 23 | m << 13; }
    } else if (e == 31) r = s | 0x7f800000u | m << 13;
    else r = s | (e + 127 - 15) << 23 | m << 13;
    float f;
    memcpy(&f, &r, 4);
    return f;
}

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry at_shims[] = {
    F(_openat, m_openat), F(_fstatat$INODE64, m_fstatat), F(_fstatat, m_fstatat),
    F(_unlinkat, m_unlinkat), F(_mkdirat, m_mkdirat), F(_readlinkat, m_readlinkat),
    F(_fchmodat, m_fchmodat), F(_fchownat, m_fchownat), F(_faccessat, m_faccessat),
    F(_symlinkat, m_symlinkat), F(_renameat, m_renameat), F(_linkat, m_linkat),
    F(_renameatx_np, m_renameatx_np), F(_renamex_np, m_renamex_np),
    F(_utimensat, m_utimensat), F(_futimens, m_futimens), F(_futimes, m_futimes),
    F(_fdopendir$INODE64, m_fdopendir), F(_fdopendir, m_fdopendir), F(_fchdir, m_fchdir),
    F(_mkfifo, m_unsupported), F(_mkfifoat, m_unsupported), F(_mknod, m_eperm), F(_mknodat, m_eperm),
    F(_fclonefileat, m_unsupported), F(_clonefile, m_unsupported),
    F(_acl_get_file, m_null_unsupported), F(_acl_get_fd, m_null_unsupported),
    F(_acl_get_fd_np, m_null_unsupported), F(_acl_get_link_np, m_null_unsupported),
    F(_acl_init, m_null_unsupported), F(_acl_set_file, m_unsupported), F(_acl_set_fd, m_unsupported),
    F(_acl_free, m_zero), F(_acl_get_entry, m_acl_get_entry),
    F(_fdatasync, m_fdatasync), F(_sync, m_nothing), F(_fpathconf, m_fpathconf),
    F(_getprogname, m_getprogname), F(_setprogname, m_setprogname),
    F(_putc_unlocked, m_putc_unlocked), F(_getc_unlocked, m_getc_unlocked),
    F(_putchar_unlocked, m_putchar_unlocked), F(_getchar_unlocked, m_getchar_unlocked),
    F(_posix_memalign, m_posix_memalign), F(_aligned_alloc, m_aligned_alloc), F(_valloc, m_valloc),
    F(_clock_getres, m_clock_getres), F(_clock_settime, m_eperm), F(_settimeofday, m_eperm),
    F(_issetugid, m_zero), F(_strmode, m_strmode), F(_getmntinfo$INODE64, m_getmntinfo),
    F(_getmntinfo, m_getmntinfo),
    F(_getutxent, m_null_unsupported), F(_setutxent, m_nothing), F(_endutxent, m_nothing),
    F(_utmpxname, m_zero), F(_lchmod, m_zero), F(_chroot, m_eperm), F(_setgroups, m_eperm),
    F(_getgrouplist, m_getgrouplist), F(_gethostid, m_gethostid),
    F(_getpriority, m_zero), F(_setpriority, m_zero),
    F(_strtof, m_strtof), F(_strtod_l, m_strtod_l), F(_strtold_l, m_strtold_l),
    F(___extendhfsf2, m_extendhfsf2),
    { NULL, NULL }
};
