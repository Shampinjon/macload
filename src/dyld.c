/*
 * dyld.c — наш маленький dyld: загрузка .dylib, разрешение символов,
 * порядок инициализации, dlopen/dlsym/dladdr и функции _dyld_*.
 *
 * Как dyld ищет библиотеку по её имени из LC_LOAD_DYLIB:
 *   1. DYLD_LIBRARY_PATH — каталоги, где ищется файл с тем же именем;
 *   2. @rpath/x — каталоги из LC_RPATH загружающего образа и всей цепочки
 *      тех, кто его загрузил (до программы включительно);
 *      @loader_path/x — рядом с загружающим образом;
 *      @executable_path/x — рядом с программой;
 *      /абсолютный/путь — внутри песочницы macload (см. posixfs.c);
 *   3. запасной вариант — файл с тем же именем рядом с программой и в
 *      DYLD_FALLBACK_LIBRARY_PATH (по умолчанию /usr/local/lib:/usr/lib).
 * Системные библиотеки macOS (libSystem и её части) не загружаются:
 * их функции даёт наша HLE-реализация.
 *
 * Символы ищутся «двухуровнево»: номер библиотеки в привязке указывает,
 * в какой именно зависимости искать; внутри — по таблице экспорта
 * (export trie), с учётом реэкспорта.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "loader.h"

int  *libsys_errno_ptr(void);

macho_image *g_main_image;
static macho_image *g_images, **g_tail = &g_images;
static int g_nimages;
static SRWLOCK g_lock = SRWLOCK_INIT;        /* dlopen из разных потоков */
static int g_argc;
static char **g_argv, **g_envp, **g_apple;

/* ------------------------------------------------------------------ */
/* Системные библиотеки macOS, которые заменяет наша libSystem         */
/* ------------------------------------------------------------------ */

int dyld_is_hle(const char *name)
{
    static const char *const hle[] = {
        "/usr/lib/libSystem.B.dylib", "/usr/lib/libSystem.dylib", "/usr/lib/libc.dylib",
        "/usr/lib/libm.dylib", "/usr/lib/libpthread.dylib", "/usr/lib/libdl.dylib",
        "/usr/lib/libgcc_s.1.dylib", "/usr/lib/libinfo.dylib", "/usr/lib/libutil.dylib",
        "/usr/lib/libiconv.2.dylib", "/usr/lib/libiconv.dylib", "/usr/lib/libcharset.1.dylib",
        "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
        "/System/Library/Frameworks/CoreServices.framework/Versions/A/CoreServices",
        /* системные библиотеки, которые curl/openssl тянут «на всякий случай»:
         * своих реализаций нет, функции — заглушки (iconv.c) */
        "/System/Library/Frameworks/Security.framework/Versions/A/Security",
        "/System/Library/Frameworks/SystemConfiguration.framework/Versions/A/SystemConfiguration",
        "/System/Library/Frameworks/LDAP.framework/Versions/A/LDAP",
        "/System/Library/Frameworks/Kerberos.framework/Versions/A/Kerberos",
        "/System/Library/Frameworks/GSS.framework/Versions/A/GSS",
        "/System/Library/Frameworks/CFNetwork.framework/Versions/A/CFNetwork",
        "/usr/lib/libicucore.A.dylib", "/usr/lib/libresolv.9.dylib", NULL
    };
    if (!strncmp(name, "/usr/lib/system/", 16)) return 1;
    for (int i = 0; hle[i]; i++) if (!strcmp(name, hle[i])) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Поиск файла библиотеки                                              */
/* ------------------------------------------------------------------ */

static int file_exists(const wchar_t *w)
{
    DWORD a = GetFileAttributesW(w);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static wchar_t *dir_of(const wchar_t *p)
{
    wchar_t *d = _wcsdup(p);
    wchar_t *s1 = wcsrchr(d, L'\\'), *s2 = wcsrchr(d, L'/');
    wchar_t *s = s1 > s2 ? s1 : s2;
    if (s) *s = 0; else wcscpy(d, L".");
    return d;
}

static wchar_t *join_dir(const wchar_t *dir, const char *rest)
{
    wchar_t *r = u8_to_w(rest);
    size_t dl = wcslen(dir), rl = wcslen(r);
    wchar_t *out = malloc((dl + rl + 2) * sizeof(wchar_t));
    wcscpy(out, dir);
    out[dl] = L'\\';
    for (size_t i = 0; i <= rl; i++) out[dl + 1 + i] = r[i] == L'/' ? L'\\' : r[i];
    free(r);
    return out;
}

/* @executable_path, @loader_path; абсолютные POSIX-пути — в песочницу */
static wchar_t *expand_at(const char *p, macho_image *loader)
{
    if (!strncmp(p, "@executable_path", 16) && (p[16] == '/' || !p[16])) {
        wchar_t *d = dir_of(g_main_image->path_w), *r = p[16] ? join_dir(d, p + 17) : _wcsdup(d);
        free(d);
        return r;
    }
    if (!strncmp(p, "@loader_path", 12) && (p[12] == '/' || !p[12])) {
        wchar_t *d = dir_of((loader ? loader : g_main_image)->path_w), *r = p[12] ? join_dir(d, p + 13) : _wcsdup(d);
        free(d);
        return r;
    }
    return path_to_win(p);
}

/* Перебор каталогов из переменной вида "/a/b:/c" (разделители ':' и ';', «C:\» — не разделитель) */
static wchar_t *search_dirs(const char *list, const char *leaf)
{
    if (!list || !*list) return NULL;
    char *copy = strdup(list), *p = copy;
    wchar_t *found = NULL;
    while (*p && !found) {
        char *e = p;
        while (*e && *e != ';' && !(*e == ':' && !(e == p + 1 && (e[1] == '\\' || e[1] == '/')))) e++;
        char save = *e;
        *e = 0;
        if (*p) {
            char *cand = malloc(strlen(p) + strlen(leaf) + 2);
            sprintf(cand, "%s/%s", p, leaf);
            wchar_t *w = expand_at(cand, NULL);
            free(cand);
            if (file_exists(w)) found = w; else free(w);
        }
        *e = save;
        p = *e ? e + 1 : e;
    }
    free(copy);
    return found;
}

static wchar_t *find_dylib_real(const char *name, macho_image *loader);

/* Системные библиотеки macOS, которых у нас нет, но есть совместимая замена
 * из Homebrew или MacPorts: ищем замену, если оригинала нет. */
static const struct { const char *sys, *pkg, *leaf; } g_aliases[] = {
    /* ncurses 5.7 от Apple -> ncursesw 6: те же функции terminfo/termcap */
    { "/usr/lib/libncurses.5.4.dylib", "ncurses", "libncursesw.6.dylib" },
    { "/usr/lib/libz.1.dylib", "zlib", "libz.1.dylib" },
    { "/usr/lib/libcurl.4.dylib", "curl", "libcurl.4.dylib" },
    { "/usr/lib/libexpat.1.dylib", "expat", "libexpat.1.dylib" },
    { "/usr/lib/libsqlite3.dylib", "sqlite", "libsqlite3.dylib" },
    { "/usr/lib/libedit.3.dylib", "libedit", "libedit.0.dylib" },
};

/* Пакет Homebrew, заменяющий системную библиотеку macOS (NULL — нет такого) */
const char *dyld_alias_package(const char *name)
{
    for (size_t i = 0; i < sizeof g_aliases / sizeof g_aliases[0]; i++)
        if (!strcmp(name, g_aliases[i].sys)) return g_aliases[i].pkg;
    return NULL;
}

/* Сборки Homebrew хранят пути с заготовками, которые `brew` заменяет при установке.
 * Делаем ту же замену; префикс Homebrew на Intel-маках — /usr/local. */
static wchar_t *find_dylib(const char *name, macho_image *loader)
{
    /* @@HOMEBREW_CELLAR@@/<пакет>/<версия>/lib/x -> /usr/local/opt/<пакет>/lib/x:
     * --brew кладёт пакеты в opt без каталога версии */
    if (!strncmp(name, "@@HOMEBREW_CELLAR@@/", 20)) {
        const char *pkg = name + 20, *ver = strchr(pkg, '/');
        const char *rest = ver ? strchr(ver + 1, '/') : NULL;
        if (rest) {
            char *fixed = malloc(strlen(name) + 32);
            sprintf(fixed, "/usr/local/opt/%.*s%s", (int)(ver - pkg), pkg, rest);
            wchar_t *w = find_dylib_real(fixed, loader);
            free(fixed);
            if (w) return w;
        }
    }
    static const char *const pre[][2] = {
        { "@@HOMEBREW_PREFIX@@", "/usr/local" }, { "@@HOMEBREW_CELLAR@@", "/usr/local/Cellar" },
    };
    for (int i = 0; i < 2; i++) {
        size_t n = strlen(pre[i][0]);
        if (!strncmp(name, pre[i][0], n)) {
            char *fixed = malloc(strlen(name) + 32);
            sprintf(fixed, "%s%s", pre[i][1], name + n);
            wchar_t *w = find_dylib_real(fixed, loader);
            free(fixed);
            return w;
        }
    }
    wchar_t *w = find_dylib_real(name, loader);
    if (w) return w;
    for (size_t i = 0; i < sizeof g_aliases / sizeof g_aliases[0]; i++) {
        if (strcmp(name, g_aliases[i].sys)) continue;
        char cand[3][256];
        snprintf(cand[0], 256, "/usr/local/opt/%s/lib/%s", g_aliases[i].pkg, g_aliases[i].leaf);
        snprintf(cand[1], 256, "/opt/local/lib/%s", g_aliases[i].leaf);
        snprintf(cand[2], 256, "%s", g_aliases[i].leaf);
        for (int k = 0; k < 3 && !w; k++) w = find_dylib_real(cand[k], loader);
        if (w) LOG("%s нет — используем замену %s\n", name, cand[0]);
    }
    return w;
}

static wchar_t *find_dylib_real(const char *name, macho_image *loader)
{
    const char *leaf = strrchr(name, '/');
    leaf = leaf ? leaf + 1 : name;
    wchar_t *w;

    if ((w = search_dirs(getenv("DYLD_LIBRARY_PATH"), leaf))) return w;

    if (!strncmp(name, "@rpath/", 7)) {
        /* rpath-ы загружающего образа и всех, кто его загрузил */
        macho_image *im = loader ? loader : g_main_image;
        for (int guard = 0; im && guard < 64; guard++) {
            for (int i = 0; i < im->nrpaths; i++) {
                wchar_t *dir = expand_at(im->rpaths[i], im);
                w = join_dir(dir, name + 7);
                free(dir);
                if (file_exists(w)) return w;
                free(w);
            }
            if (im == g_main_image) break;
            im = im->loaded_by ? im->loaded_by : g_main_image;
        }
    } else {
        w = expand_at(name, loader);
        if (file_exists(w)) return w;
        free(w);
    }

    /* запасные варианты: рядом с программой, затем DYLD_FALLBACK_LIBRARY_PATH */
    wchar_t *d = dir_of(g_main_image->path_w);
    w = join_dir(d, leaf);
    free(d);
    if (file_exists(w)) return w;
    free(w);
    const char *fb = getenv("DYLD_FALLBACK_LIBRARY_PATH");
    return search_dirs(fb && *fb ? fb : "/usr/local/lib:/usr/lib", leaf);
}

/* ------------------------------------------------------------------ */
/* Загрузка графа                                                      */
/* ------------------------------------------------------------------ */

static macho_image *find_loaded(const wchar_t *full)
{
    for (macho_image *im = g_images; im; im = im->next)
        if (!_wcsicmp(im->path_w, full)) return im;
    return NULL;
}

static char g_load_error[2048];

static macho_image *load_image(const wchar_t *wpath, macho_image *parent, int strict, int depth)
{
    wchar_t full[MAX_PATH * 2];
    if (!GetFullPathNameW(wpath, MAX_PATH * 2, full, NULL)) wcscpy(full, wpath);
    macho_image *im = find_loaded(full);
    if (im) return im;
    if (depth > 64) { snprintf(g_load_error, sizeof g_load_error, "слишком глубокая цепочка библиотек"); return NULL; }

    im = calloc(1, sizeof *im);
    if (macho_parse_w(im, full) < 0 || macho_map(im) < 0) {
        char *u = w_to_u8(full);
        snprintf(g_load_error, sizeof g_load_error, "не удалось загрузить %s", u);
        free(u);
        free(im);
        return NULL;
    }
    im->loaded_by = parent;
    *g_tail = im;
    g_tail = &im->next;
    g_nimages++;
    { char *u = w_to_u8(full); LOG("загружен образ %s\n", u); free(u); }

    for (int i = 0; i < im->ndylibs; i++) {
        const char *name = im->dylibs[i];
        if (dyld_is_hle(name)) { im->dep_hle[i] = 1; continue; }
        wchar_t *w = find_dylib(name, im);
        if (!w) {
            if (im->dylib_cmd[i] == LC_LOAD_WEAK_DYLIB) { LOG("слабая библиотека %s не найдена — пропускаем\n", name); continue; }
            char *who = w_to_u8(im->path_w);
            snprintf(g_load_error, sizeof g_load_error,
                     "Library not loaded: %s\n  Referenced from: %s\n"
                     "  Положите библиотеку рядом с программой или в песочницу macload по её пути\n"
                     "  (абсолютный путь /x/y.dylib -> папка root\\x\\y.dylib), либо укажите DYLD_LIBRARY_PATH.%s%s",
                     name, who,
                     !strncmp(name, "/usr/lib/libc++", 15) ? "\n  Установите libc++: vdk install libcxx" :
                     dyld_alias_package(name) ? "\n  Замена есть в Homebrew: macload --brew " : "",
                     !strncmp(name, "/usr/lib/libc++", 15) ? "" : dyld_alias_package(name) ? dyld_alias_package(name) : "");
            free(who);
            if (strict) return NULL;
            continue;
        }
        macho_image *dep = load_image(w, im, strict, depth + 1);
        free(w);
        if (!dep && strict) return NULL;
        im->deps[i] = dep;
    }
    return im;
}

macho_image *dyld_load_main(const char *path)
{
    macho_image *im = calloc(1, sizeof *im);
    if (macho_parse(im, path) < 0) return NULL;
    if (im->hdr->filetype != MH_EXECUTE) { fprintf(stderr, "vdk: %s — не программа, а библиотека\n", path); return NULL; }
    if (macho_map(im) < 0) return NULL;
    g_main_image = im;
    *g_tail = im;
    g_tail = &im->next;
    g_nimages++;
    for (int i = 0; i < im->ndylibs; i++) {
        const char *name = im->dylibs[i];
        if (dyld_is_hle(name)) { im->dep_hle[i] = 1; continue; }
        wchar_t *w = find_dylib(name, im);
        if (!w) {
            if (im->dylib_cmd[i] == LC_LOAD_WEAK_DYLIB) continue;
            fprintf(stderr, "vdk: Library not loaded: %s\n"
                            "  Положите библиотеку рядом с программой или в песочницу macload по её пути\n"
                            "  (абсолютный путь /x/y.dylib -> папка root\\x\\y.dylib), либо укажите DYLD_LIBRARY_PATH.\n", name);
            if (!strncmp(name, "/usr/lib/libc++", 15))
                fprintf(stderr, "  Установите libc++: vdk install libcxx\n");
            else if (dyld_alias_package(name))
                fprintf(stderr, "  Замена есть в Homebrew: macload --brew %s\n", dyld_alias_package(name));
            return NULL;
        }
        macho_image *dep = load_image(w, im, 1, 1);
        free(w);
        if (!dep) { fprintf(stderr, "vdk: %s\n", g_load_error); return NULL; }
        im->deps[i] = dep;
    }
    return im;
}

/* Привязки, TLS и права страниц — для всех ещё не подготовленных образов */
static int prepare_new(void)
{
    for (macho_image *im = g_images; im; im = im->next) {
        if (im->fixed_up) continue;
        if (macho_fixup(im) < 0 || macho_setup_tlv(im) < 0 || macho_protect(im) < 0) return -1;
        im->fixed_up = 1;
        macho_trim_file(im);
    }
    return 0;
}

int dyld_prepare(void) { return prepare_new(); }

/* ------------------------------------------------------------------ */
/* Таблица экспорта                                                    */
/* ------------------------------------------------------------------ */

static uint64_t uleb(const uint8_t **pp, const uint8_t *end)
{
    uint64_t r = 0; int sh = 0; const uint8_t *p = *pp;
    while (p < end) { uint8_t b = *p++; if (sh < 64) r |= (uint64_t)(b & 0x7f) << sh; sh += 7; if (!(b & 0x80)) break; }
    *pp = p;
    return r;
}

static void *export_lookup(macho_image *im, const char *sym, int depth);

/* Ищем символ в export trie образа. 1 — нашли (адрес в *out), 0 — нет */
static int trie_lookup(macho_image *im, const char *sym, void **out, int depth)
{
    const uint8_t *start = im->exports, *end = start + im->exports_size, *p = start;
    const char *s = sym;
    for (int guard = 0; guard < 4096 && p < end; guard++) {
        uint64_t term = uleb(&p, end);
        if (!*s && term) {
            const uint8_t *t = p;
            uint64_t flags = uleb(&t, end);
            if (flags & EXPORT_SYMBOL_FLAGS_REEXPORT) {
                uint64_t ord = uleb(&t, end);
                const char *imp = (const char *)t;
                if (!*imp) imp = sym;
                if (ord < 1 || ord > (uint64_t)im->ndylibs) return 0;
                if (im->dep_hle[ord - 1]) *out = shim_lookup(imp);
                else *out = im->deps[ord - 1] ? export_lookup(im->deps[ord - 1], imp, depth + 1) : NULL;
                return *out != NULL;
            }
            uint64_t off = uleb(&t, end);         /* для STUB_AND_RESOLVER это адрес заглушки */
            if ((flags & EXPORT_SYMBOL_FLAGS_KIND_MASK) == EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE)
                *out = (void *)(uintptr_t)off;
            else
                *out = macho_host(im, im->text_vmaddr + off);
            return 1;
        }
        const uint8_t *child = p + term;
        if (child >= end) return 0;
        uint8_t n = *child++;
        const uint8_t *next = NULL;
        for (uint8_t i = 0; i < n && child < end; i++) {
            const char *edge = (const char *)child;
            size_t el = strnlen(edge, (size_t)(end - child));
            child += el + 1;
            uint64_t node = uleb(&child, end);
            if (!next && !strncmp(s, edge, el)) { s += el; next = start + node; }
        }
        if (!next) return 0;
        p = next;
    }
    return 0;
}

/* Старые образы без trie: внешние символы из таблицы символов */
static void *symtab_lookup(macho_image *im, const char *sym)
{
    const struct symtab_command *st = im->symtab;
    if (!st || (uint64_t)st->symoff + (uint64_t)st->nsyms * sizeof(struct nlist_64) > im->file_size) return NULL;
    const struct nlist_64 *nl = (const void *)(im->file + st->symoff);
    const char *strs = (const char *)im->file + st->stroff;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        if ((nl[i].n_type & N_STAB) || (nl[i].n_type & N_TYPE) != N_SECT || !(nl[i].n_type & N_EXT)) continue;
        if (nl[i].n_strx < st->strsize && !strcmp(strs + nl[i].n_strx, sym)) return macho_host(im, nl[i].n_value);
    }
    return NULL;
}

static void *export_lookup(macho_image *im, const char *sym, int depth)
{
    if (!im || depth > 16) return NULL;
    void *a = NULL;
    if (im->exports ? trie_lookup(im, sym, &a, depth) : (a = symtab_lookup(im, sym)) != NULL) return a;
    /* LC_REEXPORT_DYLIB: символы целиком реэкспортированных библиотек видны через эту */
    for (int i = 0; i < im->ndylibs; i++) {
        if (im->dylib_cmd[i] != LC_REEXPORT_DYLIB) continue;
        if (im->dep_hle[i]) { if ((a = shim_lookup(sym))) return a; }
        else if ((a = export_lookup(im->deps[i], sym, depth + 1))) return a;
    }
    return NULL;
}

static void *flat_lookup(const char *sym)
{
    void *a;
    for (macho_image *im = g_images; im; im = im->next) if ((a = export_lookup(im, sym, 0))) return a;
    return shim_lookup(sym);
}

/* Поиск без создания заглушек: NULL — символа нет */
void *dyld_lookup(macho_image *img, int ord, const char *sym)
{
    if (ord > 0 && ord <= img->ndylibs) {
        if (img->dep_hle[ord - 1] || (!img->deps[ord - 1] && dyld_is_hle(img->dylibs[ord - 1]))) return shim_lookup(sym);
        return export_lookup(img->deps[ord - 1], sym, 0);
    }
    if (ord == BIND_SPECIAL_DYLIB_SELF) return export_lookup(img, sym, 0);
    if (ord == BIND_SPECIAL_DYLIB_MAIN_EXECUTABLE) return export_lookup(g_main_image, sym, 0);
    return flat_lookup(sym);                       /* плоский и «слабый» поиск */
}

void *dyld_resolve(macho_image *img, int ord, const char *sym, int weak_import)
{
    if (!strcmp(sym, "dyld_stub_binder")) return NULL;   /* не нужен: всё привязываем сразу */
    void *a = dyld_lookup(img, ord, sym);
    if (a) return a;
    if (weak_import) return NULL;                          /* слабый импорт: отсутствие — норма */
    img->nmissing++;
    LOG("  не найдено: %s (библиотека %d)\n", sym, ord);
    return macho_missing_stub(sym);
}

/* ------------------------------------------------------------------ */
/* Инициализация: зависимости раньше тех, кто от них зависит           */
/* ------------------------------------------------------------------ */

typedef void (SYSV *mac_init_t)(int, char **, char **, char **);

SYSV static void init_image(macho_image *im)
{
    if (!im || im->inited || im->visiting) return;
    im->visiting = 1;
    for (int i = 0; i < im->ndylibs; i++)
        if (im->dylib_cmd[i] != LC_LOAD_UPWARD_DYLIB) init_image(im->deps[i]);
    im->visiting = 0;
    im->inited = 1;
    void *inits[256];
    int n = macho_init_funcs(im, inits, 256);
    for (int i = 0; i < n; i++) {
        LOG("инициализатор %p\n", inits[i]);
        ((mac_init_t)inits[i])(g_argc, g_argv, g_envp, g_apple);
    }
}

void dyld_run_initializers(int argc, char **argv, char **envp, char **apple)
{
    g_argc = argc; g_argv = argv; g_envp = envp; g_apple = apple;
    for (macho_image *im = g_images; im; im = im->next) if (im != g_main_image) init_image(im);
    init_image(g_main_image);
}

/* ------------------------------------------------------------------ */
/* Символизация (отчёты о падениях, dladdr)                            */
/* ------------------------------------------------------------------ */

static macho_image *image_of(uint64_t addr)
{
    for (macho_image *im = g_images; im; im = im->next)
        if (addr >= (uint64_t)(uintptr_t)im->base && addr < (uint64_t)(uintptr_t)im->base + (im->vm_hi - im->vm_lo))
            return im;
    return NULL;
}

static const char *leaf_name(macho_image *im)
{
    char *buf = ts_get()->dl_leaf;
    const wchar_t *s1 = wcsrchr(im->path_w, L'\\'), *s2 = wcsrchr(im->path_w, L'/');
    const wchar_t *s = s1 > s2 ? s1 : s2;
    char *u = w_to_u8(s ? s + 1 : im->path_w);
    snprintf(buf, sizeof ts_get()->dl_leaf, "%s", u);
    free(u);
    return buf;
}

const char *dyld_symbolize(uint64_t addr, uint64_t *off, const char **image)
{
    macho_image *im = image_of(addr);
    if (!im) { if (image) *image = NULL; return NULL; }
    if (image) *image = leaf_name(im);
    return macho_symbolize(im, addr, off);
}

/* ------------------------------------------------------------------ */
/* dlopen и компания                                                   */
/* ------------------------------------------------------------------ */

#define RTLD_NEXT       ((void *)-1)
#define RTLD_DEFAULT    ((void *)-2)
#define RTLD_SELF       ((void *)-3)
#define RTLD_MAIN_ONLY  ((void *)-5)
#define RTLD_NOLOAD     0x10

static char g_hle_handle;                     /* «дескриптор» нашей libSystem */
#define dl_err (ts_get()->dl_err)
#define dl_err_set (ts_get()->dl_err_set)

static void set_dlerror(const char *fmt, const char *a, const char *b)
{
    snprintf(dl_err, sizeof dl_err, fmt, a, b);
    dl_err_set = 1;
}

SYSV static void *m_dlopen(const char *path, int mode)
{
    if (!path) return g_main_image;
    if (dyld_is_hle(path)) return &g_hle_handle;
    AcquireSRWLockExclusive(&g_lock);
    macho_image *im = NULL;
    wchar_t *w = NULL;
    if (strchr(path, '/') || strchr(path, '\\')) {
        w = find_dylib(path, g_main_image);
        if (!w) {                                   /* путь Windows или относительный — как есть */
            w = path_to_win(path);
            if (!file_exists(w)) { free(w); w = NULL; }
        }
    } else {
        w = search_dirs(getenv("DYLD_LIBRARY_PATH"), path);
        if (!w) w = find_dylib(path, g_main_image);
    }
    if (!w) { set_dlerror("dlopen(%s, %s): image not found", path, ""); goto out; }
    wchar_t full[MAX_PATH * 2];
    GetFullPathNameW(w, MAX_PATH * 2, full, NULL);
    if ((im = find_loaded(full)) || (mode & RTLD_NOLOAD)) goto out;
    g_load_error[0] = 0;
    im = load_image(w, g_main_image, 1, 0);
    if (!im) { set_dlerror("dlopen(%s): %s", path, g_load_error); goto out; }
    if (prepare_new() < 0) { set_dlerror("dlopen(%s): %s", path, "ошибка привязок"); im = NULL; goto out; }
    ReleaseSRWLockExclusive(&g_lock);
    init_image(im);                               /* конструкторы — без блокировки */
    free(w);
    return im;
out:
    ReleaseSRWLockExclusive(&g_lock);
    free(w);
    return im;
}

SYSV static void *m_dlsym(void *handle, const char *name)
{
    char sym[1024];
    snprintf(sym, sizeof sym, "_%s", name);       /* C-имя -> имя в Mach-O */
    void *a = NULL;
    AcquireSRWLockShared(&g_lock);
    if (handle == RTLD_DEFAULT || handle == RTLD_NEXT || handle == RTLD_SELF) a = flat_lookup(sym);
    else if (handle == RTLD_MAIN_ONLY) a = export_lookup(g_main_image, sym, 0);
    else if (handle == &g_hle_handle) a = shim_lookup(sym);
    else {
        macho_image *im;
        for (im = g_images; im && im != handle; im = im->next) {}
        if (im) {
            a = export_lookup(im, sym, 0);
            /* поиск и по зависимостям образа, как у dlsym в macOS */
            for (int i = 0; !a && i < im->ndylibs; i++)
                a = im->dep_hle[i] ? shim_lookup(sym) : export_lookup(im->deps[i], sym, 0);
        }
    }
    ReleaseSRWLockShared(&g_lock);
    if (!a) set_dlerror("dlsym(%s): symbol not found%s", name, "");
    else if (g_trace) a = trace_wrap(ml_strdup(sym), a);   /* тот же адрес, что у привязки */
    return a;
}

SYSV static int m_dlclose(void *handle) { (void)handle; return 0; }   /* выгрузку не поддерживаем */

SYSV static char *m_dlerror(void)
{
    if (!dl_err_set) return NULL;
    dl_err_set = 0;
    return dl_err;
}

typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } mac_dl_info;

SYSV static int m_dladdr(const void *addr, mac_dl_info *info)
{
    if (g_trace) addr = trace_unwrap(addr);
    macho_image *im = image_of((uint64_t)(uintptr_t)addr);
    if (!im) return 0;
    char *fname = ts_get()->dl_fname, *sname = ts_get()->dl_sname;
    char *p = path_from_win(im->path_w);
    snprintf(fname, sizeof ts_get()->dl_fname, "%s", p);
    free(p);
    info->dli_fname = fname;
    info->dli_fbase = macho_host(im, im->text_vmaddr);
    uint64_t off = 0;
    const char *s = macho_symbolize(im, (uint64_t)(uintptr_t)addr, &off);
    if (s) {
        snprintf(sname, sizeof ts_get()->dl_sname, "%s", s[0] == '_' ? s + 1 : s);
        info->dli_sname = sname;
        info->dli_saddr = (char *)addr - off;
    } else {
        info->dli_sname = NULL;
        info->dli_saddr = NULL;
    }
    return 1;
}

static macho_image *nth_image(uint32_t i)
{
    macho_image *im = g_images;
    while (im && i--) im = im->next;
    return im;
}

SYSV static uint32_t m__dyld_image_count(void) { return (uint32_t)g_nimages; }
SYSV static const void *m__dyld_get_image_header(uint32_t i) { macho_image *im = nth_image(i); return im ? macho_host(im, im->text_vmaddr) : NULL; }
SYSV static long long m__dyld_get_image_vmaddr_slide(uint32_t i) { macho_image *im = nth_image(i); return im ? im->slide : 0; }
SYSV static const char *m__dyld_get_image_name(uint32_t i)
{
    macho_image *im = nth_image(i);
    if (!im) return NULL;
    static char names[256][1024];
    if (i < 256 && !names[i][0]) { char *p = path_from_win(im->path_w); snprintf(names[i], 1024, "%s", p); free(p); }
    return i < 256 ? names[i] : NULL;
}

SYSV static int m__NSGetExecutablePath(char *buf, uint32_t *size)
{
    char *p = path_from_win(g_main_image->path_w);
    uint32_t need = (uint32_t)strlen(p) + 1;
    if (*size < need) { *size = need; free(p); return -1; }
    memcpy(buf, p, need);
    free(p);
    return 0;
}

static int g_ns_argc;
static char **g_ns_argv;
SYSV static int *m__NSGetArgc(void) { g_ns_argc = g_argc; return &g_ns_argc; }
SYSV static char ***m__NSGetArgv(void) { g_ns_argv = g_argv; return &g_ns_argv; }


/* _dyld_find_unwind_sections: libunwind из LLVM ищет по адресу кода таблицы раскрутки образа
 * (__eh_frame и __unwind_info): без неё исключения C++ не работают */
struct dyld_unwind_sections {
    const void *mh;
    const void *dwarf_section;
    uintptr_t dwarf_section_length;
    const void *compact_unwind_section;
    uintptr_t compact_unwind_section_length;
};

SYSV static int m__dyld_find_unwind_sections(void *addr, struct dyld_unwind_sections *info)
{
    macho_image *im = image_of((uint64_t)(uintptr_t)addr);
    if (!im || !info) return 0;
    memset(info, 0, sizeof *info);
    info->mh = (const void *)(uintptr_t)(im->text_vmaddr + (uint64_t)im->slide);
    const uint8_t *p = (const uint8_t *)im->hdr + sizeof(struct mach_header_64);
    for (uint32_t c = 0; c < im->hdr->ncmds; c++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sg = (const struct segment_command_64 *)p;
            const struct section_64 *sc = (const struct section_64 *)(sg + 1);
            for (uint32_t k = 0; k < sg->nsects; k++) {
                if (!strncmp(sc[k].segname, "__TEXT", 16) && !strncmp(sc[k].sectname, "__eh_frame", 16)) {
                    info->dwarf_section = (const void *)(uintptr_t)(sc[k].addr + (uint64_t)im->slide);
                    info->dwarf_section_length = (uintptr_t)sc[k].size;
                } else if (!strncmp(sc[k].segname, "__TEXT", 16) && !strncmp(sc[k].sectname, "__unwind_info", 16)) {
                    info->compact_unwind_section = (const void *)(uintptr_t)(sc[k].addr + (uint64_t)im->slide);
                    info->compact_unwind_section_length = (uintptr_t)sc[k].size;
                }
            }
        }
        p += lc->cmdsize;
    }
    return info->dwarf_section || info->compact_unwind_section;
}

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry dyld_shims[] = {
    F(__dyld_find_unwind_sections, m__dyld_find_unwind_sections),
    F(_dlopen, m_dlopen), F(_dlsym, m_dlsym), F(_dlclose, m_dlclose), F(_dlerror, m_dlerror), F(_dladdr, m_dladdr),
    F(__dyld_image_count, m__dyld_image_count), F(__dyld_get_image_header, m__dyld_get_image_header),
    F(__dyld_get_image_vmaddr_slide, m__dyld_get_image_vmaddr_slide), F(__dyld_get_image_name, m__dyld_get_image_name),
    F(__NSGetExecutablePath, m__NSGetExecutablePath), F(__NSGetArgc, m__NSGetArgc), F(__NSGetArgv, m__NSGetArgv),
    { NULL, NULL }
};

/* ------------------------------------------------------------------ */
/* --dump: программа, её библиотеки и чего не хватает во всём графе    */
/* ------------------------------------------------------------------ */

typedef struct { int missing, weak_missing; char names[4096]; } miss_ctx;

static void count_missing(macho_image *im, const char *sym, int ord, int weak, void *ctx)
{
    miss_ctx *m = ctx;
    if (!strcmp(sym, "dyld_stub_binder") || dyld_lookup(im, ord, sym)) return;
    if (weak) { m->weak_missing++; return; }
    if (strstr(m->names, sym)) return;
    m->missing++;
    size_t l = strlen(m->names);
    if (l + strlen(sym) + 2 < sizeof m->names) { if (l) strcat(m->names, " "); strcat(m->names, sym); }
}

void dyld_dump(const char *path)
{
    macho_image *im = calloc(1, sizeof *im);
    if (macho_parse(im, path) < 0) return;
    if (macho_map(im) < 0) return;
    g_main_image = im;
    *g_tail = im;
    g_tail = &im->next;
    g_nimages++;
    for (int i = 0; i < im->ndylibs; i++) {
        if (dyld_is_hle(im->dylibs[i])) { im->dep_hle[i] = 1; continue; }
        wchar_t *w = find_dylib(im->dylibs[i], im);
        if (w) { im->deps[i] = load_image(w, im, 0, 1); free(w); }
    }
    macho_dump(im);

    if (g_nimages > 1) {
        printf("\nВсе загружаемые образы и нереализованные импорты в них:\n");
        for (macho_image *x = g_images; x; x = x->next) {
            miss_ctx m = { 0, 0, "" };
            macho_walk_binds(x, count_missing, &m);
            printf("  %-32s нет: %d%s%s\n", leaf_name(x), m.missing, m.missing ? "  — " : "", m.names);
            for (int i = 0; i < x->ndylibs; i++)
                if (!x->dep_hle[i] && !x->deps[i])
                    printf("  %-32s   не найдена зависимость %s%s\n", "", x->dylibs[i],
                           x->dylib_cmd[i] == LC_LOAD_WEAK_DYLIB ? " (слабая — допустимо)" : "");
        }
    }
}

/* 1 — адрес в секции кода загруженного образа, 0 — в другой его части, -1 — не наш образ */
int dyld_addr_is_code(const void *a)
{
    for (macho_image *im = g_images; im; im = im->next) {
        if (!im->base) continue;
        uint64_t vm = (uint64_t)((const uint8_t *)a - im->base) + im->vm_lo;
        if ((const uint8_t *)a < im->base || vm >= im->vm_hi) continue;
        for (int i = 0; i < im->nsegs; i++)
            for (uint32_t k = 0; k < im->segs[i].nsects; k++) {
                const struct section_64 *s = &im->segs[i].sects[k];
                if (vm >= s->addr && vm < s->addr + s->size)
                    return (s->flags & 0x80000400u) != 0;   /* PURE_/SOME_INSTRUCTIONS */
            }
        return 0;
    }
    return -1;
}
