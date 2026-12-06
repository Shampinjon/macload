/*
 * loader.c — разбор Mach-O, отображение в память Windows и применение
 * фиксапов (rebase + bind) в обоих форматах: LC_DYLD_INFO и chained fixups.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

int g_verbose;
int g_force_slide;

/* ------------------------------------------------------------------ */
/* Утилиты                                                             */
/* ------------------------------------------------------------------ */

static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }
static uint64_t be64(uint64_t v) { return __builtin_bswap64(v); }

static uint64_t read_uleb(const uint8_t **pp, const uint8_t *end)
{
    uint64_t r = 0; int shift = 0; const uint8_t *p = *pp;
    while (p < end) {
        uint8_t b = *p++;
        if (shift < 64) r |= (uint64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    *pp = p;
    return r;
}

static int64_t read_sleb(const uint8_t **pp, const uint8_t *end)
{
    int64_t r = 0; int shift = 0; uint8_t b = 0; const uint8_t *p = *pp;
    while (p < end) {
        b = *p++;
        if (shift < 64) r |= (int64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    if (shift < 64 && (b & 0x40)) r |= -((int64_t)1 << shift);
    *pp = p;
    return r;
}

/* VM-адрес Mach-O -> адрес в нашем процессе */
static void *host(macho_image *img, uint64_t vm);
void *macho_host(macho_image *img, uint64_t vm) { return host(img, vm); }
static void *host(macho_image *img, uint64_t vm)
{
    if (vm < img->vm_lo || vm >= img->vm_hi) return NULL;
    return img->base + (vm - img->vm_lo);
}

static const char *lc_name(uint32_t cmd)
{
    switch (cmd) {
    case LC_SEGMENT_64:          return "LC_SEGMENT_64";
    case LC_SYMTAB:              return "LC_SYMTAB";
    case LC_DYSYMTAB:            return "LC_DYSYMTAB";
    case LC_LOAD_DYLIB:          return "LC_LOAD_DYLIB";
    case LC_LOAD_WEAK_DYLIB:     return "LC_LOAD_WEAK_DYLIB";
    case LC_REEXPORT_DYLIB:      return "LC_REEXPORT_DYLIB";
    case LC_ID_DYLIB:            return "LC_ID_DYLIB";
    case LC_LOAD_DYLINKER:       return "LC_LOAD_DYLINKER";
    case LC_UUID:                return "LC_UUID";
    case LC_RPATH:               return "LC_RPATH";
    case LC_CODE_SIGNATURE:      return "LC_CODE_SIGNATURE";
    case LC_DYLD_INFO:           return "LC_DYLD_INFO";
    case LC_DYLD_INFO_ONLY:      return "LC_DYLD_INFO_ONLY";
    case LC_VERSION_MIN_MACOSX:  return "LC_VERSION_MIN_MACOSX";
    case LC_FUNCTION_STARTS:     return "LC_FUNCTION_STARTS";
    case LC_MAIN:                return "LC_MAIN";
    case LC_UNIXTHREAD:          return "LC_UNIXTHREAD";
    case LC_DATA_IN_CODE:        return "LC_DATA_IN_CODE";
    case LC_SOURCE_VERSION:      return "LC_SOURCE_VERSION";
    case LC_BUILD_VERSION:       return "LC_BUILD_VERSION";
    case LC_DYLD_EXPORTS_TRIE:   return "LC_DYLD_EXPORTS_TRIE";
    case LC_DYLD_CHAINED_FIXUPS: return "LC_DYLD_CHAINED_FIXUPS";
    default:                     return "?";
    }
}

/* ------------------------------------------------------------------ */
/* Разбор                                                              */
/* ------------------------------------------------------------------ */

static int select_slice(macho_image *img)
{
    uint8_t *buf = img->file_alloc;
    size_t size = img->file_size;
    if (size < 8) return -1;

    uint32_t magic = be32(*(uint32_t *)buf);
    if (magic != FAT_MAGIC && magic != FAT_MAGIC_64) {
        img->file = buf;
        return 0;
    }
    uint32_t n = be32(((struct fat_header *)buf)->nfat_arch);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t cpu; uint64_t off, sz;
        if (magic == FAT_MAGIC) {
            struct fat_arch *a = (struct fat_arch *)(buf + 8) + i;
            if ((uint8_t *)(a + 1) > buf + size) return -1;
            cpu = be32(a->cputype); off = be32(a->offset); sz = be32(a->size);
        } else {
            struct fat_arch_64 *a = (struct fat_arch_64 *)(buf + 8) + i;
            if ((uint8_t *)(a + 1) > buf + size) return -1;
            cpu = be32(a->cputype); off = be64(a->offset); sz = be64(a->size);
        }
        LOG("fat: срез %u cputype=0x%x offset=0x%llx size=0x%llx\n", i, cpu,
            (unsigned long long)off, (unsigned long long)sz);
        if (cpu == CPU_TYPE_X86_64) {
            if (off + sz > size) return -1;
            img->file = buf + off;
            img->file_size = sz;
            return 0;
        }
    }
    fprintf(stderr, "vdk: в универсальном бинарнике нет среза x86_64\n");
    return -1;
}

/* Путь вида /usr/bin/x — сначала в песочнице (иначе он попал бы в C:\usr\bin,
 * а под Wine — в настоящий /usr/bin Linux); если там нет — как есть из
 * командной строки Windows. */
int macho_parse(macho_image *img, const char *path)
{
    wchar_t *wpath = NULL;
    if (path[0] == '/') {
        wpath = path_to_win(path);
        if (GetFileAttributesW(wpath) == INVALID_FILE_ATTRIBUTES) { free(wpath); wpath = NULL; }
    }
    if (!wpath) wpath = u8_to_w(path);
    int r = macho_parse_w(img, wpath);
    free(wpath);
    return r;
}

int macho_parse_w(macho_image *img, const wchar_t *wpath)
{
    memset(img, 0, sizeof(*img));
    wchar_t full[MAX_PATH * 2];
    if (!GetFullPathNameW(wpath, MAX_PATH * 2, full, NULL)) wcscpy(full, wpath);
    img->path_w = _wcsdup(full);
    /* Файл может быть на миг занят (антивирус проверяет свежую библиотеку): повторяем */
    long long sz = 0;
    size_t got = 0;
    int err = 0, failed = 1;
    for (int attempt = 0; attempt < 5 && failed; attempt++) {
        if (attempt) Sleep(100 * attempt);
        FILE *f = _wfopen(full, L"rb");
        if (!f) {
            if (attempt == 4) { char *u = w_to_u8(full); fprintf(stderr, "vdk: не открыть %s\n", u); free(u); return -1; }
            continue;
        }
        fseek(f, 0, SEEK_END);
        sz = _ftelli64(f);
        fseek(f, 0, SEEK_SET);
        free(img->file_alloc);
        img->file_alloc = malloc(sz > 0 ? (size_t)sz : 1);
        img->file_size = (size_t)sz;
        got = 0;
        if (img->file_alloc && sz > 0) got = fread(img->file_alloc, 1, (size_t)sz, f);
        err = errno;
        failed = !img->file_alloc || sz <= 0 || got != (size_t)sz;
        fclose(f);
    }
    if (failed) {
        fprintf(stderr, "vdk: ошибка чтения (размер %lld, прочитано %zu, память %s, errno %d, winerr %lu)\n",
                sz, got, img->file_alloc ? "есть" : "НЕ выделена", err, (unsigned long)GetLastError());
        return -1;
    }

    if (select_slice(img) < 0) return -1;

    const struct mach_header_64 *h = (const void *)img->file;
    if (img->file_size < sizeof(*h) || h->magic != MH_MAGIC_64) {
        fprintf(stderr, "vdk: не 64-битный Mach-O\n");
        return -1;
    }
    if (h->cputype != CPU_TYPE_X86_64) {
        fprintf(stderr, "vdk: поддерживается только x86_64 (cputype=0x%x)%s\n",
                h->cputype, h->cputype == CPU_TYPE_ARM64 ? " — это arm64, нужен эмулятор CPU" : "");
        return -1;
    }
    if (h->filetype != MH_EXECUTE && h->filetype != MH_DYLIB && h->filetype != MH_BUNDLE) {
        fprintf(stderr, "vdk: поддерживаются исполняемые файлы и библиотеки (filetype=%u)\n", h->filetype);
        return -1;
    }
    if (sizeof(*h) + h->sizeofcmds > img->file_size) return -1;
    img->hdr = h;

    const uint8_t *p = (const uint8_t *)(h + 1);
    const uint8_t *end = p + h->sizeofcmds;
    img->vm_lo = UINT64_MAX;

    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *lc = (const void *)p;
        if (p + sizeof(*lc) > end || lc->cmdsize < sizeof(*lc) || p + lc->cmdsize > end) {
            fprintf(stderr, "vdk: битая load command #%u\n", i);
            return -1;
        }
        switch (lc->cmd) {
        case LC_SEGMENT_64: {
            const struct segment_command_64 *sc = (const void *)lc;
            if (img->nsegs >= MAX_SEGS) return -1;
            macho_seg *s = &img->segs[img->nsegs++];
            memcpy(s->name, sc->segname, 16);
            s->vmaddr = sc->vmaddr;   s->vmsize = sc->vmsize;
            s->fileoff = sc->fileoff; s->filesize = sc->filesize;
            s->initprot = sc->initprot;
            s->nsects = sc->nsects;
            s->sects = (const struct section_64 *)(sc + 1);
            if (s->fileoff + s->filesize > img->file_size) {
                fprintf(stderr, "vdk: сегмент %s выходит за файл\n", s->name);
                return -1;
            }
            if (s->fileoff == 0 && s->filesize > 0) img->text_vmaddr = s->vmaddr;
            /* __PAGEZERO (без прав, без данных) не отображаем */
            if (s->initprot == 0 && s->filesize == 0) break;
            if (s->vmaddr < img->vm_lo) img->vm_lo = s->vmaddr;
            if (s->vmaddr + s->vmsize > img->vm_hi) img->vm_hi = s->vmaddr + s->vmsize;
            break;
        }
        case LC_LOAD_DYLIB: case LC_LOAD_WEAK_DYLIB: case LC_REEXPORT_DYLIB:
        case LC_LOAD_UPWARD_DYLIB: case LC_LAZY_LOAD_DYLIB: {
            /* номер библиотеки в привязках — порядковый номер среди всех этих команд */
            const struct dylib_command *dc = (const void *)lc;
            if (img->ndylibs >= MAX_DYLIBS || dc->name_offset >= lc->cmdsize) {
                fprintf(stderr, "vdk: слишком много библиотек или битая команда\n");
                return -1;
            }
            img->dylib_cmd[img->ndylibs] = lc->cmd;
            img->dylibs[img->ndylibs++] = (const char *)lc + dc->name_offset;
            break;
        }
        case LC_ID_DYLIB: {
            const struct dylib_command *dc = (const void *)lc;
            if (dc->name_offset < lc->cmdsize) img->install_name = (const char *)lc + dc->name_offset;
            break;
        }
        case LC_RPATH: {
            const struct rpath_command *rc = (const void *)lc;
            if (img->nrpaths < 16 && rc->path_offset < lc->cmdsize)
                img->rpaths[img->nrpaths++] = (const char *)lc + rc->path_offset;
            break;
        }
        case LC_DYLD_EXPORTS_TRIE: {
            const struct linkedit_data_command *ld = (const void *)lc;
            if ((uint64_t)ld->dataoff + ld->datasize <= img->file_size) {
                img->exports = img->file + ld->dataoff;
                img->exports_size = ld->datasize;
            }
            break;
        }
        case LC_MAIN: {
            const struct entry_point_command *ec = (const void *)lc;
            img->has_main = 1;
            img->entryoff = ec->entryoff;
            img->stacksize = ec->stacksize;
            break;
        }
        case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY: {
            img->dyld_info = (const void *)lc;
            const struct dyld_info_command *di = img->dyld_info;
            if (di->export_size && (uint64_t)di->export_off + di->export_size <= img->file_size && !img->exports) {
                img->exports = img->file + di->export_off;
                img->exports_size = di->export_size;
            }
            break;
        }
        case LC_DYLD_CHAINED_FIXUPS:
            img->chained = (const void *)lc; break;
        case LC_SYMTAB:
            img->symtab = (const void *)lc; break;
        case LC_UNIXTHREAD:
            fprintf(stderr, "vdk: LC_UNIXTHREAD (старые бинарники без LC_MAIN) не поддерживается\n");
            return -1;
        }
        p += lc->cmdsize;
    }
    if (h->filetype == MH_EXECUTE && !img->has_main) { fprintf(stderr, "vdk: нет LC_MAIN\n"); return -1; }
    if (img->vm_lo >= img->vm_hi) { fprintf(stderr, "vdk: нет сегментов\n"); return -1; }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Отображение в память                                                */
/* ------------------------------------------------------------------ */

int macho_map(macho_image *img)
{
    size_t size = img->vm_hi - img->vm_lo;

    /* Пытаемся встать на «родной» адрес (обычно 0x100000000), иначе куда дадут.
     * Резервируем одним куском: гранулярность VirtualAlloc — 64 КБ,
     * а сегменты Mach-O выровнены по 4 КБ. */
    /* Образы без родного адреса (обычно .dylib с vmaddr 0) — в арену vmem.c:
     * там их найдёт fork(). Образ на родном адресе запоминаем отдельно. */
    if (!g_force_slide && img->vm_lo) {
        img->base = VirtualAlloc((void *)(uintptr_t)img->vm_lo, size,
                                 MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (img->base) vm_track(img->base, size);
    }
    if (!img->base)
        img->base = vm_alloc(size, PAGE_READWRITE);
    if (!img->base) {
        fprintf(stderr, "vdk: VirtualAlloc(%zu) не удался: %lu\n", size, GetLastError());
        return -1;
    }
    img->slide = (int64_t)((uintptr_t)img->base - img->vm_lo);
    LOG("образ: VM [0x%llx..0x%llx) -> хост %p, slide=%+lld\n",
        (unsigned long long)img->vm_lo, (unsigned long long)img->vm_hi,
        (void *)img->base, (long long)img->slide);

    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        if (s->initprot == 0 && s->filesize == 0) continue;
        uint64_t n = s->filesize < s->vmsize ? s->filesize : s->vmsize;
        memcpy(host(img, s->vmaddr), img->file + s->fileoff, n);
        /* остаток (zerofill, __bss) уже нулевой — VirtualAlloc обнуляет */
        LOG("  %-16s vm=0x%llx size=0x%llx file=0x%llx+0x%llx prot=%c%c%c\n", s->name,
            (unsigned long long)s->vmaddr, (unsigned long long)s->vmsize,
            (unsigned long long)s->fileoff, (unsigned long long)s->filesize,
            s->initprot & VM_PROT_READ ? 'r' : '-',
            s->initprot & VM_PROT_WRITE ? 'w' : '-',
            s->initprot & VM_PROT_EXECUTE ? 'x' : '-');
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Заглушки для нереализованных функций                                */
/* ------------------------------------------------------------------ */

static __attribute__((noreturn)) void missing_called(const char *name)
{
    fflush(stdout);
    fprintf(stderr, "vdk: вызвана нереализованная функция %s\n", name);
    fflush(stderr);
    exit_signal(6);
}

static uint8_t *g_stub_page;
static size_t   g_stub_used;
static struct { const char *name; void *addr; } g_missing[4096];
static int g_nmissing;

/* Генерируем на лету:  movabs rcx, name ; movabs rax, missing_called ; jmp rax
 * Код вызывается в SysV-конвенции, но аргумент кладём в rcx — как ждёт Win64. */
void *macho_missing_stub(const char *name)
{
    for (int i = 0; i < g_nmissing; i++)
        if (!strcmp(g_missing[i].name, name)) return g_missing[i].addr;

    if (!g_stub_page) {
        g_stub_page = vm_alloc(1 << 17, PAGE_EXECUTE_READWRITE);
        if (!g_stub_page) return NULL;
    }
    if (g_stub_used + 32 > (1 << 17) || g_nmissing >= 4096) return NULL;
    uint8_t *s = g_stub_page + g_stub_used;
    uint64_t n = (uint64_t)(uintptr_t)name, h = (uint64_t)(uintptr_t)missing_called;
    s[0] = 0x48; s[1] = 0xB9; memcpy(s + 2, &n, 8);    /* movabs rcx, imm64 */
    s[10] = 0x48; s[11] = 0xB8; memcpy(s + 12, &h, 8); /* movabs rax, imm64 */
    s[20] = 0xFF; s[21] = 0xE0;                        /* jmp rax           */
    g_stub_used += 32;
    g_missing[g_nmissing].name = name;
    g_missing[g_nmissing].addr = s;
    g_nmissing++;
    return s;
}


/* ------------------------------------------------------------------ */
/* Обход фиксапов. Один обходчик — два применения: загрузка и дамп.    */
/* ------------------------------------------------------------------ */

enum { BIND_NORMAL, BIND_LAZY, BIND_WEAK };

typedef struct {
    void (*rebase)(macho_image *, uint64_t slot, uint64_t target, uint8_t high8, void *ctx);
    void (*bind)(macho_image *, uint64_t slot, const char *sym, int64_t addend, int ord, int kind, int weak_import, void *ctx);
    void *ctx;
} fixup_ops;

static int seg_slot(macho_image *img, int seg, uint64_t off, uint64_t *vm)
{
    if (seg < 0 || seg >= img->nsegs) return -1;
    if (off + 8 > img->segs[seg].vmsize) return -1;
    *vm = img->segs[seg].vmaddr + off;
    return host(img, *vm) ? 0 : -1;
}

static int walk_rebase(macho_image *img, const fixup_ops *ops)
{
    const struct dyld_info_command *di = img->dyld_info;
    if (!di->rebase_size) return 0;
    if ((uint64_t)di->rebase_off + di->rebase_size > img->file_size) return -1;
    const uint8_t *p = img->file + di->rebase_off, *end = p + di->rebase_size;
    int seg = 0; uint64_t off = 0, vm;

#define DO_REBASE() do { \
        if (seg_slot(img, seg, off, &vm) < 0) { fprintf(stderr, "vdk: rebase вне сегмента\n"); return -1; } \
        ops->rebase(img, vm, *(uint64_t *)host(img, vm), 0, ops->ctx); \
    } while (0)

    while (p < end) {
        uint8_t b = *p++, op = b & REBASE_OPCODE_MASK, imm = b & REBASE_IMMEDIATE_MASK;
        switch (op) {
        case REBASE_OPCODE_DONE: return 0;
        case REBASE_OPCODE_SET_TYPE_IMM:
            if (imm != REBASE_TYPE_POINTER) { fprintf(stderr, "vdk: rebase type %d\n", imm); return -1; }
            break;
        case REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB: seg = imm; off = read_uleb(&p, end); break;
        case REBASE_OPCODE_ADD_ADDR_ULEB:          off += read_uleb(&p, end); break;
        case REBASE_OPCODE_ADD_ADDR_IMM_SCALED:    off += imm * 8; break;
        case REBASE_OPCODE_DO_REBASE_IMM_TIMES:
            for (int i = 0; i < imm; i++) { DO_REBASE(); off += 8; }
            break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES: {
            uint64_t n = read_uleb(&p, end);
            for (uint64_t i = 0; i < n; i++) { DO_REBASE(); off += 8; }
            break;
        }
        case REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB:
            DO_REBASE(); off += read_uleb(&p, end) + 8; break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES_SKIPPING_ULEB: {
            uint64_t n = read_uleb(&p, end), skip = read_uleb(&p, end);
            for (uint64_t i = 0; i < n; i++) { DO_REBASE(); off += skip + 8; }
            break;
        }
        default:
            fprintf(stderr, "vdk: неизвестный rebase opcode 0x%02x\n", op);
            return -1;
        }
    }
#undef DO_REBASE
    return 0;
}

static int walk_bind(macho_image *img, uint32_t foff, uint32_t fsize, int kind, const fixup_ops *ops)
{
    if (!fsize) return 0;
    if ((uint64_t)foff + fsize > img->file_size) return -1;
    const uint8_t *p = img->file + foff, *end = p + fsize;
    int seg = 0, ord = 0, weak_imp = 0; uint64_t off = 0, vm; int64_t addend = 0;
    const char *sym = NULL;

#define DO_BIND() do { \
        if (!sym || seg_slot(img, seg, off, &vm) < 0) { fprintf(stderr, "vdk: bind вне сегмента\n"); return -1; } \
        ops->bind(img, vm, sym, addend, ord, kind, weak_imp, ops->ctx); \
    } while (0)

    while (p < end) {
        uint8_t b = *p++, op = b & BIND_OPCODE_MASK, imm = b & BIND_IMMEDIATE_MASK;
        switch (op) {
        case BIND_OPCODE_DONE:
            if (kind == BIND_LAZY) break;   /* в lazy-потоке DONE разделяет записи */
            return 0;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM:  ord = imm; break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB: ord = (int)read_uleb(&p, end); break;
        case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM:  ord = imm ? (int8_t)(0xF0 | imm) : 0; break;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM: {
            weak_imp = (imm & BIND_SYMBOL_FLAGS_WEAK_IMPORT) != 0;
            sym = (const char *)p;
            const uint8_t *z = memchr(p, 0, end - p);
            if (!z) return -1;
            p = z + 1;
            break;
        }
        case BIND_OPCODE_SET_TYPE_IMM:  break; /* всегда pointer на x86_64 */
        case BIND_OPCODE_SET_ADDEND_SLEB: addend = read_sleb(&p, end); break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB: seg = imm; off = read_uleb(&p, end); break;
        case BIND_OPCODE_ADD_ADDR_ULEB: off += read_uleb(&p, end); break;
        case BIND_OPCODE_DO_BIND: DO_BIND(); off += 8; break;
        case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB: DO_BIND(); off += read_uleb(&p, end) + 8; break;
        case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED: DO_BIND(); off += imm * 8 + 8; break;
        case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB: {
            uint64_t n = read_uleb(&p, end), skip = read_uleb(&p, end);
            for (uint64_t i = 0; i < n; i++) { DO_BIND(); off += skip + 8; }
            break;
        }
        default:
            fprintf(stderr, "vdk: неподдерживаемый bind opcode 0x%02x\n", op);
            return -1;
        }
    }
#undef DO_BIND
    return 0;
}

static int walk_chained(macho_image *img, const fixup_ops *ops)
{
    const struct linkedit_data_command *lc = img->chained;
    if ((uint64_t)lc->dataoff + lc->datasize > img->file_size) return -1;
    const uint8_t *data = img->file + lc->dataoff;
    const struct dyld_chained_fixups_header *h = (const void *)data;

    if (h->symbols_format != 0) { fprintf(stderr, "vdk: сжатая таблица символов не поддерживается\n"); return -1; }

    /* Таблица импортов: номер -> (имя, addend) */
    const char *symbols = (const char *)data + h->symbols_offset;
    const char **names = calloc(h->imports_count + 1, sizeof(char *));
    int64_t *addends = calloc(h->imports_count + 1, sizeof(int64_t));
    int *ords = calloc(h->imports_count + 1, sizeof(int)), *weaks = calloc(h->imports_count + 1, sizeof(int));
    for (uint32_t i = 0; i < h->imports_count; i++) {
        const uint8_t *ip = data + h->imports_offset;
        uint32_t name_off; int64_t add = 0;
        switch (h->imports_format) {
        /* lib_ordinal: 8 (или 16) бит со знаком — 0xFE это -2 (плоский поиск) и т.п. */
        case DYLD_CHAINED_IMPORT: {
            uint32_t v = ((const uint32_t *)ip)[i];
            name_off = v >> 9;
            ords[i] = (int8_t)(v & 0xFF); weaks[i] = (v >> 8) & 1;
            break;
        }
        case DYLD_CHAINED_IMPORT_ADDEND: {
            uint32_t v = ((const uint32_t *)ip)[i * 2];
            name_off = v >> 9; add = ((const int32_t *)ip)[i * 2 + 1];
            ords[i] = (int8_t)(v & 0xFF); weaks[i] = (v >> 8) & 1;
            break;
        }
        case DYLD_CHAINED_IMPORT_ADDEND64: {
            uint64_t v = ((const uint64_t *)ip)[i * 2];
            name_off = (uint32_t)(v >> 32); add = ((const int64_t *)ip)[i * 2 + 1];
            ords[i] = (int16_t)(v & 0xFFFF); weaks[i] = (v >> 16) & 1;
            break;
        }
        default:
            fprintf(stderr, "vdk: imports_format %u\n", h->imports_format);
            return -1;
        }
        names[i] = symbols + name_off;
        addends[i] = add;
    }

    const struct dyld_chained_starts_in_image *si = (const void *)(data + h->starts_offset);
    for (uint32_t s = 0; s < si->seg_count; s++) {
        if (!si->seg_info_offset[s]) continue;
        const struct dyld_chained_starts_in_segment *ss =
            (const void *)((const uint8_t *)si + si->seg_info_offset[s]);
        uint16_t fmt = ss->pointer_format;
        if (fmt != DYLD_CHAINED_PTR_64 && fmt != DYLD_CHAINED_PTR_64_OFFSET) {
            fprintf(stderr, "vdk: pointer_format %u не поддерживается\n", fmt);
            return -1;
        }
        for (uint16_t pg = 0; pg < ss->page_count; pg++) {
            uint16_t start = ss->page_start[pg];
            if (start == DYLD_CHAINED_PTR_START_NONE) continue;
            if (start & DYLD_CHAINED_PTR_START_MULTI) { fprintf(stderr, "vdk: START_MULTI\n"); return -1; }
            uint64_t vm = img->text_vmaddr + ss->segment_offset + (uint64_t)pg * ss->page_size + start;
            for (;;) {
                uint64_t *slot = host(img, vm);
                if (!slot) { fprintf(stderr, "vdk: цепочка вне образа\n"); return -1; }
                uint64_t raw = *slot;
                uint32_t next = (raw >> 51) & 0xFFF;
                if (raw >> 63) {                       /* bind */
                    uint32_t ord = raw & 0xFFFFFF;
                    int64_t add = (raw >> 24) & 0xFF;
                    if (ord >= h->imports_count) return -1;
                    ops->bind(img, vm, names[ord], add + addends[ord], ords[ord], BIND_NORMAL, weaks[ord], ops->ctx);
                } else {                               /* rebase */
                    uint64_t target = raw & 0xFFFFFFFFFull;   /* 36 бит */
                    uint8_t high8 = (raw >> 36) & 0xFF;
                    if (fmt == DYLD_CHAINED_PTR_64_OFFSET) target += img->text_vmaddr;
                    ops->rebase(img, vm, target, high8, ops->ctx);
                }
                if (!next) break;
                vm += next * 4;                        /* шаг — 4 байта */
            }
        }
    }
    free(names); free(addends); free(ords); free(weaks);
    return 0;
}

static int walk_fixups(macho_image *img, const fixup_ops *ops)
{
    if (img->chained) return walk_chained(img, ops);
    if (img->dyld_info) {
        const struct dyld_info_command *di = img->dyld_info;
        if (walk_rebase(img, ops) < 0) return -1;
        if (walk_bind(img, di->bind_off, di->bind_size, BIND_NORMAL, ops) < 0) return -1;
        if (walk_bind(img, di->lazy_bind_off, di->lazy_bind_size, BIND_LAZY, ops) < 0) return -1;
        if (walk_bind(img, di->weak_bind_off, di->weak_bind_size, BIND_WEAK, ops) < 0) return -1;
        return 0;
    }
    fprintf(stderr, "vdk: нет информации о фиксапах\n");
    return -1;
}

/* --- применение --- */

static void apply_rebase(macho_image *img, uint64_t slot, uint64_t target, uint8_t high8, void *ctx)
{
    (void)ctx;
    *(uint64_t *)host(img, slot) = (target + img->slide) | ((uint64_t)high8 << 56);
}

static void apply_bind(macho_image *img, uint64_t slot, const char *sym, int64_t addend, int ord, int kind,
                       int weak_import, void *ctx)
{
    (void)ctx;
    if (kind == BIND_WEAK) return;  /* слабые определения (C++): оставляем свои */
    void *a = dyld_resolve(img, ord, sym, weak_import);
    if (g_trace && a && !addend) a = trace_wrap(sym, a);
    /* отсутствующий слабый импорт — это NULL, и addend к нему не прибавляют */
    *(uint64_t *)host(img, slot) = a ? (uint64_t)(uintptr_t)a + addend : 0;
    LOG("  bind %-28s -> %p%s%s\n", sym, a, kind == BIND_LAZY ? " (lazy)" : "", weak_import ? " (weak)" : "");
}

/* Обход только привязок — для проверки зависимостей в --dump */
typedef struct { macho_bind_cb cb; void *ctx; } walk_ctx;
static void walk_rebase_nop(macho_image *img, uint64_t slot, uint64_t target, uint8_t high8, void *ctx)
{
    (void)img; (void)slot; (void)target; (void)high8; (void)ctx;
}
static void walk_bind_cb(macho_image *img, uint64_t slot, const char *sym, int64_t addend, int ord, int kind,
                         int weak_import, void *ctx)
{
    (void)slot; (void)addend;
    walk_ctx *w = ctx;
    if (kind != BIND_WEAK) w->cb(img, sym, ord, weak_import, w->ctx);
}
static int walk_fixups(macho_image *img, const fixup_ops *ops);
int macho_walk_binds(macho_image *img, macho_bind_cb cb, void *ctx)
{
    walk_ctx w = { cb, ctx };
    fixup_ops ops = { walk_rebase_nop, walk_bind_cb, &w };
    return walk_fixups(img, &ops);
}

int macho_fixup(macho_image *img)
{
    fixup_ops ops = { apply_rebase, apply_bind, NULL };
    LOG("фиксапы: формат %s\n", img->chained ? "chained fixups" : "LC_DYLD_INFO (opcodes)");
    if (walk_fixups(img, &ops) < 0) return -1;
    if (img->nmissing)
        LOG("нереализованных импортов: %d (упадут только при вызове)\n", img->nmissing);
    return 0;
}


/* Копия файла в памяти нужна только для заголовка, таблиц привязок и LINKEDIT (экспорты, символы).
 * Содержимое сегментов уже скопировано в образ — возвращаем системе эти страницы: у clang и ld
 * библиотеки LLVM занимают сотни мегабайт, и без этого на Windows упираемся в лимит выделенной
 * памяти (ошибка 1455). Файл больше 2 МБ лежит в собственной области арены, страницы внутри неё
 * можно освобождать по одной; fork копирует только занятые страницы. */
void macho_trim_file(macho_image *img)
{
    static long min_size = -1;
    if (min_size < 0) { const char *e = getenv("MACLOAD_TRIM_MIN"); min_size = e && *e ? atol(e) : (2L << 20); }
    if (img->file_size < (size_t)min_size || !img->hdr) return;
    uintptr_t keep = (uintptr_t)img->file + sizeof(struct mach_header_64) + img->hdr->sizeofcmds;
    for (int i = 0; i < img->nsegs; i++) {
        const macho_seg *sg = &img->segs[i];
        if (!strcmp(sg->name, "__LINKEDIT") || !sg->filesize) continue;
        uintptr_t a = (uintptr_t)img->file + sg->fileoff, b = a + sg->filesize;
        if (a < keep) a = keep;
        a = (a + 4095) & ~(uintptr_t)4095;
        b &= ~(uintptr_t)4095;
        if (b > a) VirtualFree((void *)a, b - a, MEM_DECOMMIT);
    }
}

int macho_protect(macho_image *img)
{
    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        if (s->initprot == 0 && s->filesize == 0) continue;
        uint32_t pr = s->initprot;
        if (!strcmp(s->name, "__DATA_CONST")) pr &= ~VM_PROT_WRITE; /* как делает dyld */
        DWORD w;
        if (pr & VM_PROT_EXECUTE) w = (pr & VM_PROT_WRITE) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
        else if (pr & VM_PROT_WRITE) w = PAGE_READWRITE;
        else if (pr & VM_PROT_READ) w = PAGE_READONLY;
        else w = PAGE_NOACCESS;
        DWORD old;
        if (s->vmsize && !VirtualProtect(host(img, s->vmaddr), s->vmsize, w, &old)) {
            fprintf(stderr, "vdk: VirtualProtect(%s) не удался: %lu\n", s->name, GetLastError());
            return -1;
        }
    }
    FlushInstructionCache(GetCurrentProcess(), img->base, img->vm_hi - img->vm_lo);
    return 0;
}

/*
 * TLS: собираем шаблон из __thread_data/__thread_bss и подменяем в каждом
 * дескрипторе __thread_vars thunk (_tlv_bootstrap) на наш tlv_get_addr,
 * а key — на номер образа. offset в дескрипторе отсчитывается от начала
 * шаблона и остаётся как есть.
 */
int macho_setup_tlv(macho_image *img)
{
    uint64_t lo = UINT64_MAX, hi = 0, align = 1;
    int ndesc = 0;
    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        for (uint32_t j = 0; j < s->nsects; j++) {
            const struct section_64 *sec = &s->sects[j];
            uint32_t type = sec->flags & SECTION_TYPE;
            if (type == S_THREAD_LOCAL_REGULAR || type == S_THREAD_LOCAL_ZEROFILL) {
                if (sec->addr < lo) lo = sec->addr;
                if (sec->addr + sec->size > hi) hi = sec->addr + sec->size;
                if (sec->align < 16 && (1ull << sec->align) > align) align = 1ull << sec->align;
            } else if (type == S_THREAD_LOCAL_VARIABLES) {
                ndesc += (int)(sec->size / 24);
            }
        }
    }
    if (!ndesc) return 0;
    if (lo > hi) lo = hi = img->vm_lo;          /* переменные есть, шаблона нет */
    int key = tlv_register(host(img, lo), hi - lo, align);
    if (key < 0) return -1;
    LOG("TLS: %d переменных, шаблон %llu байт (выравнивание %llu)\n", ndesc,
        (unsigned long long)(hi - lo), (unsigned long long)align);

    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        for (uint32_t j = 0; j < s->nsects; j++) {
            const struct section_64 *sec = &s->sects[j];
            if ((sec->flags & SECTION_TYPE) != S_THREAD_LOCAL_VARIABLES) continue;
            uint64_t *d = host(img, sec->addr);
            for (uint64_t k = 0; k < sec->size / 24; k++) {
                d[k * 3 + 0] = (uint64_t)(uintptr_t)m_tlv_get_addr;
                d[k * 3 + 1] = (uint64_t)key;
            }
        }
    }
    return 0;
}

void *macho_entry(macho_image *img)
{
    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        if (img->entryoff >= s->fileoff && img->entryoff < s->fileoff + s->filesize)
            return host(img, s->vmaddr + (img->entryoff - s->fileoff));
    }
    return NULL;
}

int macho_init_funcs(macho_image *img, void **out, int max)
{
    int n = 0;
    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        for (uint32_t j = 0; j < s->nsects; j++) {
            const struct section_64 *sec = &s->sects[j];
            uint32_t type = sec->flags & SECTION_TYPE;
            if (type == S_MOD_INIT_FUNC_POINTERS) {
                uint64_t *ptrs = host(img, sec->addr);
                for (uint64_t k = 0; k < sec->size / 8 && n < max; k++) out[n++] = (void *)(uintptr_t)ptrs[k];
            } else if (type == S_INIT_FUNC_OFFSETS) {
                uint32_t *offs = host(img, sec->addr);
                for (uint64_t k = 0; k < sec->size / 4 && n < max; k++)
                    out[n++] = host(img, img->text_vmaddr + offs[k]);
            }
        }
    }
    return n;
}

const char *macho_symbolize(macho_image *img, uint64_t addr, uint64_t *off)
{
    if (!img->symtab || addr < (uint64_t)(uintptr_t)img->base ||
        addr >= (uint64_t)(uintptr_t)img->base + (img->vm_hi - img->vm_lo))
        return NULL;
    uint64_t vm = addr - img->slide;
    const struct symtab_command *st = img->symtab;
    if ((uint64_t)st->symoff + (uint64_t)st->nsyms * sizeof(struct nlist_64) > img->file_size) return NULL;
    const struct nlist_64 *nl = (const void *)(img->file + st->symoff);
    const char *strs = (const char *)img->file + st->stroff;
    const char *best = NULL; uint64_t bestv = 0;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        if (nl[i].n_type & N_STAB) continue;
        if ((nl[i].n_type & N_TYPE) != N_SECT) continue;
        if (nl[i].n_value <= vm && nl[i].n_value >= bestv && nl[i].n_strx < st->strsize) {
            bestv = nl[i].n_value; best = strs + nl[i].n_strx;
        }
    }
    if (best) *off = vm - bestv;
    return best;
}

/* ------------------------------------------------------------------ */
/* Дамп (macload --dump)                                               */
/* ------------------------------------------------------------------ */

static void dump_rebase(macho_image *img, uint64_t slot, uint64_t target, uint8_t high8, void *ctx)
{
    (void)img; (void)high8;
    int *n = ctx;
    if ((*n)++ < 16)
        printf("  rebase  0x%llx -> 0x%llx\n", (unsigned long long)slot, (unsigned long long)target);
}

static const char *ord_name(macho_image *img, int ord)
{
    if (ord > 0 && ord <= img->ndylibs) {
        const char *s = strrchr(img->dylibs[ord - 1], '/');
        return s ? s + 1 : img->dylibs[ord - 1];
    }
    return ord == 0 ? "(сам)" : ord == -1 ? "(программа)" : "(любая)";
}

static void dump_bind(macho_image *img, uint64_t slot, const char *sym, int64_t addend, int ord, int kind,
                      int weak_import, void *ctx)
{
    (void)ctx;
    const char *mark = "";
    if (kind != BIND_WEAK && strcmp(sym, "dyld_stub_binder") && !dyld_lookup(img, ord, sym))
        mark = weak_import ? "   [слабый, нет — будет NULL]" : "   [НЕ РЕАЛИЗОВАНО]";
    printf("  %-6s  0x%llx -> %-28s %-24s%s%s\n",
           kind == BIND_LAZY ? "lazy" : kind == BIND_WEAK ? "weak" : "bind",
           (unsigned long long)slot, sym, ord_name(img, ord), addend ? " +addend" : "", mark);
}

void macho_dump(macho_image *img)
{
    const struct mach_header_64 *h = img->hdr;
    printf("Mach-O x86_64, %s, ncmds=%u, flags=0x%x%s\n",
           h->filetype == MH_EXECUTE ? "программа" : h->filetype == MH_DYLIB ? "библиотека" : "модуль",
           h->ncmds, h->flags, (h->flags & MH_PIE) ? " (PIE)" : "");
    if (img->install_name) printf("Имя библиотеки: %s\n", img->install_name);
    for (int i = 0; i < img->nrpaths; i++) printf("rpath: %s\n", img->rpaths[i]);

    printf("\nLoad commands:\n");
    const uint8_t *p = (const uint8_t *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *lc = (const void *)p;
        printf("  %2u  %-24s size=%u\n", i, lc_name(lc->cmd), lc->cmdsize);
        p += lc->cmdsize;
    }

    printf("\nСегменты:\n");
    for (int i = 0; i < img->nsegs; i++) {
        macho_seg *s = &img->segs[i];
        printf("  %-16s vm=0x%09llx size=0x%llx prot=%c%c%c\n", s->name,
               (unsigned long long)s->vmaddr, (unsigned long long)s->vmsize,
               s->initprot & 1 ? 'r' : '-', s->initprot & 2 ? 'w' : '-', s->initprot & 4 ? 'x' : '-');
        for (uint32_t j = 0; j < s->nsects; j++)
            printf("      %-16.16s addr=0x%llx size=0x%llx type=0x%x\n", s->sects[j].sectname,
                   (unsigned long long)s->sects[j].addr, (unsigned long long)s->sects[j].size,
                   s->sects[j].flags & SECTION_TYPE);
    }

    printf("\nБиблиотеки:\n");
    for (int i = 0; i < img->ndylibs; i++) {
        const char *where;
        char buf[1200];
        if (img->dep_hle[i]) where = "наша libSystem";
        else if (img->deps[i]) { char *u = w_to_u8(img->deps[i]->path_w); snprintf(buf, sizeof buf, "%s", u); free(u); where = buf; }
        else where = img->dylib_cmd[i] == LC_LOAD_WEAK_DYLIB ? "не найдена (слабая — допустимо)" : "НЕ НАЙДЕНА";
        printf("  %d  %s%s\n      -> %s\n", i + 1, img->dylibs[i],
               img->dylib_cmd[i] == LC_LOAD_WEAK_DYLIB ? " (weak)" : img->dylib_cmd[i] == LC_REEXPORT_DYLIB ? " (reexport)" : "",
               where);
    }
    if (img->has_main) printf("\nТочка входа: fileoff 0x%llx\n", (unsigned long long)img->entryoff);

    printf("\nФиксапы (%s):\n", img->chained ? "chained" : "dyld info");
    int nreb = 0;
    fixup_ops ops = { dump_rebase, dump_bind, &nreb };
    if (img->base || macho_map(img) == 0) {
        walk_fixups(img, &ops);
        if (nreb > 16) printf("  ... и ещё %d rebase\n", nreb - 16);
        printf("  всего rebase: %d\n", nreb);
    }
}
