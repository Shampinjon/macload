#ifndef MACLOAD_LOADER_H
#define MACLOAD_LOADER_H

#include <stdint.h>
#include <stddef.h>
#include <wchar.h>
#include "macho.h"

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
const char *dyld_symbolize(uint64_t addr, uint64_t *off, const char **image);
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
void *shim_lookup(const char *name);
int   tlv_register(const void *tmpl, size_t size, size_t align);
void  m_tlv_get_addr(void);
int   macho_setup_tlv(macho_image *img);

/* update.c */
const char *macload_version(void);
void  update_cleanup(void);
int   update_check(void);
int   update_install(int assume_yes);
void  libsys_init(void);
char **libsys_environ(void);
wchar_t *u8_to_w(const char *s);
char    *w_to_u8(const wchar_t *w);
void  libsys_exit(int code) __attribute__((noreturn));

/* main.c: консоль Windows переключается в UTF-8 на время работы
 * и возвращается в исходную кодировку при любом выходе */
void  console_restore(void);
void  macload_exit_process(int code) __attribute__((noreturn));

#endif
