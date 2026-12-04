/*
 * getopt.c — getopt, getopt_long, getopt_long_only как в libc macOS.
 *
 * getopt — BSD: без перестановки, сообщения «illegal option -- x»,
 * повторный разбор через optreset = 1 (или optind = 0/1).
 * getopt_long — с перестановкой аргументов, как GNU/BSD; '+' в начале
 * строки опций или POSIXLY_CORRECT её выключают, '-' — «по порядку».
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

static char *g_optarg;
static int g_optind = 1, g_opterr = 1, g_optopt = '?', g_optreset;
static const char *g_place = "";
static int g_first, g_last;        /* отложенные не-опции [first, last) */
static int g_last_argc;
static char *const *g_last_argv;

typedef struct { const char *name; int has_arg; int *flag; int val; } mac_option;

const char *libsys_progname(void);

static void err(const char *fmt, const char *a, int c)
{
    if (!g_opterr) return;
    fprintf(stderr, "%s: ", libsys_progname());
    if (a) fprintf(stderr, fmt, a); else fprintf(stderr, fmt, c);
    fputc('\n', stderr);
    fflush(stderr);
}

/* ---------- getopt (BSD) ---------- */

SYSV static int m_getopt(int argc, char *const *argv, const char *ostr)
{
    const char *oli;
    if (g_optind == 0) g_optind = 1, g_optreset = 1;
    if (g_optreset || !*g_place) {
        g_optreset = 0;
        if (g_optind >= argc || argv[g_optind][0] != '-') { g_place = ""; return -1; }
        g_place = argv[g_optind] + 1;
        g_optopt = (unsigned char)*g_place++;
        if (g_optopt == '-' && *g_place == 0) { g_optind++; g_place = ""; return -1; }   /* "--" */
        if (g_optopt == 0) {                                                            /* "-" */
            g_place = "";
            if (!strchr(ostr, '-')) return -1;
            g_optopt = '-';
        }
    } else g_optopt = (unsigned char)*g_place++;

    if (g_optopt == ':' || !(oli = strchr(ostr, g_optopt))) {
        if (!*g_place) g_optind++;
        if (*ostr != ':') err("illegal option -- %c", NULL, g_optopt);
        return '?';
    }
    if (oli[1] != ':') {
        g_optarg = NULL;
        if (!*g_place) g_optind++;
    } else {
        if (*g_place) g_optarg = (char *)g_place;
        else if (oli[2] == ':') g_optarg = NULL;                /* необязательный аргумент */
        else if (argc > ++g_optind) g_optarg = argv[g_optind];
        else {
            g_place = "";
            if (*ostr == ':') return ':';
            err("option requires an argument -- %c", NULL, g_optopt);
            return '?';
        }
        g_place = "";
        g_optind++;
    }
    return g_optopt;
}

/* ---------- getopt_long ---------- */

static int is_opt(const char *a) { return a[0] == '-' && a[1]; }

/* [first, last) — не-опции, [last, optind) — опции: меняем блоки местами */
static void exchange(char **argv)
{
    int n1 = g_last - g_first, n2 = g_optind - g_last;
    char **tmp = malloc((size_t)(n1 + n2) * sizeof *tmp);
    if (!tmp) return;
    memcpy(tmp, argv + g_last, (size_t)n2 * sizeof *tmp);
    memcpy(tmp + n2, argv + g_first, (size_t)n1 * sizeof *tmp);
    memcpy(argv + g_first, tmp, (size_t)(n1 + n2) * sizeof *tmp);
    free(tmp);
    g_first += n2;
    g_last = g_optind;
}

static int parse_long(int argc, char **argv, const char *ostr, const mac_option *lo, int *idx,
                      const char *name, int dashes)
{
    const char *eq = strchr(name, '=');
    size_t len = eq ? (size_t)(eq - name) : strlen(name);
    int match = -1, ambig = 0;
    for (int i = 0; lo[i].name; i++) {
        if (strncmp(lo[i].name, name, len)) continue;
        if (strlen(lo[i].name) == len) { match = i; ambig = 0; break; }       /* точное совпадение */
        if (match < 0) match = i;
        else if (lo[i].has_arg != lo[match].has_arg || lo[i].flag != lo[match].flag || lo[i].val != lo[match].val)
            ambig = 1;
    }
    const char *pre = dashes == 2 ? "--" : "-";
    if (match < 0) return -2;                                   /* не длинная опция */
    g_optind++;
    g_place = "";
    if (ambig) {
        char b[256];
        snprintf(b, sizeof b, "%s%.*s", pre, (int)len, name);
        err("option `%s' is ambiguous", b, 0);
        g_optopt = 0;
        return '?';
    }
    const mac_option *o = &lo[match];
    g_optarg = NULL;
    if (eq) {
        if (o->has_arg == 0) {
            char b[256];
            snprintf(b, sizeof b, "%s%s", pre, o->name);
            err("option `%s' doesn't allow an argument", b, 0);
            g_optopt = o->flag ? 0 : o->val;
            return '?';
        }
        g_optarg = (char *)eq + 1;
    } else if (o->has_arg == 1) {
        if (g_optind < argc) g_optarg = argv[g_optind++];
        else {
            char b[256];
            snprintf(b, sizeof b, "%s%s", pre, o->name);
            err("option `%s' requires an argument", b, 0);
            g_optopt = o->flag ? 0 : o->val;
            return *ostr == ':' ? ':' : '?';
        }
    }
    if (idx) *idx = match;
    if (o->flag) { *o->flag = o->val; return 0; }
    return o->val;
}

static int getopt_internal(int argc, char **argv, const char *ostr, const mac_option *lo, int *idx, int long_only)
{
    int permute = 1, in_order = 0;
    if (*ostr == '+') { permute = 0; ostr++; }
    else if (*ostr == '-') { permute = 0; in_order = 1; ostr++; }
    else if (getenv("POSIXLY_CORRECT")) permute = 0;
    if (*ostr == ':') {}                                         /* ':' обрабатывается ниже */

    if (g_optind == 0 || g_optreset || argv != g_last_argv || argc != g_last_argc) {
        if (g_optind == 0) g_optind = 1;
        g_optreset = 0;
        g_place = "";
        g_first = g_last = g_optind;
        g_last_argv = argv;
        g_last_argc = argc;
    }
    g_optarg = NULL;
    if (!*g_place) {
        if (g_last > g_optind) g_last = g_optind;
        if (g_first > g_optind) g_first = g_optind;
        if (permute) {
            if (g_first != g_last && g_last != g_optind) exchange(argv);
            else if (g_last != g_optind) g_first = g_optind;
            while (g_optind < argc && !is_opt(argv[g_optind])) g_optind++;
            g_last = g_optind;
        }
        if (g_optind < argc && !strcmp(argv[g_optind], "--")) {
            g_optind++;
            if (g_first != g_last && g_last != g_optind) exchange(argv);
            else if (g_first == g_last) g_first = g_optind;
            g_last = argc;
            g_optind = argc;
        }
        if (g_optind >= argc) {
            if (g_first != g_last) g_optind = g_first;
            return -1;
        }
        if (!is_opt(argv[g_optind])) {
            if (in_order) { g_optarg = argv[g_optind++]; return 1; }
            return -1;
        }
        const char *a = argv[g_optind];
        if (lo && a[1] == '-') {                                 /* --длинная */
            int r = parse_long(argc, argv, ostr, lo, idx, a + 2, 2);
            if (r != -2) return r;
            err("unrecognized option `%s'", a, 0);
            g_optind++;
            g_optopt = 0;
            return '?';
        }
        if (lo && long_only && (a[2] || !strchr(ostr, a[1]))) {
            int r = parse_long(argc, argv, ostr, lo, idx, a + 1, 1);
            if (r != -2) return r;
        }
        g_place = a + 1;
    }
    /* короткая опция из g_place */
    const char *oli;
    g_optopt = (unsigned char)*g_place++;
    if (g_optopt == ':' || g_optopt == '-' || !(oli = strchr(ostr, g_optopt))) {
        if (!*g_place) g_optind++;
        if (*ostr != ':') err("illegal option -- %c", NULL, g_optopt);
        return '?';
    }
    if (oli[1] == ':') {
        if (*g_place) g_optarg = (char *)g_place;
        else if (oli[2] != ':') {
            if (++g_optind < argc) g_optarg = argv[g_optind];
            else {
                g_place = "";
                if (*ostr == ':') return ':';
                err("option requires an argument -- %c", NULL, g_optopt);
                return '?';
            }
        }
        g_place = "";
        g_optind++;
    } else if (!*g_place) g_optind++;
    return g_optopt;
}

SYSV static int m_getopt_long(int argc, char **argv, const char *ostr, const mac_option *lo, int *idx)
{
    return getopt_internal(argc, argv, ostr, lo, idx, 0);
}
SYSV static int m_getopt_long_only(int argc, char **argv, const char *ostr, const mac_option *lo, int *idx)
{
    return getopt_internal(argc, argv, ostr, lo, idx, 1);
}

#define F(n, f) { #n, (void *)(f) }
const struct shim_entry getopt_shims[] = {
    F(_getopt, m_getopt), F(_getopt_long, m_getopt_long), F(_getopt_long_only, m_getopt_long_only),
    F(_optarg, &g_optarg), F(_optind, &g_optind), F(_opterr, &g_opterr), F(_optopt, &g_optopt),
    F(_optreset, &g_optreset),
    { NULL, NULL }
};
