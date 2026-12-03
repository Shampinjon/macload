/*
 * regex.c — regcomp/regexec/regerror/regfree (POSIX BRE и ERE) и fnmatch.
 *
 * Свой движок с перебором (backtracking). POSIX требует самое длинное
 * совпадение из самых левых: перебираем варианты и запоминаем самое
 * длинное; на случай «взрывных» шаблонов перебор ограничен числом шагов
 * (тогда берётся лучшее найденное). Символы — байты (UTF-8 в скобках
 * [...] не разбирается на символы).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

/* Флаги и коды macOS */
#define REG_EXTENDED 1
#define REG_ICASE    2
#define REG_NOSUB    4
#define REG_NEWLINE  8
#define REG_NOTBOL   1
#define REG_NOTEOL   2
#define REG_STARTEND 4
enum { REG_OK, REG_NOMATCH, REG_BADPAT, REG_ECOLLATE, REG_ECTYPE, REG_EESCAPE, REG_ESUBREG,
       REG_EBRACK, REG_EPAREN, REG_EBRACE, REG_BADBR, REG_ERANGE, REG_ESPACE, REG_BADRPT };

typedef struct { int re_magic; int pad; size_t re_nsub; const char *re_endp; void *re_g; } mac_regex;
typedef struct { int64_t so, eo; } mac_regmatch;

enum { N_EMPTY, N_CHAR, N_ANY, N_SET, N_BOL, N_EOL, N_CAT, N_ALT, N_REP, N_GROUP, N_BREF,
       N_WORDB, N_NWORDB, N_WBEG, N_WEND };

typedef struct node {
    int type, c, min, max, group;
    uint8_t set[32];
    struct node *a, *b;
} node;

typedef struct {
    node **all; int nall, capall;
    node *root;
    int ngroups, cflags;
} prog;

/* ------------------------------------------------------------------ */
/* Разбор                                                              */
/* ------------------------------------------------------------------ */

typedef struct { const char *p, *end; prog *pr; int err, ere, ngroup; } parser;

static node *mk(parser *ps, int type)
{
    prog *pr = ps->pr;
    if (pr->nall == pr->capall) {
        pr->capall = pr->capall ? pr->capall * 2 : 32;
        pr->all = realloc(pr->all, pr->capall * sizeof(node *));
    }
    node *n = calloc(1, sizeof *n);
    n->type = type;
    pr->all[pr->nall++] = n;
    return n;
}
static node *mk2(parser *ps, int type, node *a, node *b) { node *n = mk(ps, type); n->a = a; n->b = b; return n; }

static void set_add(node *n, int c, int icase)
{
    c &= 0xFF;
    n->set[c >> 3] |= (uint8_t)(1 << (c & 7));
    if (icase && c < 128) {
        int o = (c >= 'a' && c <= 'z') ? c - 32 : (c >= 'A' && c <= 'Z') ? c + 32 : c;
        n->set[o >> 3] |= (uint8_t)(1 << (o & 7));
    }
}
static int set_has(const node *n, int c) { c &= 0xFF; return (n->set[c >> 3] >> (c & 7)) & 1; }

static int class_match(const char *name, size_t len, int c)
{
#define IS(s) (len == sizeof(s) - 1 && !memcmp(name, s, len))
    if (IS("alpha")) return (c | 32) >= 'a' && (c | 32) <= 'z';
    if (IS("digit")) return c >= '0' && c <= '9';
    if (IS("alnum")) return ((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9');
    if (IS("upper")) return c >= 'A' && c <= 'Z';
    if (IS("lower")) return c >= 'a' && c <= 'z';
    if (IS("space")) return c == ' ' || (c >= '\t' && c <= '\r');
    if (IS("blank")) return c == ' ' || c == '\t';
    if (IS("punct")) return c > 32 && c < 127 && !(((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9'));
    if (IS("print")) return c >= 32 && c < 127;
    if (IS("graph")) return c > 32 && c < 127;
    if (IS("cntrl")) return c < 32 || c == 127;
    if (IS("xdigit")) return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f');
    return -1;
#undef IS
}

static node *parse_bracket(parser *ps, int icase)
{
    node *n = mk(ps, N_SET);
    int neg = 0, first = 1;
    if (ps->p < ps->end && *ps->p == '^') { neg = 1; ps->p++; }
    for (;;) {
        if (ps->p >= ps->end) { ps->err = REG_EBRACK; return n; }
        int c = (unsigned char)*ps->p;
        if (c == ']' && !first) { ps->p++; break; }
        first = 0;
        if (c == '[' && ps->p + 1 < ps->end && (ps->p[1] == ':' || ps->p[1] == '=' || ps->p[1] == '.')) {
            char kind = ps->p[1];
            const char *s = ps->p + 2, *e = s;
            while (e + 1 < ps->end && !(e[0] == kind && e[1] == ']')) e++;
            if (e + 1 >= ps->end) { ps->err = REG_EBRACK; return n; }
            if (kind == ':') {
                if (class_match(s, (size_t)(e - s), 'a') < 0) { ps->err = REG_ECTYPE; return n; }
                for (int k = 0; k < 256; k++) if (class_match(s, (size_t)(e - s), k) > 0) set_add(n, k, icase);
                ps->p = e + 2;
                continue;
            }
            if (e - s != 1) { ps->err = REG_ECOLLATE; return n; }
            c = (unsigned char)*s;              /* [=c=] и [.c.] — один символ */
            ps->p = e + 2;
        } else ps->p++;
        if (ps->p + 1 < ps->end && *ps->p == '-' && ps->p[1] != ']') {
            int hi = (unsigned char)ps->p[1];
            ps->p += 2;
            if (hi == '[' && ps->p < ps->end && *ps->p == '.') {     /* [.x.] как конец диапазона */
                hi = (unsigned char)ps->p[1];
                ps->p += 3;
            }
            if (hi < c) { ps->err = REG_ERANGE; return n; }
            for (int k = c; k <= hi; k++) set_add(n, k, icase);
        } else set_add(n, c, icase);
    }
    if (neg) {
        for (int i = 0; i < 32; i++) n->set[i] = (uint8_t)~n->set[i];
        if (ps->pr->cflags & REG_NEWLINE) n->set['\n' >> 3] &= (uint8_t)~(1 << ('\n' & 7));
    }
    return n;
}

static node *parse_alt(parser *ps);

static node *char_node(parser *ps, int c)
{
    if (ps->pr->cflags & REG_ICASE) {
        node *n = mk(ps, N_SET);
        set_add(n, c, 1);
        return n;
    }
    node *n = mk(ps, N_CHAR);
    n->c = c & 0xFF;
    return n;
}

static node *escape_node(parser *ps, int c)
{
    node *n;
    switch (c) {
    case 'w': case 'W': case 's': case 'S': case 'd': case 'D': {
        n = mk(ps, N_SET);
        const char *cls = (c == 'w' || c == 'W') ? "alnum" : (c == 's' || c == 'S') ? "space" : "digit";
        for (int k = 0; k < 256; k++)
            if (class_match(cls, strlen(cls), k) > 0 || ((c == 'w' || c == 'W') && k == '_')) set_add(n, k, 0);
        if (c == 'W' || c == 'S' || c == 'D') for (int i = 0; i < 32; i++) n->set[i] = (uint8_t)~n->set[i];
        return n;
    }
    case '<': return mk(ps, N_WBEG);
    case '>': return mk(ps, N_WEND);
    case 'b': return mk(ps, N_WORDB);
    case 'B': return mk(ps, N_NWORDB);
    case 'n': return char_node(ps, '\n');
    case 't': return char_node(ps, '\t');
    default: return char_node(ps, c);
    }
}

/* atom; start — позиция в начале выражения (для BRE: '*' там литерал) */
static node *parse_atom(parser *ps, int start)
{
    const char *p = ps->p;
    int c = (unsigned char)*p;
    if (ps->ere) {
        switch (c) {
        case '(': {
            ps->p++;
            int g = ++ps->ngroup;
            node *in = parse_alt(ps);
            if (ps->p >= ps->end || *ps->p != ')') { ps->err = REG_EPAREN; return in; }
            ps->p++;
            node *n = mk(ps, N_GROUP); n->a = in; n->group = g;
            return n;
        }
        case '.': ps->p++; return mk(ps, N_ANY);
        case '[': ps->p++; return parse_bracket(ps, ps->pr->cflags & REG_ICASE);
        case '^': ps->p++; return mk(ps, N_BOL);
        case '$': ps->p++; return mk(ps, N_EOL);
        case '*': case '+': case '?':
            if (start) { ps->p++; return char_node(ps, c); }
            ps->err = REG_BADRPT; return NULL;
        case '{':
            if (start) { ps->p++; return char_node(ps, c); }
            ps->err = REG_BADRPT; return NULL;
        case '\\':
            if (p + 1 >= ps->end) { ps->err = REG_EESCAPE; return NULL; }
            ps->p += 2;
            if (p[1] >= '1' && p[1] <= '9') {
                node *n = mk(ps, N_BREF); n->group = p[1] - '0';
                if (n->group > ps->ngroup) ps->err = REG_ESUBREG;
                return n;
            }
            return escape_node(ps, (unsigned char)p[1]);
        default:
            ps->p++;
            return char_node(ps, c);
        }
    }
    /* BRE */
    switch (c) {
    case '\\': {
        if (p + 1 >= ps->end) { ps->err = REG_EESCAPE; return NULL; }
        int d = (unsigned char)p[1];
        ps->p += 2;
        if (d == '(') {
            int g = ++ps->ngroup;
            node *in = parse_alt(ps);
            if (ps->p + 1 >= ps->end || ps->p[0] != '\\' || ps->p[1] != ')') { ps->err = REG_EPAREN; return in; }
            ps->p += 2;
            node *n = mk(ps, N_GROUP); n->a = in; n->group = g;
            return n;
        }
        if (d >= '1' && d <= '9') {
            node *n = mk(ps, N_BREF); n->group = d - '0';
            if (n->group > ps->ngroup) ps->err = REG_ESUBREG;
            return n;
        }
        if (d == '{') { if (start) return char_node(ps, '{'); ps->err = REG_BADRPT; return NULL; }
        return escape_node(ps, d);
    }
    case '.': ps->p++; return mk(ps, N_ANY);
    case '[': ps->p++; return parse_bracket(ps, ps->pr->cflags & REG_ICASE);
    case '^':
        ps->p++;
        return start ? mk(ps, N_BOL) : char_node(ps, '^');
    case '$': {
        ps->p++;
        int at_end = ps->p >= ps->end || (ps->p + 1 < ps->end && ps->p[0] == '\\' && (ps->p[1] == ')' || ps->p[1] == '|'));
        return at_end ? mk(ps, N_EOL) : char_node(ps, '$');
    }
    case '*':
        ps->p++;
        return char_node(ps, '*');          /* в начале — литерал */
    default:
        ps->p++;
        return char_node(ps, c);
    }
}

static int parse_count(parser *ps, int *mn, int *mx)
{
    /* после '{' (ERE) или '\{' (BRE) */
    const char *p = ps->p;
    int a = -1, b;
    if (p < ps->end && *p >= '0' && *p <= '9') { a = 0; while (p < ps->end && *p >= '0' && *p <= '9') a = a * 10 + (*p++ - '0'); }
    if (a < 0) return REG_BADBR;
    b = a;
    if (p < ps->end && *p == ',') {
        p++;
        if (p < ps->end && *p >= '0' && *p <= '9') { b = 0; while (p < ps->end && *p >= '0' && *p <= '9') b = b * 10 + (*p++ - '0'); }
        else b = -1;
    }
    if (ps->ere) { if (p >= ps->end || *p != '}') return REG_EBRACE; p++; }
    else { if (p + 1 >= ps->end || p[0] != '\\' || p[1] != '}') return REG_EBRACE; p += 2; }
    if (b >= 0 && b < a) return REG_BADBR;
    if (a > 255 || b > 255) return REG_BADBR;
    *mn = a; *mx = b;
    ps->p = p;
    return 0;
}

static int at_alt_end(parser *ps)
{
    if (ps->p >= ps->end) return 1;
    if (ps->ere) return *ps->p == '|' || *ps->p == ')';
    return ps->p + 1 < ps->end && ps->p[0] == '\\' && (ps->p[1] == '|' || ps->p[1] == ')');
}

static node *parse_cat(parser *ps)
{
    node *res = NULL;
    int start = 1;
    while (!ps->err && !at_alt_end(ps)) {
        node *a = parse_atom(ps, start);
        if (ps->err) break;
        int was_bol = a && a->type == N_BOL;
        for (;;) {
            if (ps->p >= ps->end) break;
            int c = (unsigned char)*ps->p, mn, mx;
            if (c == '*') { ps->p++; mn = 0; mx = -1; }
            else if (ps->ere && c == '+') { ps->p++; mn = 1; mx = -1; }
            else if (ps->ere && c == '?') { ps->p++; mn = 0; mx = 1; }
            else if (ps->ere && c == '{') { ps->p++; if ((ps->err = parse_count(ps, &mn, &mx))) break; }
            else if (!ps->ere && c == '\\' && ps->p + 1 < ps->end && ps->p[1] == '{') {
                ps->p += 2;
                if ((ps->err = parse_count(ps, &mn, &mx))) break;
            } else break;
            if (a->type == N_BOL || a->type == N_EOL) { if (ps->ere) { ps->err = REG_BADRPT; break; } }
            node *r = mk(ps, N_REP);
            r->a = a; r->min = mn; r->max = mx;
            a = r;
        }
        res = res ? mk2(ps, N_CAT, res, a) : a;
        start = was_bol && !ps->ere;          /* BRE: '*' после '^' — литерал */
    }
    return res ? res : mk(ps, N_EMPTY);
}

static node *parse_alt(parser *ps)
{
    node *a = parse_cat(ps);
    while (!ps->err && ps->p < ps->end) {
        if (ps->ere && *ps->p == '|') ps->p++;
        else if (!ps->ere && ps->p + 1 < ps->end && ps->p[0] == '\\' && ps->p[1] == '|') ps->p += 2;
        else break;
        node *b = parse_cat(ps);
        a = mk2(ps, N_ALT, a, b);
    }
    return a;
}

/* ------------------------------------------------------------------ */
/* Сопоставление                                                       */
/* ------------------------------------------------------------------ */

enum { K_NODE, K_REP, K_GEND };
typedef struct kont { int kind; node *n; int count; const char *start; struct kont *next; } kont;

typedef struct {
    const char *str, *beg, *end;
    int eflags, cflags, ngroups;
    const char *(*caps)[2], *(*best)[2];
    const char *best_end;
    long steps;
    int stop;
} mctx;

#define STEP_LIMIT 2000000

static int is_word(int c) { return c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c >= 0x80; }

static int match(mctx *m, node *n, const char *p, kont *k);

static int run_k(mctx *m, kont *k, const char *p)
{
    if (m->stop) return 1;
    if (!k) {
        if (!m->best_end || p > m->best_end) {
            m->best_end = p;
            memcpy(m->best, m->caps, sizeof(m->caps[0]) * (m->ngroups + 1));
        }
        if (p == m->end) m->stop = 1;             /* длиннее не бывает */
        return m->stop;
    }
    switch (k->kind) {
    case K_NODE: return match(m, k->n, p, k->next);
    case K_GEND: {
        const char *old = m->caps[k->n->group][1];
        m->caps[k->n->group][1] = p;
        if (run_k(m, k->next, p)) return 1;
        m->caps[k->n->group][1] = old;
        return 0;
    }
    case K_REP: {
        node *r = k->n;
        int cnt = k->count;
        /* ещё одна итерация (если она что-то съела или до минимума) */
        if ((r->max < 0 || cnt < r->max) && (p != k->start || cnt < r->min)) {
            kont again = { K_REP, r, cnt + 1, p, k->next };
            if (match(m, r->a, p, &again)) return 1;
        }
        if (cnt >= r->min) return run_k(m, k->next, p);
        return 0;
    }
    }
    return 0;
}

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int match(mctx *m, node *n, const char *p, kont *k)
{
    if (m->stop) return 1;
    if (++m->steps > STEP_LIMIT) { if (m->best_end) m->stop = 1; return m->stop; }
    switch (n->type) {
    case N_EMPTY: return run_k(m, k, p);
    case N_CHAR:
        return p < m->end && (unsigned char)*p == n->c && run_k(m, k, p + 1);
    case N_ANY:
        if (p >= m->end || (*p == '\n' && (m->cflags & REG_NEWLINE))) return 0;
        return run_k(m, k, p + 1);
    case N_SET:
        return p < m->end && set_has(n, (unsigned char)*p) && run_k(m, k, p + 1);
    case N_BOL:
        if ((p == m->beg && !(m->eflags & REG_NOTBOL)) ||
            (p > m->beg && p[-1] == '\n' && (m->cflags & REG_NEWLINE))) return run_k(m, k, p);
        return 0;
    case N_EOL:
        if ((p == m->end && !(m->eflags & REG_NOTEOL)) ||
            (p < m->end && *p == '\n' && (m->cflags & REG_NEWLINE))) return run_k(m, k, p);
        return 0;
    case N_WORDB: case N_NWORDB: case N_WBEG: case N_WEND: {
        int before = p > m->beg && is_word((unsigned char)p[-1]);
        int after = p < m->end && is_word((unsigned char)*p);
        int ok = n->type == N_WORDB ? before != after : n->type == N_NWORDB ? before == after :
                 n->type == N_WBEG ? (!before && after) : (before && !after);
        return ok && run_k(m, k, p);
    }
    case N_CAT: {
        kont nk = { K_NODE, n->b, 0, NULL, k };
        return match(m, n->a, p, &nk);
    }
    case N_ALT:
        if (match(m, n->a, p, k)) return 1;
        return match(m, n->b, p, k);
    case N_REP: {
        kont rk = { K_REP, n, 0, NULL, k };
        rk.start = NULL;
        return run_k(m, &rk, p);
    }
    case N_GROUP: {
        const char *os = m->caps[n->group][0], *oe = m->caps[n->group][1];
        m->caps[n->group][0] = p;
        kont gk = { K_GEND, n, 0, NULL, k };
        if (match(m, n->a, p, &gk)) return 1;
        m->caps[n->group][0] = os;
        m->caps[n->group][1] = oe;
        return 0;
    }
    case N_BREF: {
        const char *s = m->caps[n->group][0], *e = m->caps[n->group][1];
        if (!s || !e) return 0;
        size_t l = (size_t)(e - s);
        if ((size_t)(m->end - p) < l) return 0;
        if (m->cflags & REG_ICASE) { for (size_t i = 0; i < l; i++) if (lc((unsigned char)s[i]) != lc((unsigned char)p[i])) return 0; }
        else if (memcmp(s, p, l)) return 0;
        return run_k(m, k, p + l);
    }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

static void prog_free(prog *pr)
{
    if (!pr) return;
    for (int i = 0; i < pr->nall; i++) free(pr->all[i]);
    free(pr->all);
    free(pr);
}

SYSV static int m_regcomp(mac_regex *re, const char *pat, int cflags)
{
    prog *pr = calloc(1, sizeof *pr);
    if (!pr) return REG_ESPACE;
    pr->cflags = cflags;
    parser ps = { pat, pat + strlen(pat), pr, 0, cflags & REG_EXTENDED, 0 };
    pr->root = parse_alt(&ps);
    if (!ps.err && ps.p < ps.end) ps.err = ps.ere ? REG_EPAREN : REG_EPAREN;
    if (ps.err) { prog_free(pr); return ps.err; }
    pr->ngroups = ps.ngroup;
    re->re_magic = 0xf265;
    re->re_nsub = (size_t)ps.ngroup;
    re->re_endp = ps.end;
    re->re_g = pr;
    return 0;
}

SYSV static int m_regexec(const mac_regex *re, const char *str, size_t nmatch, mac_regmatch *pm, int eflags)
{
    prog *pr = re->re_g;
    if (!pr || re->re_magic != 0xf265) return REG_BADPAT;
    const char *beg = str, *end;
    if (eflags & REG_STARTEND) { beg = str + pm[0].so; end = str + pm[0].eo; }
    else end = str + strlen(str);
    if (pr->cflags & REG_NOSUB) nmatch = 0;
    int ng = pr->ngroups;
    const char *(*caps)[2] = calloc((size_t)ng + 1, sizeof *caps);
    const char *(*best)[2] = calloc((size_t)ng + 1, sizeof *best);
    mctx m = { str, beg, end, eflags, pr->cflags, ng, caps, best, NULL, 0, 0 };
    int found = 0;
    for (const char *s = beg; s <= end; s++) {
        memset(caps, 0, sizeof(caps[0]) * (ng + 1));
        m.best_end = NULL; m.stop = 0; m.steps = 0;
        caps[0][0] = s;
        match(&m, pr->root, s, NULL);
        if (m.best_end) {
            best[0][0] = s; best[0][1] = m.best_end;
            found = 1;
            break;
        }
    }
    if (found && nmatch) {
        for (size_t i = 0; i < nmatch; i++) {
            if (i <= (size_t)ng && best[i][0] && best[i][1]) {
                pm[i].so = best[i][0] - str;
                pm[i].eo = best[i][1] - str;
            } else pm[i].so = pm[i].eo = -1;
        }
    }
    free(caps); free(best);
    return found ? 0 : REG_NOMATCH;
}

SYSV static void m_regfree(mac_regex *re)
{
    prog_free(re->re_g);
    re->re_g = NULL;
    re->re_magic = 0;
}

SYSV static size_t m_regerror(int err, const mac_regex *re, char *buf, size_t size)
{
    static const char *const msg[] = {
        "success", "regexec() failed to match", "invalid regular expression",
        "invalid collating element", "invalid character class", "trailing backslash (\\)",
        "invalid backreference number", "brackets ([ ]) not balanced", "parentheses not balanced",
        "braces not balanced", "invalid repetition count(s)", "invalid character range",
        "out of memory", "repetition-operator operand invalid",
    };
    const char *s = (err >= 0 && err <= REG_BADRPT) ? msg[err] : "unknown regex error";
    size_t n = strlen(s) + 1;
    if (buf && size) { strncpy(buf, s, size); buf[size - 1] = 0; }
    return n;
}

/* ------------------------------------------------------------------ */
/* fnmatch                                                             */
/* ------------------------------------------------------------------ */

#define FNM_NOESCAPE    0x01
#define FNM_PATHNAME    0x02
#define FNM_PERIOD      0x04
#define FNM_LEADING_DIR 0x08
#define FNM_CASEFOLD    0x10

static int fold(int c, int f) { return (f & FNM_CASEFOLD) ? lc(c) : c; }

/* [...] в шаблоне; *pp — после '['. 1 — совпало, 0 — нет, -1 — это не скобки */
static int fn_bracket(const char **pp, int c, int flags)
{
    const char *p = *pp;
    int neg = 0, ok = 0, first = 1;
    if (*p == '!' || *p == '^') { neg = 1; p++; }
    for (;;) {
        if (!*p) return -1;
        if (*p == ']' && !first) { p++; break; }
        first = 0;
        if (*p == '[' && p[1] == ':') {
            const char *e = strstr(p + 2, ":]");
            if (!e) return -1;
            int r = class_match(p + 2, (size_t)(e - p - 2), c);
            if (r > 0) ok = 1;
            p = e + 2;
            continue;
        }
        int lo = (unsigned char)*p;
        if (lo == '\\' && !(flags & FNM_NOESCAPE) && p[1]) lo = (unsigned char)*++p;
        p++;
        if (*p == '-' && p[1] && p[1] != ']') {
            int hi = (unsigned char)p[1];
            if (hi == '\\' && !(flags & FNM_NOESCAPE) && p[2]) { hi = (unsigned char)p[2]; p++; }
            p += 2;
            if (fold(c, flags) >= fold(lo, flags) && fold(c, flags) <= fold(hi, flags)) ok = 1;
        } else if (fold(c, flags) == fold(lo, flags)) ok = 1;
    }
    *pp = p;
    return ok != neg;
}

static int fn(const char *p, const char *s, const char *start, int flags)
{
    for (;;) {
        int c = (unsigned char)*p++;
        switch (c) {
        case 0:
            if ((flags & FNM_LEADING_DIR) && *s == '/') return 0;
            return *s ? 1 : 0;
        case '?':
            if (!*s) return 1;
            if (*s == '/' && (flags & FNM_PATHNAME)) return 1;
            if (*s == '.' && (flags & FNM_PERIOD) && (s == start || ((flags & FNM_PATHNAME) && s[-1] == '/'))) return 1;
            s++;
            break;
        case '*':
            while (*p == '*') p++;
            if (*s == '.' && (flags & FNM_PERIOD) && (s == start || ((flags & FNM_PATHNAME) && s[-1] == '/'))) return 1;
            if (!*p) {
                if (flags & FNM_PATHNAME) return ((flags & FNM_LEADING_DIR) || !strchr(s, '/')) ? 0 : 1;
                return 0;
            }
            if (*p == '/' && (flags & FNM_PATHNAME)) {
                s = strchr(s, '/');
                if (!s) return 1;
                break;
            }
            for (; *s; s++) {
                if (!fn(p, s, start, flags & ~FNM_PERIOD)) return 0;
                if (*s == '/' && (flags & FNM_PATHNAME)) break;
            }
            return fn(p, s, start, flags & ~FNM_PERIOD);
        case '[': {
            if (!*s) return 1;
            if (*s == '/' && (flags & FNM_PATHNAME)) return 1;
            const char *q = p;
            int r = fn_bracket(&q, (unsigned char)*s, flags);
            if (r < 0) { if (*s != '[') return 1; s++; break; }   /* не скобки — литерал '[' */
            if (!r) return 1;
            p = q;
            s++;
            break;
        }
        case '\\':
            if (!(flags & FNM_NOESCAPE)) { c = (unsigned char)*p++; if (!c) { c = '\\'; p--; } }
            /* fallthrough */
        default:
            if (fold(c, flags) != fold((unsigned char)*s, flags)) return 1;
            s++;
        }
    }
}

SYSV static int m_fnmatch(const char *pat, const char *str, int flags) { return fn(pat, str, str, flags); }

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry regex_shims[] = {
    F(_regcomp, m_regcomp), F(_regexec, m_regexec), F(_regfree, m_regfree), F(_regerror, m_regerror),
    F(_fnmatch, m_fnmatch),
    { NULL, NULL }
};
