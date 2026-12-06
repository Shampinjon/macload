/*
 * sysutils — набор небольших системных команд macOS для песочницы vdk.
 * Одна программа, ведёт себя по имени вызова (как busybox): xcode-select, arch,
 * caffeinate, system_profiler, plutil, open. Встроена в vdk.exe и ставится в /usr/bin.
 *
 * Что здесь честно не умеет: бинарные plist (bplist), настоящая установка
 * Command Line Tools / Xcode (их выпускает только Apple).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
int system(const char *);

int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);

static const char *base(const char *p)
{
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}

static void sysget(const char *name, char *out, size_t cap)
{
    size_t n = cap;
    out[0] = 0;
    if (sysctlbyname(name, out, &n, NULL, 0) < 0) out[0] = 0;
}

/* ---------------------------- xcode-select ---------------------------- */

#define CLT "/Library/Developer/CommandLineTools"
#define SDK CLT "/SDKs/MacOSX.sdk"

/* компилятор из любого источника: Command Line Tools, MacPorts (clang-mp-18, gcc-mp-14), /usr/bin */
static int has_compiler_in(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while ((e = readdir(d))) {
        const char *n = e->d_name;
        if (!strncmp(n, "clang", 5) || !strncmp(n, "gcc", 3) || !strcmp(n, "cc")) { found = 1; break; }
    }
    closedir(d);
    return found;
}

static int clt_present(void)
{
    return access(CLT "/usr/bin/clang", X_OK) == 0 || has_compiler_in("/usr/bin") ||
           has_compiler_in("/opt/local/bin") || has_compiler_in("/usr/local/bin");
}

/* xcode-select --install: ставим из MacPorts то, что входит в Command Line Tools и доступно нам */
static int port_present(const char *port)
{
    char p[300];
    snprintf(p, sizeof p, "/opt/local/var/vdk/%s.contents", port);
    return access(p, F_OK) == 0;
}

static void write_wrapper(const char *name, const char *target)
{
    char p[300];
    snprintf(p, sizeof p, "/opt/local/bin/%s", name);
    if (access(p, F_OK) == 0) return;                 /* настоящий файл не трогаем */
    char t[300];
    snprintf(t, sizeof t, "/opt/local/bin/%s", target);
    if (access(t, X_OK) != 0) return;
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "#!/bin/sh\nexec %s \"$@\"\n", target);
    fclose(f);
    chmod(p, 0755);
}

static int install_tools(void)
{
    static const char *const ports[] = { "clang-18", "gmake", "cctools", "ld64", "git", "gawk" };
    const char *vdk = getenv("VDK_EXE");
    if (!vdk || !*vdk) vdk = "vdk";
    int todo = 0, rc = 0;
    for (int i = 0; i < 6; i++) if (!port_present(ports[i])) todo++;
    if (!todo) {
        fprintf(stderr, "xcode-select: error: command line tools are already installed, use \"Software Update\" in System Settings to install updates\n");
        return 1;
    }
    printf("xcode-select: installing command line developer tools (MacPorts packages: compiler, make, linker, git)\n");
    fflush(stdout);
    for (int i = 0; i < 6; i++) {
        if (port_present(ports[i])) continue;
        char cmd[600];
        snprintf(cmd, sizeof cmd, "\"%s\" install %s", vdk, ports[i]);
        if (system(cmd) != 0) { fprintf(stderr, "xcode-select: could not install %s\n", ports[i]); rc = 1; }
    }
    /* привычные имена из CLT */
    write_wrapper("make", "gmake");
    write_wrapper("cc", "clang-mp-18");
    write_wrapper("clang", "clang-mp-18");
    write_wrapper("clang++", "clang++-mp-18");
    write_wrapper("gcc", "clang-mp-18");
    write_wrapper("g++", "clang++-mp-18");
    puts(rc ? "xcode-select: some tools were not installed" : "xcode-select: tools installed");
    puts("xcode-select: note: Apple's SDK (system headers) cannot be installed; compiling programs that need it may fail");
    return rc;
}

static int cmd_xcode_select(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-p") || !strcmp(a, "--print-path")) {
            if (!clt_present()) {
                fprintf(stderr, "xcode-select: error: unable to get active developer directory, use `sudo xcode-select --switch path/to/Xcode.app` to set one (or see `man xcode-select`)\n");
                return 2;
            }
            puts(access(CLT "/usr/bin/clang", X_OK) == 0 ? CLT : has_compiler_in("/usr/bin") ? "/usr" : "/opt/local");
            return 0;
        }
        if (!strcmp(a, "-v") || !strcmp(a, "--version")) { puts("xcode-select version 2416."); return 0; }
        if (!strcmp(a, "--install") || !strcmp(a, "-i")) return install_tools();
        if (!strcmp(a, "-s") || !strcmp(a, "--switch") || !strcmp(a, "-r") || !strcmp(a, "--reset")) {
            fprintf(stderr, "xcode-select: error: changing the developer directory is not supported in vdk\n");
            return 1;
        }
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            puts("Usage: xcode-select [-h|--help] [-s|--switch <path>] [-p|--print-path]\n"
                 "                    [-r|--reset] [--install] [-v|--version]");
            return 0;
        }
        fprintf(stderr, "xcode-select: error: invalid argument '%s'\n", a);
        return 64;
    }
    puts("Usage: xcode-select [-h|--help] [-s|--switch <path>] [-p|--print-path]\n"
         "                    [-r|--reset] [--install] [-v|--version]");
    return 0;
}

/* ------------------------------- прочее ------------------------------- */

/* Инструменты разработчика: у MacPorts ld/ar/ranlib/... — скрипты, которые зовут `xcrun <имя>` и ждут
 * настоящих инструментов Xcode. Их у нас нет, поэтому xcrun подставляет LLVM-аналоги из clang-18
 * (ld64.lld, llvm-ar...). Иначе xcrun находил бы по PATH тот же скрипт, и процессы плодились бесконечно. */
static const char *const tool_map[][2] = {
    { "ld", "ld64.lld" }, { "ld-classic", "ld64.lld" }, { "ld-xcode", "ld64.lld" }, { "ar", "llvm-ar" },
    { "ranlib", "llvm-ranlib" }, { "libtool", "llvm-libtool-darwin" }, { "lipo", "llvm-lipo" },
    { "nm", "llvm-nm" }, { "otool", "llvm-otool" }, { "strip", "llvm-strip" }, { "strings", "llvm-strings" },
    { "size", "llvm-size" }, { "objdump", "llvm-objdump" }, { "install_name_tool", "llvm-install-name-tool" },
    { "dsymutil", "dsymutil" }, { "clang", "clang" }, { "clang++", "clang++" }, { NULL, NULL }
};

static int find_llvm_tool(const char *name, char *out, size_t cap)
{
    const char *real = NULL;
    for (int i = 0; tool_map[i][0]; i++) if (!strcmp(tool_map[i][0], name)) real = tool_map[i][1];
    if (!real) return 0;
    DIR *d = opendir("/opt/local/libexec");
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d))) {
        if (strncmp(e->d_name, "llvm-", 5)) continue;
        snprintf(out, cap, "/opt/local/libexec/%s/bin/%s", e->d_name, real);
        if (access(out, X_OK) == 0) found = 1;
    }
    closedir(d);
    return found;
}

static int cmd_xcrun(int argc, char **argv)
{
    int i = 1;
    /* защита от бесконечной цепочки xcrun -> скрипт -> xcrun */
    int depth = getenv("VDK_XCRUN_DEPTH") ? atoi(getenv("VDK_XCRUN_DEPTH")) : 0;
    while (i < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "--show-sdk-path") || !strcmp(argv[i], "-show-sdk-path")) { puts(SDK); return 0; }
        if (!strcmp(argv[i], "--show-sdk-version") || !strcmp(argv[i], "-show-sdk-version")) { puts("26.0"); return 0; }
        if (!strcmp(argv[i], "--find") || !strcmp(argv[i], "-find") || !strcmp(argv[i], "-f")) {
            if (i + 1 >= argc) return 1;
            const char *nm = argv[i + 1], *path = getenv("PATH");
            char buf[1024];
            if (find_llvm_tool(nm, buf, sizeof buf)) { puts(buf); return 0; }
            while (path && *path) {
                size_t l = strcspn(path, ":");
                snprintf(buf, sizeof buf, "%.*s/%s", (int)l, path, nm);
                if (access(buf, X_OK) == 0) { puts(buf); return 0; }
                path += l + (path[l] == ':');
            }
            fprintf(stderr, "xcrun: error: unable to find utility \"%s\", not a developer tool or in PATH\n", nm);
            return 1;
        }
        if (!strcmp(argv[i], "--sdk") || !strcmp(argv[i], "-sdk") || !strcmp(argv[i], "--toolchain") || !strcmp(argv[i], "-toolchain")) i++;
        i++;
    }
    if (i >= argc) { fprintf(stderr, "xcrun: error: missing command\n"); return 64; }
    if (depth >= 3) {
        fprintf(stderr, "xcrun: error: unable to find utility \"%s\" (цикл: инструмент ссылается на xcrun)\n", argv[i]);
        return 1;
    }
    char dp[16];
    snprintf(dp, sizeof dp, "%d", depth + 1);
    setenv("VDK_XCRUN_DEPTH", dp, 1);
    if (access(SDK, F_OK) == 0) setenv("SDKROOT", SDK, 0);        /* clang ищет заголовки и libSystem здесь */
    char tool[1024];
    if (!strchr(argv[i], '/') && find_llvm_tool(argv[i], tool, sizeof tool)) {
        argv[i] = tool;
        execv(tool, argv + i);
    } else execvp(argv[i], argv + i);
    fprintf(stderr, "xcrun: error: unable to find utility \"%s\", not a developer tool or in PATH\n", argv[i]);
    return 1;
}

static int cmd_arch(int argc, char **argv)
{
    if (argc == 1) { puts("i386"); return 0; }
    /* arch -x86_64 prog args... — наша единственная архитектура */
    if (!strcmp(argv[1], "-x86_64") || !strcmp(argv[1], "-i386")) {
        if (argc == 2) { fprintf(stderr, "arch: no command specified\n"); return 1; }
        execvp(argv[2], argv + 2);
        fprintf(stderr, "arch: %s: not found\n", argv[2]);
        return 127;
    }
    fprintf(stderr, "arch: Unknown architecture: %s\n", argv[1] + (argv[1][0] == '-'));
    return 1;
}

static int cmd_caffeinate(int argc, char **argv)
{
    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "-w") || !strcmp(argv[i], "-u")) i++;
        i++;
    }
    if (i < argc) { execvp(argv[i], argv + i); return 127; }
    return 0;      /* без команды ждали бы вечно; в песочнице сна не бывает */
}

static int cmd_open(int argc, char **argv)
{
    (void)argc; (void)argv;
    fprintf(stderr, "open: no graphical session in vdk, cannot open anything\n");
    return 1;
}

static int cmd_system_profiler(int argc, char **argv)
{
    char ver[64], build[64], model[64], kv[256];
    sysget("kern.osproductversion", ver, sizeof ver);
    sysget("kern.osversion", build, sizeof build);
    sysget("hw.model", model, sizeof model);
    sysget("kern.version", kv, sizeof kv);
    int hw = 0, sw = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "SPHardwareDataType")) hw = 1;
        else if (!strcmp(argv[i], "SPSoftwareDataType")) sw = 1;
    }
    if (argc == 1) hw = sw = 1;
    puts("Hardware:\n");
    if (hw) {
        puts("    Hardware Overview:\n");
        printf("      Model Name: Mac mini\n      Model Identifier: %s\n      Processor Name: Quad-Core Intel Core i3\n"
               "      Processor Speed: 3.6 GHz\n      Number of Processors: 1\n      Total Number of Cores: 4\n"
               "      Memory: 8 GB\n      Serial Number (system): VDK000000000\n", model);
    }
    if (sw) {
        puts("\nSoftware:\n");
        printf("    System Software Overview:\n\n      System Version: macOS %s (%s)\n      Kernel Version: Darwin 25.0.0\n"
               "      Boot Volume: Macintosh HD\n      Boot Mode: Normal\n", ver, build);
    }
    return hw || sw ? 0 : 1;
}

/* ------------------------------- plutil ------------------------------- */

enum { P_DICT, P_ARRAY, P_STR, P_INT, P_REAL, P_TRUE, P_FALSE, P_DATA, P_DATE };
typedef struct pn {
    int type;
    char *s;                    /* строка / число / данные / дата — как текст */
    struct pn **kids;           /* значения (для dict — пары ключ/значение: kids[2i], kids[2i+1] с типом P_STR у ключа) */
    int n, cap;
} pn;

static pn *pn_new(int type) { pn *p = calloc(1, sizeof *p); p->type = type; return p; }
static void pn_add(pn *p, pn *k)
{
    if (p->n == p->cap) { p->cap = p->cap ? p->cap * 2 : 8; p->kids = realloc(p->kids, (size_t)p->cap * sizeof *p->kids); }
    p->kids[p->n++] = k;
}

static const char *g_src, *g_p;
static const char *g_err;

static void skip_ws(void) { while (*g_p == ' ' || *g_p == '\t' || *g_p == '\n' || *g_p == '\r') g_p++; }

/* пропустить <?...?>, <!...>, <!-- --> */
static void skip_misc(void)
{
    for (;;) {
        skip_ws();
        if (!strncmp(g_p, "<?", 2)) { const char *e = strstr(g_p, "?>"); if (!e) { g_err = "unterminated <?"; return; } g_p = e + 2; }
        else if (!strncmp(g_p, "<!--", 4)) { const char *e = strstr(g_p, "-->"); if (!e) { g_err = "unterminated comment"; return; } g_p = e + 3; }
        else if (!strncmp(g_p, "<!", 2)) {
            int depth = 0;
            while (*g_p) { if (*g_p == '<') depth++; else if (*g_p == '>' && --depth == 0) { g_p++; break; } g_p++; }
        }
        else return;
    }
}

static char *unesc(const char *s, size_t n)
{
    char *o = malloc(n + 1), *q = o;
    for (size_t i = 0; i < n; ) {
        if (s[i] == '&') {
            if (!strncmp(s + i, "&lt;", 4)) { *q++ = '<'; i += 4; }
            else if (!strncmp(s + i, "&gt;", 4)) { *q++ = '>'; i += 4; }
            else if (!strncmp(s + i, "&amp;", 5)) { *q++ = '&'; i += 5; }
            else if (!strncmp(s + i, "&quot;", 6)) { *q++ = '"'; i += 6; }
            else if (!strncmp(s + i, "&apos;", 6)) { *q++ = '\''; i += 6; }
            else *q++ = s[i++];
        } else *q++ = s[i++];
    }
    *q = 0;
    return o;
}

/* читает <tag>, возвращает 1, если открывающий; name в buf; selfclose=1 для <tag/> */
static int read_tag(char *name, int *closing, int *selfclose)
{
    skip_misc();
    if (g_err) return 0;
    if (*g_p != '<') { g_err = "expected tag"; return 0; }
    g_p++;
    *closing = 0; *selfclose = 0;
    if (*g_p == '/') { *closing = 1; g_p++; }
    int i = 0;
    while (*g_p && *g_p != '>' && *g_p != '/' && *g_p != ' ' && i < 31) name[i++] = *g_p++;
    name[i] = 0;
    while (*g_p && *g_p != '>') { if (*g_p == '/' && g_p[1] == '>') *selfclose = 1; g_p++; }
    if (*g_p != '>') { g_err = "unterminated tag"; return 0; }
    g_p++;
    return 1;
}

static char *read_text_until_close(const char *name)
{
    const char *e = g_p;
    while (*e && !(e[0] == '<' && e[1] == '/')) e++;
    char *t = unesc(g_p, (size_t)(e - g_p));
    g_p = e;
    char nm[32]; int cl, sc;
    if (!read_tag(nm, &cl, &sc) || !cl || strcmp(nm, name)) { if (!g_err) g_err = "mismatched closing tag"; free(t); return NULL; }
    return t;
}

static pn *parse_value(void)
{
    char nm[32]; int cl, sc;
    if (!read_tag(nm, &cl, &sc)) return NULL;
    if (cl) { g_err = "unexpected closing tag"; return NULL; }
    if (!strcmp(nm, "true")) return pn_new(P_TRUE);
    if (!strcmp(nm, "false")) return pn_new(P_FALSE);
    if (!strcmp(nm, "dict") || !strcmp(nm, "array")) {
        pn *p = pn_new(nm[0] == 'd' ? P_DICT : P_ARRAY);
        if (sc) return p;
        for (;;) {
            skip_misc();
            if (g_err) return NULL;
            if (g_p[0] == '<' && g_p[1] == '/') {
                read_tag(nm, &cl, &sc);
                return p;
            }
            if (p->type == P_DICT) {
                char kn[32]; int kc, ks;
                if (!read_tag(kn, &kc, &ks) || kc || strcmp(kn, "key")) { if (!g_err) g_err = "expected <key>"; return NULL; }
                pn *k = pn_new(P_STR);
                k->s = ks ? strdup("") : read_text_until_close("key");
                if (!k->s) return NULL;
                pn_add(p, k);
            }
            pn *v = parse_value();
            if (!v) return NULL;
            pn_add(p, v);
        }
    }
    int type = !strcmp(nm, "string") ? P_STR : !strcmp(nm, "integer") ? P_INT : !strcmp(nm, "real") ? P_REAL :
               !strcmp(nm, "data") ? P_DATA : !strcmp(nm, "date") ? P_DATE : -1;
    if (type < 0) { g_err = "unknown element"; return NULL; }
    pn *p = pn_new(type);
    p->s = sc ? strdup("") : read_text_until_close(nm);
    return p->s ? p : NULL;
}

static pn *parse_plist(const char *text)
{
    g_src = g_p = text; g_err = NULL;
    skip_misc();
    char nm[32]; int cl, sc;
    if (g_err || !read_tag(nm, &cl, &sc) || cl || strcmp(nm, "plist")) { if (!g_err) g_err = "not a <plist>"; return NULL; }
    pn *v = parse_value();
    return v;
}

static void xesc(FILE *f, const char *s)
{
    for (; *s; s++) {
        if (*s == '<') fputs("&lt;", f); else if (*s == '>') fputs("&gt;", f);
        else if (*s == '&') fputs("&amp;", f); else fputc(*s, f);
    }
}

static void tabs(FILE *f, int d) { while (d-- > 0) fputc('\t', f); }

static void write_xml(FILE *f, pn *p, int d)
{
    tabs(f, d);
    switch (p->type) {
    case P_TRUE: fputs("<true/>\n", f); break;
    case P_FALSE: fputs("<false/>\n", f); break;
    case P_STR: case P_INT: case P_REAL: case P_DATA: case P_DATE: {
        const char *t = p->type == P_STR ? "string" : p->type == P_INT ? "integer" : p->type == P_REAL ? "real" :
                        p->type == P_DATA ? "data" : "date";
        fprintf(f, "<%s>", t); xesc(f, p->s); fprintf(f, "</%s>\n", t);
        break; }
    case P_ARRAY:
        if (!p->n) { fputs("<array/>\n", f); break; }
        fputs("<array>\n", f);
        for (int i = 0; i < p->n; i++) write_xml(f, p->kids[i], d + 1);
        tabs(f, d); fputs("</array>\n", f);
        break;
    case P_DICT:
        if (!p->n) { fputs("<dict/>\n", f); break; }
        fputs("<dict>\n", f);
        for (int i = 0; i + 1 < p->n; i += 2) {
            tabs(f, d + 1); fputs("<key>", f); xesc(f, p->kids[i]->s); fputs("</key>\n", f);
            write_xml(f, p->kids[i + 1], d + 1);
        }
        tabs(f, d); fputs("</dict>\n", f);
        break;
    }
}

static void write_doc(FILE *f, pn *root)
{
    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
          "<plist version=\"1.0\">\n", f);
    write_xml(f, root, 0);
    fputs("</plist>\n", f);
}

static void print_pn(pn *p, int d)
{
    switch (p->type) {
    case P_TRUE: fputs("true", stdout); break;
    case P_FALSE: fputs("false", stdout); break;
    case P_INT: case P_REAL: fputs(p->s, stdout); break;
    case P_STR: case P_DATA: case P_DATE: printf("\"%s\"", p->s); break;
    case P_ARRAY:
        if (!p->n) { fputs("[\n]", stdout); break; }
        puts("[");
        for (int i = 0; i < p->n; i++) { printf("%*s%d => ", d * 2 + 2, "", i); print_pn(p->kids[i], d + 1); puts(""); }
        printf("%*s]", d * 2, "");
        break;
    case P_DICT:
        if (!p->n) { fputs("{\n}", stdout); break; }
        puts("{");
        for (int i = 0; i + 1 < p->n; i += 2) { printf("%*s\"%s\" => ", d * 2 + 2, "", p->kids[i]->s); print_pn(p->kids[i + 1], d + 1); puts(""); }
        printf("%*s}", d * 2, "");
        break;
    }
}

static char *read_file(const char *path)
{
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap + 1);
    size_t r;
    while ((r = fread(b + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap) { cap *= 2; b = realloc(b, cap + 1); }
    }
    b[n] = 0;
    if (f != stdin) fclose(f);
    return b;
}

/* путь ключей "a.b.0.c": узел и его родитель/позиция (для replace/insert/remove) */
static pn *walk(pn *root, const char *path, pn **parent, int *idx, char **lastkey)
{
    char *pp = strdup(path), *tok = pp;
    pn *cur = root;
    *parent = NULL; *idx = -1; *lastkey = NULL;
    for (;;) {
        char *dot = strchr(tok, '.');
        if (dot) *dot = 0;
        int last = !dot;
        pn *next = NULL;
        int ni = -1;
        if (cur->type == P_DICT) {
            for (int i = 0; i + 1 < cur->n; i += 2) if (!strcmp(cur->kids[i]->s, tok)) { next = cur->kids[i + 1]; ni = i + 1; break; }
        } else if (cur->type == P_ARRAY && *tok >= '0' && *tok <= '9') {
            int k = atoi(tok);
            if (k < cur->n) { next = cur->kids[k]; ni = k; }
        } else { free(pp); return NULL; }
        if (last) { *parent = cur; *idx = ni; *lastkey = strdup(tok); free(pp); return next; }
        if (!next) { free(pp); return NULL; }
        cur = next;
        tok = dot + 1;
    }
}

static int plutil_usage(void)
{
    fprintf(stderr, "Usage: plutil [command_option] [other_options] file...\n"
        "  -lint  -p  -type keypath  -extract keypath xml1  -convert xml1  -replace|-insert keypath -type value  -remove keypath\n"
        "  -o file  -s  --\n");
    return 1;
}

static int cmd_plutil(int argc, char **argv)
{
    const char *mode = NULL, *keypath = NULL, *out = NULL, *vtype = NULL, *val = NULL;
    int silent = 0, i = 1, nfiles = 0;
    const char *files[64];
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-lint") || !strcmp(a, "-p") || !strcmp(a, "-help")) mode = a + 1;
        else if (!strcmp(a, "-s")) silent = 1;
        else if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-convert") && i + 1 < argc) { mode = "convert"; i++; if (strcmp(argv[i], "xml1")) { fprintf(stderr, "plutil: only the xml1 format is supported\n"); return 1; } }
        else if (!strcmp(a, "-type") && i + 1 < argc && !mode) { mode = "type"; keypath = argv[++i]; }
        else if (!strcmp(a, "-extract") && i + 2 < argc) { mode = "extract"; keypath = argv[++i]; i++; }
        else if (!strcmp(a, "-remove") && i + 1 < argc) { mode = "remove"; keypath = argv[++i]; }
        else if ((!strcmp(a, "-replace") || !strcmp(a, "-insert")) && i + 2 < argc) {
            mode = a + 1; keypath = argv[++i]; vtype = argv[++i];
            if (strcmp(vtype, "-dictionary") && strcmp(vtype, "-array")) { if (i + 1 >= argc) return plutil_usage(); val = argv[++i]; }
        }
        else if (!strcmp(a, "--")) { for (i++; i < argc && nfiles < 64; i++) files[nfiles++] = argv[i]; break; }
        else if (a[0] == '-' && a[1]) { fprintf(stderr, "plutil: unrecognized option: %s\n", a); return plutil_usage(); }
        else if (nfiles < 64) files[nfiles++] = a;
    }
    if (!mode || !strcmp(mode, "help") || !nfiles) return plutil_usage();
    int rc = 0;
    for (int fi = 0; fi < nfiles; fi++) {
        const char *fn = files[fi];
        char *text = read_file(fn);
        if (!text) { fprintf(stderr, "%s: file does not exist or is not readable or is not a regular file\n", fn); rc = 1; continue; }
        if (!strncmp(text, "bplist", 6)) { fprintf(stderr, "%s: binary property lists are not supported by vdk plutil\n", fn); rc = 1; continue; }
        pn *root = parse_plist(text);
        if (!root) { fprintf(stderr, "%s: Property List error: %s\n", fn, g_err ? g_err : "parse error"); rc = 1; continue; }
        if (!strcmp(mode, "lint")) { if (!silent) printf("%s: OK\n", fn); continue; }
        if (!strcmp(mode, "p")) { print_pn(root, 0); puts(""); continue; }
        if (!strcmp(mode, "convert")) {
            FILE *f = out ? (strcmp(out, "-") ? fopen(out, "wb") : stdout) : fopen(fn, "wb");
            if (!f) { fprintf(stderr, "%s: cannot write\n", out ? out : fn); rc = 1; continue; }
            write_doc(f, root);
            if (f != stdout) fclose(f);
            continue;
        }
        pn *par; int idx; char *lk;
        pn *node = walk(root, keypath, &par, &idx, &lk);
        if (!strcmp(mode, "type")) {
            if (!node) { fprintf(stderr, "%s: Could not extract value, error: No value at that key path or invalid key path: %s\n", fn, keypath); rc = 1; continue; }
            static const char *tn[] = { "dictionary", "array", "string", "integer", "float", "bool", "bool", "data", "date" };
            puts(tn[node->type]);
            continue;
        }
        if (!strcmp(mode, "extract")) {
            if (!node) { fprintf(stderr, "%s: Could not extract value, error: No value at that key path or invalid key path: %s\n", fn, keypath); rc = 1; continue; }
            FILE *f = out ? (strcmp(out, "-") ? fopen(out, "wb") : stdout) : stdout;
            if (!f) { rc = 1; continue; }
            write_doc(f, node);
            if (f != stdout) fclose(f);
            continue;
        }
        if (!strcmp(mode, "remove")) {
            if (!node) { fprintf(stderr, "%s: Could not remove value, error: No value at that key path or invalid key path: %s\n", fn, keypath); rc = 1; continue; }
            int from = par->type == P_DICT ? idx - 1 : idx, cnt = par->type == P_DICT ? 2 : 1;
            for (int k = from; k + cnt < par->n; k++) par->kids[k] = par->kids[k + cnt];
            par->n -= cnt;
        } else {   /* replace / insert */
            int ins = !strcmp(mode, "insert");
            pn *nv;
            if (!strcmp(vtype, "-string")) { nv = pn_new(P_STR); nv->s = strdup(val); }
            else if (!strcmp(vtype, "-integer")) { nv = pn_new(P_INT); nv->s = strdup(val); }
            else if (!strcmp(vtype, "-float")) { nv = pn_new(P_REAL); nv->s = strdup(val); }
            else if (!strcmp(vtype, "-bool")) nv = pn_new(!strcmp(val, "YES") || !strcmp(val, "true") || !strcmp(val, "1") ? P_TRUE : P_FALSE);
            else if (!strcmp(vtype, "-dictionary")) nv = pn_new(P_DICT);
            else if (!strcmp(vtype, "-array")) nv = pn_new(P_ARRAY);
            else if (!strcmp(vtype, "-xml")) {
                const char *sg = g_src, *pp = g_p;
                char *wrapped = malloc(strlen(val) + 64);
                sprintf(wrapped, "<plist>%s</plist>", val);
                nv = parse_plist(wrapped);
                (void)sg; (void)pp;
                if (!nv) { fprintf(stderr, "%s: invalid xml value\n", fn); rc = 1; continue; }
            }
            else { fprintf(stderr, "plutil: unsupported value type %s\n", vtype); rc = 1; continue; }
            if (ins && node) { fprintf(stderr, "%s: Value already exists at key path %s\n", fn, keypath); rc = 1; continue; }
            if (!ins && !node) { fprintf(stderr, "%s: No value at that key path or invalid key path: %s\n", fn, keypath); rc = 1; continue; }
            if (node) par->kids[idx] = nv;
            else if (par && par->type == P_DICT) {
                pn *k = pn_new(P_STR); k->s = lk;
                pn_add(par, k); pn_add(par, nv);
            } else if (par && par->type == P_ARRAY) pn_add(par, nv);
            else { fprintf(stderr, "%s: invalid key path: %s\n", fn, keypath); rc = 1; continue; }
        }
        FILE *f = out ? (strcmp(out, "-") ? fopen(out, "wb") : stdout) : fopen(fn, "wb");
        if (!f) { fprintf(stderr, "%s: cannot write\n", fn); rc = 1; continue; }
        write_doc(f, root);
        if (f != stdout) fclose(f);
    }
    return rc;
}

int main(int argc, char **argv)
{
    const char *n = base(argv[0]);
    if (!strcmp(n, "xcode-select")) return cmd_xcode_select(argc, argv);
    if (!strcmp(n, "xcrun")) return cmd_xcrun(argc, argv);
    if (!strcmp(n, "arch")) return cmd_arch(argc, argv);
    if (!strcmp(n, "caffeinate")) return cmd_caffeinate(argc, argv);
    if (!strcmp(n, "open")) return cmd_open(argc, argv);
    if (!strcmp(n, "system_profiler")) return cmd_system_profiler(argc, argv);
    if (!strcmp(n, "plutil")) return cmd_plutil(argc, argv);
    fprintf(stderr, "sysutils: unknown command '%s'\n", n);
    return 127;
}
