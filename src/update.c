/*
 * update.c — обновление macload из релизов GitHub.
 *
 *   macload --version         версия
 *   macload --check-update    есть ли новая версия
 *   macload --update [-y]     скачать и установить новую версию
 *   macload --channel [dev|stable]  канал обновлений
 *
 * Каналы: stable — релизы владельца (теги prX.Y.Z); dev — сборка для
 * разработки, которую GitHub Actions публикует при каждом push в ветку dev
 * (пре-релиз с тегом dev, в названии — номер сборки). Канал хранится в
 * файле macload.channel рядом с .exe; без файла сборка dev следит за dev,
 * остальные — за stable.
 *
 * Порядок: список релизов (API GitHub) -> самый новый тег prX.Y.Z ->
 * файл macload.exe из этого релиза -> проверка SHA-256 (GitHub отдаёт её
 * в поле digest) -> пробный запуск «новый.exe --version» -> подмена.
 * Работающий .exe в Windows нельзя перезаписать, но можно переименовать:
 * текущий уходит в macload.exe.old (удаляется при следующем запуске),
 * новый встаёт на его место.
 */
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "loader.h"
#include "net.h"

#ifndef MACLOAD_VERSION
#define MACLOAD_VERSION "0.0.0-dev"
#endif

#define RELEASES_URL "https://api.github.com/repos/Shampinjon/macload/releases?per_page=30"
#define SITE_URL     "https://github.com/Shampinjon/macload"   /* лента релизов и прямые ссылки */
#define DEV_URL      "https://api.github.com/repos/Shampinjon/macload/releases/tags/dev"
#define ASSET_NAME   "vdk.exe"
#define ASSET_OLD    "macload.exe"       /* имя файла в релизах до переименования */

#ifndef MACLOAD_BUILD
#define MACLOAD_BUILD ""          /* номер сборки dev (GitHub Actions); пусто — обычная сборка */
#endif
#ifndef MACLOAD_COMMIT
#define MACLOAD_COMMIT ""
#endif

const char *macload_version(void) { return MACLOAD_VERSION; }

/* Строка для --version: «0.0.5-prealpha» или «0.0.5-prealpha build 42 (abc1234)» */
const char *macload_version_full(void)
{
    static char s[128];
    if (!MACLOAD_BUILD[0]) return MACLOAD_VERSION;
    snprintf(s, sizeof s, "%s build %s%s%s%s", MACLOAD_VERSION, MACLOAD_BUILD,
             MACLOAD_COMMIT[0] ? " (" : "", MACLOAD_COMMIT, MACLOAD_COMMIT[0] ? ")" : "");
    return s;
}

/* ------------------------------------------------------------------ */
/* Мини-JSON: ровно столько, сколько нужно для ответа API              */
/* ------------------------------------------------------------------ */

/* jval, json_parse, json_get, json_str — в net.h (их использует и brew.c) */

static void j_ws(const char **p) { while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++; }

static void put_utf8(char **o, unsigned cp)
{
    if (cp < 0x80) *(*o)++ = (char)cp;
    else if (cp < 0x800) { *(*o)++ = (char)(0xC0 | cp >> 6); *(*o)++ = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        *(*o)++ = (char)(0xE0 | cp >> 12); *(*o)++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *(*o)++ = (char)(0x80 | (cp & 0x3F));
    } else {
        *(*o)++ = (char)(0xF0 | cp >> 18); *(*o)++ = (char)(0x80 | ((cp >> 12) & 0x3F));
        *(*o)++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *(*o)++ = (char)(0x80 | (cp & 0x3F));
    }
}

static int hex4(const char *p, unsigned *v)
{
    *v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i]; *v <<= 4;
        if (c >= '0' && c <= '9') *v |= c - '0';
        else if (c >= 'a' && c <= 'f') *v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') *v |= c - 'A' + 10;
        else return 0;
    }
    return 1;
}

static char *j_string(const char **p)
{
    if (**p != '"') return NULL;
    (*p)++;
    const char *start = *p;
    size_t cap = 0;
    while (start[cap] && start[cap] != '"') cap += (start[cap] == '\\' && start[cap + 1]) ? 2 : 1;
    char *out = malloc(cap * 2 + 8), *o = out;   /* \uXXXX -> максимум 4 байта, с запасом */
    while (**p && **p != '"') {
        char c = *(*p)++;
        if (c != '\\') { *o++ = c; continue; }
        c = *(*p)++;
        switch (c) {
        case 'n': *o++ = '\n'; break;
        case 'r': *o++ = '\r'; break;
        case 't': *o++ = '\t'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'u': {
            unsigned cp, lo;
            if (!hex4(*p, &cp)) { free(out); return NULL; }
            *p += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && (*p)[0] == '\\' && (*p)[1] == 'u' && hex4(*p + 2, &lo)) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                *p += 6;
            }
            put_utf8(&o, cp);
            break;
        }
        case 0: free(out); return NULL;
        default: *o++ = c; break;   /* \" \\ \/ */
        }
    }
    if (**p != '"') { free(out); return NULL; }
    (*p)++;
    *o = 0;
    return out;
}

static jval *j_value(const char **p, int depth);

static jval *j_container(const char **p, int depth, int obj)
{
    jval *v = calloc(1, sizeof *v);
    v->t = obj ? J_OBJ : J_ARR;
    (*p)++;
    j_ws(p);
    if (**p == (obj ? '}' : ']')) { (*p)++; return v; }
    int cap = 0;
    for (;;) {
        char *k = NULL;
        if (obj) {
            j_ws(p);
            if (!(k = j_string(p))) return NULL;
            j_ws(p);
            if (*(*p)++ != ':') return NULL;
        }
        jval *item = j_value(p, depth + 1);
        if (!item) return NULL;
        if (v->n == cap) {
            cap = cap ? cap * 2 : 8;
            v->items = realloc(v->items, cap * sizeof *v->items);
            v->keys = realloc(v->keys, cap * sizeof *v->keys);
        }
        v->keys[v->n] = k;
        v->items[v->n++] = item;
        j_ws(p);
        if (**p == ',') { (*p)++; continue; }
        if (**p == (obj ? '}' : ']')) { (*p)++; return v; }
        return NULL;
    }
}

static jval *j_value(const char **p, int depth)
{
    if (depth > 64) return NULL;
    j_ws(p);
    jval *v;
    switch (**p) {
    case '{': return j_container(p, depth, 1);
    case '[': return j_container(p, depth, 0);
    case '"':
        v = calloc(1, sizeof *v); v->t = J_STR;
        if (!(v->s = j_string(p))) return NULL;
        return v;
    case 't': case 'f': case 'n': {
        v = calloc(1, sizeof *v);
        if (!strncmp(*p, "true", 4))       { v->t = J_BOOL; v->b = 1; *p += 4; }
        else if (!strncmp(*p, "false", 5)) { v->t = J_BOOL; *p += 5; }
        else if (!strncmp(*p, "null", 4))  { v->t = J_NULL; *p += 4; }
        else return NULL;
        return v;
    }
    default: {
        const char *s = *p;
        while (**p == '-' || **p == '+' || **p == '.' || **p == 'e' || **p == 'E' || (**p >= '0' && **p <= '9')) (*p)++;
        if (*p == s) return NULL;
        v = calloc(1, sizeof *v); v->t = J_NUM;
        v->s = malloc(*p - s + 1); memcpy(v->s, s, *p - s); v->s[*p - s] = 0;
        return v;
    }
    }
}

static jval *j_get(const jval *o, const char *key)
{
    if (!o || o->t != J_OBJ) return NULL;
    for (int i = 0; i < o->n; i++) if (!strcmp(o->keys[i], key)) return o->items[i];
    return NULL;
}

static const char *j_str(const jval *o, const char *key)
{
    jval *v = j_get(o, key);
    return v && v->t == J_STR ? v->s : NULL;
}

jval *json_parse(const char *text) { const char *p = text; return j_value(&p, 0); }

jval *json_get(const jval *o, const char *key) { return j_get(o, key); }
const char *json_str(const jval *o, const char *key) { return j_str(o, key); }


/* ------------------------------------------------------------------ */
/* Версии: «pr0.0.3», «0.0.3-prealpha» -> {0,0,3}                      */
/* ------------------------------------------------------------------ */

static int parse_ver(const char *s, int v[3])
{
    v[0] = v[1] = v[2] = 0;
    while (*s && (*s < '0' || *s > '9')) s++;
    if (!*s) return 0;
    for (int i = 0; i < 3; i++) {
        v[i] = (int)strtol(s, (char **)&s, 10);
        if (*s != '.') break;
        s++;
    }
    return 1;
}

static int cmp_ver(const int a[3], const int b[3])
{
    for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* HTTP (WinHTTP: системные сертификаты и настройки прокси Windows)    */
/* ------------------------------------------------------------------ */

/* Заголовки лимита API GitHub из последнего ответа (-1 / 0 — не было) */
static long long g_rl_remaining = -1, g_rl_reset;

static long long header_num(HINTERNET req, const wchar_t *name)
{
    wchar_t buf[64];
    DWORD sz = sizeof buf;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, name, buf, &sz, WINHTTP_NO_HEADER_INDEX)) return -1;
    return _wtoi64(buf);
}

/* HTTP GET. headers — дополнительные заголовки (через \r\n) или NULL; follow = 0 —
 * не идти по перенаправлению, а вернуть его адрес в location. Возвращает HTTP-код
 * (тело — в *out, даже при ошибке) или -1 при сбое сети. */
long http_request(const wchar_t *url, const wchar_t *headers, int follow,
                  char **out, size_t *out_len, wchar_t *location, int loc_len)
{
    *out = NULL;
    *out_len = 0;
    wchar_t host[256], path[2048], extra[2048];
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;   uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;    uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) { fprintf(stderr, "vdk: неверный адрес %ls\n", url); return -1; }
    wcscat(path, extra);

    long rc = -1;
    HINTERNET ses = NULL, con = NULL, req = NULL;
    wchar_t agent[64];
    swprintf(agent, 64, L"vdk/%hs", MACLOAD_VERSION);
    /* AUTOMATIC_PROXY (Windows 8.1+) учитывает системный прокси; иначе — по старинке */
    ses = WinHttpOpen(agent, 4 /* WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY */, NULL, NULL, 0);
    if (!ses) ses = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!ses) goto fail;
    WinHttpSetTimeouts(ses, 15000, 15000, 30000, 120000);
    con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) goto fail;
    req = WinHttpOpenRequest(con, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req) goto fail;
    if (!follow) {
        DWORD opt = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &opt, sizeof opt);
    }
    if (!WinHttpSendRequest(req, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? (DWORD)-1 : 0,
                            NULL, 0, 0, 0) || !WinHttpReceiveResponse(req, NULL)) goto fail;

    DWORD status = 0, sz = sizeof status;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &sz, NULL);
    if (location && loc_len > 0) {
        DWORD lsz = (DWORD)(loc_len * sizeof(wchar_t));
        location[0] = 0;
        if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, NULL, location, &lsz, NULL)) location[0] = 0;
    }
    g_rl_remaining = header_num(req, L"X-RateLimit-Remaining");
    g_rl_reset = header_num(req, L"X-RateLimit-Reset");

    size_t len = 0, cap = 1 << 16;
    char *buf = malloc(cap + 1);
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) { free(buf); goto fail; }
        if (!avail) break;
        if (len + avail > cap) { while (len + avail > cap) cap *= 2; buf = realloc(buf, cap + 1); }
        if (!WinHttpReadData(req, buf + len, avail, &got)) { free(buf); goto fail; }
        len += got;
    }
    buf[len] = 0;
    *out = buf;
    *out_len = len;
    rc = (long)status;
    goto done;

fail:
    fprintf(stderr, "vdk: ошибка сети (WinHTTP %lu)\n", GetLastError());
done:
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    return rc;
}

static long http_get(const wchar_t *url, char **out, size_t *out_len)
{
    return http_request(url, L"Accept: application/vnd.github+json, application/octet-stream\r\n", 1,
                        out, out_len, NULL, 0);
}

/* ------------------------------------------------------------------ */
/* SHA-256                                                             */
/* ------------------------------------------------------------------ */

int sha256_hex(const void *data, size_t len, char hex[65])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    unsigned char dig[32];
    int ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
             BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) == 0 &&
             BCryptHashData(h, (PUCHAR)data, (ULONG)len, 0) == 0 &&
             BCryptFinishHash(h, dig, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return -1;
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", dig[i]);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Поиск новой версии                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    int ver[3];
    const char *tag, *name, *body, *page;
    const char *url, *digest;       /* файл macload.exe; NULL, если его нет в релизе */
    long long size;
    int from_feed;                  /* найдено через ленту: нет SHA-256 и описания */
    int build;                      /* канал dev: номер сборки */
} release_info;

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

static void to_w(const char *s, wchar_t *w, int n) { MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n); }

/* Почему API отказал: текст GitHub и время сброса лимита */
static void explain_api_error(long status, const char *body)
{
    const char *msg = NULL;
    if (body) {
        const char *p = body;
        jval *j = j_value(&p, 0);
        msg = j_str(j, "message");
    }
    if ((status == 403 || status == 429) && g_rl_remaining == 0 && g_rl_reset > 0) {
        __time64_t r = g_rl_reset;
        struct tm *lt = _localtime64(&r);
        fprintf(stderr, "vdk: исчерпан лимит запросов к API GitHub (без входа — 60 в час на IP-адрес,\n"
                        "         общий для всех устройств за этим адресом). Сброс в %02d:%02d.\n",
                lt ? lt->tm_hour : 0, lt ? lt->tm_min : 0);
    } else {
        fprintf(stderr, "vdk: API GitHub ответил HTTP %ld%s%s\n", status, msg ? ": " : "", msg ? msg : "");
    }
}

/* Файл macload.exe из релиза: ссылка, SHA-256, размер */
static void take_asset(release_info *ri, const jval *r)
{
    ri->url = ri->digest = NULL;
    ri->size = 0;
    jval *assets = j_get(r, "assets");
    for (int k = 0; assets && assets->t == J_ARR && k < assets->n; k++) {
        const char *an = j_str(assets->items[k], "name");
        if (an && (!_stricmp(an, ASSET_NAME) || (!ri->url && !_stricmp(an, ASSET_OLD)))) {
            ri->url = j_str(assets->items[k], "browser_download_url");
            ri->digest = j_str(assets->items[k], "digest");
            jval *sz = j_get(assets->items[k], "size");
            ri->size = sz && sz->t == J_NUM ? atoll(sz->s) : 0;
        }
    }
}

/* Запасной путь для dev: Atom-лента (без лимита API). Номер сборки — из названия записи */
static int find_dev_feed(release_info *ri)
{
    static char name[256], page[1024], url[1024];
    const char *site = env_or("MACLOAD_UPDATE_SITE", SITE_URL);
    char feed[1024];
    snprintf(feed, sizeof feed, "%s/releases.atom", site);
    wchar_t wfeed[1024];
    to_w(feed, wfeed, 1024);
    char *xml; size_t len;
    long st = http_get(wfeed, &xml, &len);
    if (st < 0) return -1;
    if (st != 200) { fprintf(stderr, "vdk: лента релизов ответила HTTP %ld\n", st); return -1; }
    const char *p = strstr(xml, "/releases/tag/dev\"");
    const char *end = p ? strstr(p, "</entry>") : NULL;
    const char *t = p ? strstr(p, "<title>") : NULL;
    if (!t || (end && t > end)) { fprintf(stderr, "vdk: в ленте нет сборки dev\n"); return -1; }
    t += 7;
    size_t n = strcspn(t, "<");
    if (n >= sizeof name) n = sizeof name - 1;
    memcpy(name, t, n);
    name[n] = 0;
    const char *b = strstr(name, "build ");
    memset(ri, 0, sizeof *ri);
    ri->build = b ? atoi(b + 6) : 0;
    if (ri->build <= 0) { fprintf(stderr, "vdk: у сборки для разработки нет номера в названии\n"); return -1; }
    parse_ver(name, ri->ver);
    snprintf(page, sizeof page, "%s/releases/tag/dev", site);
    snprintf(url, sizeof url, "%s/releases/download/dev/%s", site, ASSET_NAME);
    ri->tag = "dev";
    ri->name = name;
    ri->page = page;
    ri->url = url;
    ri->from_feed = 1;
    return 0;
}

/* Канал dev: пре-релиз с тегом dev, в названии «... build N» */
static int find_dev(release_info *ri)
{
    wchar_t url[2048];
    to_w(env_or("MACLOAD_UPDATE_DEV_URL", DEV_URL), url, 2048);
    char *json; size_t len;
    long st = http_get(url, &json, &len);
    if (st == 404) { fprintf(stderr, "vdk: сборок для разработки пока нет\n"); return -1; }
    if (st < 0 || st != 200) {
        if (st > 0) explain_api_error(st, json);
        fprintf(stderr, "vdk: пробую запасной путь — ленту релизов на github.com (без контрольной суммы)\n");
        return find_dev_feed(ri);
    }
    const char *p = json;
    jval *r = j_value(&p, 0);
    if (!r || r->t != J_OBJ) { fprintf(stderr, "vdk: не удалось разобрать ответ GitHub\n"); return -1; }
    memset(ri, 0, sizeof *ri);
    ri->tag = j_str(r, "tag_name");
    ri->name = j_str(r, "name");
    ri->body = j_str(r, "body");
    ri->page = j_str(r, "html_url");
    const char *b = ri->name ? strstr(ri->name, "build ") : NULL;
    ri->build = b ? atoi(b + 6) : 0;
    if (ri->build <= 0) { fprintf(stderr, "vdk: у сборки для разработки нет номера в названии\n"); return -1; }
    parse_ver(ri->name ? ri->name : "", ri->ver);
    take_asset(ri, r);
    return 0;
}

/* Основной путь: API GitHub — версии, файлы и их SHA-256 */
static int find_latest_api(release_info *ri)
{
    wchar_t url[2048];
    to_w(env_or("MACLOAD_UPDATE_URL", RELEASES_URL), url, 2048);   /* для тестов: свой сервер */

    char *json; size_t len;
    long st = http_get(url, &json, &len);
    if (st < 0) return -1;
    if (st != 200) { explain_api_error(st, json); return -1; }
    const char *p = json;
    jval *root = j_value(&p, 0);
    if (!root || root->t != J_ARR) { fprintf(stderr, "vdk: не удалось разобрать ответ GitHub\n"); return -1; }

    memset(ri, 0, sizeof *ri);
    int found = 0;
    for (int i = 0; i < root->n; i++) {
        jval *r = root->items[i];
        jval *draft = j_get(r, "draft");
        if (draft && draft->t == J_BOOL && draft->b) continue;
        const char *tag = j_str(r, "tag_name");
        int v[3];
        if (!tag || !parse_ver(tag, v)) continue;
        if (found && cmp_ver(v, ri->ver) <= 0) continue;
        found = 1;
        memcpy(ri->ver, v, sizeof v);
        ri->tag = tag;
        ri->name = j_str(r, "name");
        ri->body = j_str(r, "body");
        ri->page = j_str(r, "html_url");
        take_asset(ri, r);
    }
    if (!found) { fprintf(stderr, "vdk: в репозитории нет релизов с версией в теге\n"); return -1; }
    return 0;
}

/*
 * Запасной путь: Atom-лента github.com/<репозиторий>/releases.atom.
 * Она не расходует лимит API и не показывает черновики. Из каждой записи
 * берём только ссылку .../releases/tag/<тег>; файл качаем по прямой ссылке
 * .../releases/download/<тег>/macload.exe. Контрольной суммы в ленте нет.
 */
static int find_latest_feed(release_info *ri)
{
    static char tag[128], page[1024], url[1024];
    const char *site = env_or("MACLOAD_UPDATE_SITE", SITE_URL);
    char feed[1024];
    snprintf(feed, sizeof feed, "%s/releases.atom", site);
    wchar_t wfeed[1024];
    to_w(feed, wfeed, 1024);

    char *xml; size_t len;
    long st = http_get(wfeed, &xml, &len);
    if (st < 0) return -1;
    if (st != 200) { fprintf(stderr, "vdk: лента релизов ответила HTTP %ld\n", st); return -1; }

    memset(ri, 0, sizeof *ri);
    int found = 0;
    for (const char *p = strstr(xml, "/releases/tag/"); p; p = strstr(p + 1, "/releases/tag/")) {
        const char *t = p + strlen("/releases/tag/");
        size_t n = strcspn(t, "\"'<> \r\n");
        int v[3];
        if (!n || n >= sizeof tag) continue;
        char cand[128];
        memcpy(cand, t, n);
        cand[n] = 0;
        if (!parse_ver(cand, v)) continue;
        if (found && cmp_ver(v, ri->ver) <= 0) continue;
        found = 1;
        memcpy(ri->ver, v, sizeof v);
        strcpy(tag, cand);
    }
    if (!found) { fprintf(stderr, "vdk: в ленте нет релизов с версией в теге\n"); return -1; }
    snprintf(page, sizeof page, "%s/releases/tag/%s", site, tag);
    snprintf(url, sizeof url, "%s/releases/download/%s/%s", site, tag, ASSET_NAME);
    ri->tag = tag;
    ri->page = page;
    ri->url = url;         /* существование файла станет ясно при скачивании */
    ri->from_feed = 1;
    return 0;
}

static int find_latest(release_info *ri)
{
    if (find_latest_api(ri) == 0) return 0;
    fprintf(stderr, "vdk: пробую запасной путь — ленту релизов на github.com (без контрольной суммы)\n");
    return find_latest_feed(ri);
}

static void print_release(const release_info *ri)
{
    if (ri->build) printf("Новая сборка для разработки: build %d (%s)\n", ri->build, ri->name ? ri->name : "dev");
    else printf("Новая версия: %d.%d.%d (тег %s%s%s)\n", ri->ver[0], ri->ver[1], ri->ver[2], ri->tag,
                ri->name ? ", " : "", ri->name ? ri->name : "");
    if (ri->body && *ri->body) {
        printf("Что нового:\n");
        const char *s = ri->body;
        for (int line = 0; *s && line < 12; line++) {
            const char *e = strchr(s, '\n');
            int n = e ? (int)(e - s) : (int)strlen(s);
            if (n && s[n - 1] == '\r') n--;
            printf("  %.*s\n", n, s);
            if (!e) break;
            s = e + 1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Пробный запуск скачанного файла                                     */
/* ------------------------------------------------------------------ */

static int probe_version(const wchar_t *exe, char *out, size_t outsz)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    wchar_t cmd[MAX_PATH + 32];
    swprintf(cmd, MAX_PATH + 32, L"\"%ls\" --version", exe);
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return -1; }
    DWORD n, total = 0;
    while (total + 1 < outsz && ReadFile(rd, out + total, (DWORD)(outsz - 1 - total), &n, NULL) && n) total += n;
    out[total] = 0;
    CloseHandle(rd);
    DWORD wait = WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code == 0 ? 0 : -1;
}

static int confirm(void)
{
    printf("Установить? [y/N] ");
    fflush(stdout);
    char line[32];
    if (!fgets(line, sizeof line, stdin)) return 0;
    return line[0] == 'y' || line[0] == 'Y' || !strncmp(line, "д", 2) || !strncmp(line, "Д", 2);
}

/* ------------------------------------------------------------------ */
/* Команды                                                             */
/* ------------------------------------------------------------------ */

static void self_paths(wchar_t *exe, wchar_t *newp, wchar_t *oldp)
{
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(newp, MAX_PATH + 8, L"%ls.new", exe);
    swprintf(oldp, MAX_PATH + 8, L"%ls.old", exe);
}

void update_cleanup(void)
{
    wchar_t exe[MAX_PATH], n[MAX_PATH + 8], o[MAX_PATH + 8];
    self_paths(exe, n, o);
    DeleteFileW(o);     /* остаток прошлого обновления; если файла нет — ничего страшного */
    wchar_t *sl = wcsrchr(exe, L'\\');
    if (sl) { wcscpy(sl + 1, L"macload.exe.old"); DeleteFileW(exe); }
}

/* ------------------------------------------------------------------ */
/* Канал обновлений                                                     */
/* ------------------------------------------------------------------ */

static void channel_file(wchar_t *p)
{
    GetModuleFileNameW(NULL, p, MAX_PATH);
    wchar_t *s = wcsrchr(p, L'\\');
    wcscpy(s ? s + 1 : p, L"vdk.channel");
}

/* 1 — dev, 0 — stable */
static int channel_dev(void)
{
    wchar_t p[MAX_PATH + 32];
    channel_file(p);
    FILE *f = _wfopen(p, L"r");
    if (!f) {                                     /* файл до переименования проекта */
        wchar_t *sl = wcsrchr(p, L'\\');
        if (sl) { wcscpy(sl + 1, L"macload.channel"); f = _wfopen(p, L"r"); }
    }
    if (f) {
        char b[32] = "";
        if (!fgets(b, sizeof b, f)) b[0] = 0;
        fclose(f);
        if (!strncmp(b, "dev", 3)) return 1;
        if (!strncmp(b, "stable", 6)) return 0;
    }
    return MACLOAD_BUILD[0] != 0;
}

int update_channel(const char *arg)
{
    if (!arg) {
        printf("Канал обновлений: %s\n", channel_dev() ? "dev (сборки для разработки)" : "stable (релизы)");
        printf("Сменить: vdk channel dev  или  vdk channel stable\n");
        return 0;
    }
    if (strcmp(arg, "dev") && strcmp(arg, "stable")) {
        fprintf(stderr, "vdk: канал — dev или stable\n");
        return 1;
    }
    wchar_t p[MAX_PATH + 32];
    channel_file(p);
    FILE *f = _wfopen(p, L"w");
    if (!f) { fprintf(stderr, "vdk: не удалось записать vdk.channel рядом с vdk.exe\n"); return 1; }
    fprintf(f, "%s\n", arg);
    fclose(f);
    if (!strcmp(arg, "dev"))
        printf("Канал обновлений: dev. Сборки для разработки выходят при каждом изменении и могут\n"
               "работать хуже релизов. Установить: vdk update\n");
    else
        printf("Канал обновлений: stable (релизы). Установить последний релиз: vdk update\n");
    return 0;
}

/* Найти, что ставить. 1 — есть обновление, 0 — нет, -1 — ошибка */
static int find_update(release_info *ri)
{
    int cur[3], cur_build = atoi(MACLOAD_BUILD);
    parse_ver(MACLOAD_VERSION, cur);
    printf("Текущая версия: %s, канал %s\n", macload_version_full(), channel_dev() ? "dev" : "stable");
    if (channel_dev()) {
        if (find_dev(ri) < 0) return -1;
        if (ri->build <= cur_build) {
            printf("Обновлений нет: последняя сборка для разработки — build %d\n", ri->build);
            return 0;
        }
        return 1;
    }
    if (find_latest(ri) < 0) return -1;
    int c = cmp_ver(ri->ver, cur);
    if (c > 0 || (c == 0 && cur_build)) return 1;     /* со сборки dev — на релиз той же версии */
    printf("Обновлений нет: последняя версия на GitHub — %d.%d.%d (%s)\n", ri->ver[0], ri->ver[1], ri->ver[2], ri->tag);
    return 0;
}

int update_check(void)
{
    release_info ri;
    int r = find_update(&ri);
    if (r <= 0) return r < 0;
    print_release(&ri);
    if (!ri.url) printf("В релизе нет файла %s — обновить автоматически не получится, скачайте архив: %s\n",
                        ASSET_NAME, ri.page ? ri.page : "");
    else printf("Установить: vdk update\n");
    if (ri.from_feed) printf("(API GitHub недоступен, данные из ленты релизов: без описания и контрольной суммы)\n");
    return 0;
}

int update_install(int assume_yes)
{
    release_info ri;
    int r = find_update(&ri);
    if (r <= 0) return r < 0;
    print_release(&ri);
    if (!ri.url) {
        fprintf(stderr, "vdk: в релизе %s нет файла %s — скачайте архив вручную: %s\n",
                ri.tag, ASSET_NAME, ri.page ? ri.page : "");
        return 1;
    }
    if (!assume_yes && !confirm()) { printf("Отменено.\n"); return 0; }

    printf("Скачиваю %s...\n", ri.url);
    wchar_t wurl[2048];
    MultiByteToWideChar(CP_UTF8, 0, ri.url, -1, wurl, 2048);
    char *data; size_t len;
    long st = http_get(wurl, &data, &len);
    if (st < 0) return 1;
    if (st == 404) {
        fprintf(stderr, "vdk: в релизе %s нет файла %s — скачайте архив вручную: %s\n",
                ri.tag, ASSET_NAME, ri.page ? ri.page : "");
        return 1;
    }
    if (st != 200) { fprintf(stderr, "vdk: скачивание не удалось: HTTP %ld\n", st); return 1; }

    if (len < 2 || data[0] != 'M' || data[1] != 'Z') {
        fprintf(stderr, "vdk: скачанный файл — не программа Windows, обновление отменено\n");
        return 1;
    }
    if (ri.size && (long long)len != ri.size) {
        fprintf(stderr, "vdk: размер не совпал (%zu вместо %lld), обновление отменено\n", len, ri.size);
        return 1;
    }
    char hex[65];
    if (ri.digest && !strncmp(ri.digest, "sha256:", 7)) {
        if (sha256_hex(data, len, hex) < 0 || _stricmp(hex, ri.digest + 7)) {
            fprintf(stderr, "vdk: контрольная сумма SHA-256 не совпала, обновление отменено\n");
            return 1;
        }
        printf("SHA-256 совпадает: %.16s…\n", hex);
    } else {
        printf("Контрольной суммы нет%s — проверяю формат файла и пробный запуск.\n",
               ri.from_feed ? " (версия найдена через ленту релизов)" : "");
    }

    wchar_t exe[MAX_PATH], newp[MAX_PATH + 8], oldp[MAX_PATH + 8];
    self_paths(exe, newp, oldp);
    HANDLE f = CreateFileW(newp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    if (f == INVALID_HANDLE_VALUE || !WriteFile(f, data, (DWORD)len, &w, NULL) || w != len) {
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        DeleteFileW(newp);
        fprintf(stderr, "vdk: не удалось записать файл рядом с vdk.exe (ошибка %lu).\n"
                        "Если программа лежит в Program Files — запустите обновление от имени администратора.\n",
                GetLastError());
        return 1;
    }
    CloseHandle(f);

    /* Пробный запуск: новая версия должна назвать себя ожидаемым номером */
    char out[256], want[64];
    int nv[3];
    int ok = probe_version(newp, out, sizeof out) == 0 && (!strncmp(out, "macload ", 8) || !strncmp(out, "vdk ", 4)) && parse_ver(out + (out[0] == 'v' ? 4 : 8), nv);
    if (ok && ri.build) {
        snprintf(want, sizeof want, " build %d", ri.build);
        ok = strstr(out, want) != NULL;
    } else if (ok) ok = !cmp_ver(nv, ri.ver);
    if (!ok) {
        DeleteFileW(newp);
        fprintf(stderr, "vdk: новая версия не прошла пробный запуск, обновление отменено\n");
        return 1;
    }

    DeleteFileW(oldp);
    if (!MoveFileExW(exe, oldp, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(newp);
        fprintf(stderr, "vdk: не удалось переименовать текущий файл (ошибка %lu)\n", GetLastError());
        return 1;
    }
    if (!MoveFileExW(newp, exe, 0)) {
        DWORD e = GetLastError();
        MoveFileExW(oldp, exe, 0);     /* откат */
        DeleteFileW(newp);
        fprintf(stderr, "vdk: не удалось установить новый файл (ошибка %lu), оставлена старая версия\n", e);
        return 1;
    }
    size_t ol = strcspn(out, "\r\n");
    printf("Готово: установлен %.*s.\n", (int)ol, out);
    return 0;
}
