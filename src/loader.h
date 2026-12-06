#ifndef MACLOAD_LOADER_H
#define MACLOAD_LOADER_H

#include <stdint.h>
#include <stddef.h>
#include <wchar.h>
#include "macho.h"

/* ------------------------------------------------------------------ */
/* Память (vmem.c). Весь наш код выделяет память через ml_malloc: она  */
/* лежит в арене по фиксированному адресу и копируется при fork().     */
/* ------------------------------------------------------------------ */
#define NOFORK __attribute__((section(".nofork")))   /* у каждого процесса своя */

void  *ml_malloc(size_t n);
void  *ml_calloc(size_t a, size_t b);
void  *ml_realloc(void *p, size_t n);
void   ml_free(void *p);
void  *ml_memalign(size_t align, size_t n);
size_t ml_usable_size(const void *p);
char  *ml_strdup(const char *s);
wchar_t *ml_wcsdup(const wchar_t *s);
#define malloc(n)      ml_malloc(n)
#define calloc(a, b)   ml_calloc(a, b)
#define realloc(p, n)  ml_realloc(p, n)
#define free(p)        ml_free(p)
#define strdup(s)      ml_strdup(s)
#define _strdup(s)     ml_strdup(s)
#define _wcsdup(s)     ml_wcsdup(s)

int   vm_init(uintptr_t want);
void  vm_activate(void);
uintptr_t vm_base(void);
void *vm_alloc(size_t size, unsigned long prot);
void  vm_free(void *p, size_t size);
void  vm_track(void *addr, size_t size);
int   vm_fork_ready(void);
int   vm_copy_to(void *child, uintptr_t skip_lo, uintptr_t skip_hi);

/* Состояние потока: всё, что раньше было __thread в нашем коде.
 * (__thread в mingw — emutls, его не перенести в потомка fork.) */
typedef struct tstate {
    int   err;                  /* errno macOS */
    void *self;                 /* mthread */
    void **tsd;                 /* pthread_getspecific */
    uint8_t *tlv_blocks[8];     /* __thread программы */
    void *cmp, *dcmp;           /* компараторы qsort/scandir */
    _Alignas(16) char tm_buf[64];
    char  tz_name[2][64];
    char  path_buf[2][1024];    /* dirname/basename */
    char  dl_err[2300];
    int   dl_err_set;
    char  dl_leaf[260], dl_fname[2048], dl_sname[512];
} tstate;
tstate *ts_get(void);
int     sysv_call2(void *fn, const void *a, const void *b);   /* thunks.S */
intptr_t sysv_call3(void *fn, const void *a, const void *b, const void *c);
void    ts_set(tstate *t);
void    ts_release(void);

/* Функции, вызываемые из macOS-кода, должны следовать System V ABI. */
#define SYSV __attribute__((sysv_abi))

#define MAX_SEGS   32
#define MAX_DYLIBS 64

typedef struct {
    char     name[17];
    uint64_t vmaddr, vmsize, fileoff, filesize;
    uint32_t initprot, nsects;
    const struct section_64 *sects;
} macho_seg;

typedef struct macho_image {
    uint8_t *file_alloc;        /* весь файл                     */
    uint8_t *file;              /* выбранный срез (для fat)      */
    size_t   file_size;
    const struct mach_header_64 *hdr;
    wchar_t *path_w;            /* откуда загружен (полный путь Windows) */

    macho_seg segs[MAX_SEGS];
    int       nsegs;

    const struct dyld_info_command     *dyld_info;
    const struct linkedit_data_command *chained;
    const struct symtab_command        *symtab;
    const uint8_t *exports;     /* export trie                   */
    uint32_t       exports_size;

    /* Зависимости — в порядке load commands: номер библиотеки в привязке = индекс + 1 */
    const char *dylibs[MAX_DYLIBS];
    uint32_t    dylib_cmd[MAX_DYLIBS];    /* LC_LOAD_DYLIB / LC_LOAD_WEAK_DYLIB / LC_REEXPORT_DYLIB… */
    struct macho_image *deps[MAX_DYLIBS]; /* загруженные зависимости (NULL — нет)  */
    int         dep_hle[MAX_DYLIBS];      /* зависимость — наша libSystem          */
    int         ndylibs;
    const char *install_name;   /* LC_ID_DYLIB                   */
    const char *rpaths[16];
    int         nrpaths;

    int      has_main;
    uint64_t entryoff, stacksize;

    uint64_t vm_lo, vm_hi;      /* диапазон отображаемых сегментов */
    uint64_t text_vmaddr;       /* адрес mach_header в VM          */
    uint8_t *base;              /* хостовый адрес, соответствующий vm_lo */
    int64_t  slide;             /* насколько сдвинули образ        */

    int nmissing;               /* сколько импортов не реализовано */
    int fixed_up, inited, visiting;
    struct macho_image *loaded_by;   /* кто потребовал (для цепочки @rpath) */
    struct macho_image *next;        /* список всех образов           */
} macho_image;

extern int g_verbose;
extern int g_force_slide;   /* -s: не вставать на родной адрес, проверить rebase */
#define LOG(...) do { if (g_verbose) fprintf(stderr, "[macload] " __VA_ARGS__); } while (0)

int   macho_parse(macho_image *img, const char *path);
void  macho_trim_file(macho_image *img);
int   macho_parse_w(macho_image *img, const wchar_t *path);
void *macho_host(macho_image *img, uint64_t vm);
void *macho_missing_stub(const char *name);
typedef void (*macho_bind_cb)(macho_image *img, const char *sym, int ord, int weak_import, void *ctx);
int   macho_walk_binds(macho_image *img, macho_bind_cb cb, void *ctx);

/* dyld.c — граф образов и разрешение символов */
macho_image *dyld_load_main(const char *path);
int   dyld_prepare(void);
void  dyld_run_initializers(int argc, char **argv, char **envp, char **apple);
void *dyld_resolve(macho_image *img, int ord, const char *sym, int weak_import);
void *dyld_lookup(macho_image *img, int ord, const char *sym);
int   dyld_is_hle(const char *install_name);
const char *dyld_alias_package(const char *system_dylib);
const char *dyld_symbolize(uint64_t addr, uint64_t *off, const char **image);
extern int g_memprof;                       /* memprof.c: MACLOAD_MEMPROF=1 */
void memprof_init(void);
void memprof_record(size_t n);
void memprof_dump(FILE *out);
void  dyld_dump(const char *path);
extern macho_image *g_main_image;
int   macho_map(macho_image *img);
int   macho_fixup(macho_image *img);
int   macho_protect(macho_image *img);
void  macho_dump(macho_image *img);
void *macho_entry(macho_image *img);
int   macho_init_funcs(macho_image *img, void **out, int max);
const char *macho_symbolize(macho_image *img, uint64_t host_addr, uint64_t *off);

/* libsystem.c, pthread.c */
struct shim_entry { const char *name; void *addr; };
extern const struct shim_entry pthread_shims[];
extern const struct shim_entry extra_shims[];
void  libc_extra_init(void);
extern const struct shim_entry posixfs_shims[];
extern const struct shim_entry dyld_shims[];
void  posixfs_init(void);
wchar_t *path_to_win(const char *posix);       /* posixfs.c: пути macOS -> Windows */
char    *path_from_win(const wchar_t *win);    /*            и обратно           */
const wchar_t *posixfs_root(void);
#define FSM_FOLLOW 1
#define FSM_QUIET  2
int  fs_may_modify(const wchar_t *w, int how);   /* менять можно только песочницу */
int  posixfs_root_safe(void);
int   posixfs_enter_sandbox(void);              /* корень песочницы */
void *shim_lookup(const char *name);
int   tlv_register(const void *tmpl, size_t size, size_t align);
void  m_tlv_get_addr(void);
int   macho_setup_tlv(macho_image *img);

/* update.c */
const char *macload_version(void);
const char *macload_version_full(void);   /* с номером сборки dev */
int   update_channel(const char *arg);

/* trace.c: MACLOAD_TRACE=1 — журнал вызовов */
extern int g_trace;
int   trace_init(void);
void *trace_wrap(const char *sym, void *target);
const void *trace_unwrap(const void *p);
void  trace_note(const char *fmt, ...);
int   dyld_addr_is_code(const void *a);
void  update_cleanup(void);
int   update_check(void);
int   update_install(int assume_yes);
void  libsys_init(void);
const char *mac_strerror(int e);
char **libsys_environ(void);
wchar_t *u8_to_w(const char *s);
char    *w_to_u8(const wchar_t *w);
void  libsys_exit(int code) __attribute__((noreturn));

/* main.c: консоль Windows переключается в UTF-8 на время работы
 * и возвращается в исходную кодировку при любом выходе */
void  console_restore(void);
void  exit_signal(int sig) __attribute__((noreturn));   /* смерть от сигнала */

/* process.c — fork/exec/wait/pipe */
extern const struct shim_entry process_shims[];
extern int g_is_child;          /* нас запустил macload (fork/exec) */
int   fork_child_main(int argc, char **argv);
void  proc_init(void);
void  fd_set_cloexec(int fd, int on);
void  fd_noinherit(int fd);
int   fd_nonblock(int fd);       /* O_NONBLOCK у pipe/файла */
int   exec_wait_exit_code(unsigned long code);
extern uintptr_t g_stack_lo, g_stack_hi;   /* стек программы (в арене) */
int   proc_poll_exited(void);                 /* сколько потомков завершилось с прошлого раза */
int   proc_child_handles(void **hs, int max);

/* signals.c */
extern const struct shim_entry signal_shims[];
void  sig_init(void);
void  sig_after_fork_child(void);
void  sig_bind_thread(void);
int   sig_check(void);           /* 0 — ничего, 1 — обработчик с SA_RESTART, 2 — EINTR */
int   sig_deliverable(void);
unsigned long sig_wait(int n, void *const *hs, unsigned long ms);   /* (DWORD)-1 — EINTR */
void  sig_io_begin(void);
void  sig_io_end(void);
int   sig_send(int pid, int sig);
int   sig_raise_self(int sig);
int   sig_default_ignored(int sig);
void  sig_forward_to(unsigned long pid);
void  sig_raise_async(int sig);
uint32_t sig_ignored_mask(void);
uint32_t sig_blocked_mask(void);
void *sig_event(void);

/* tty.c, unix.c, wchar.c, regex.c, iconv.c */
extern const struct shim_entry tty_shims[], unix_shims[], unix_shims2[], wchar_shims[], regex_shims[], iconv_shims[];
void  tty_init(void);

/* macfile.c — FILE с раскладкой Apple; mf_u — настоящий поток msvcrt внутри */
#include <stdio.h>
FILE *mf_u(void *mf);
void  mf_sync(void *mf);
void *mf_wrap(FILE *u, const char *mode);
void  mf_release(void *mf);
void  mf_set_cookie(void *mf, FILE *u);
void *mf_std(int i);

/* atfuncs.c — дескрипторы каталогов, *at-функции */
extern const struct shim_entry at_shims[];
int   dirfd_open_w(const wchar_t *w);
int   dirfd_is(int fd);
void  dirfd_forget(int fd);
void  dirfd_dup(int from, int to);

/* sock.c — сокеты поверх Winsock */
extern const struct shim_entry sock_shims[];
extern const struct shim_entry getopt_shims[];
extern const struct shim_entry more_shims[];
void  sock_init(void);
int   sock_is(int fd);
void  sock_dup(int from, int to);
void  sock_forget(int fd);
int   sock_read(int fd, void *buf, unsigned n);
int   sock_write(int fd, const void *buf, unsigned n);
int   sock_close(int fd);
int   sock_getfl(int fd);
int   sock_setfl(int fd, long fl);
int   sock_fionbio(int fd, int on);
int   sock_nread(int fd);
int   sock_ready(int fd);          /* 1 — чтение, 2 — запись, 4 — ошибка */
void  tty_restore(void);
int   tty_read(int fd, void *buf, unsigned n);
void  macload_exit_process(int code) __attribute__((noreturn));

#endif
