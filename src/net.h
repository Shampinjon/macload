/* net.h — общие для update.c и brew.c: HTTP (WinHTTP), JSON, SHA-256 */
#ifndef MACLOAD_NET_H
#define MACLOAD_NET_H
#include <stddef.h>
#include <wchar.h>

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;
typedef struct jval {
    jtype t;
    char *s;                 /* строка (UTF-8) или текст числа */
    int b;
    int n;                   /* число элементов массива/объекта */
    char **keys;
    struct jval **items;
} jval;

jval *json_parse(const char *text);
jval *json_get(const jval *o, const char *key);
const char *json_str(const jval *o, const char *key);

long http_request(const wchar_t *url, const wchar_t *headers, int follow,
                  char **out, size_t *out_len, wchar_t *location, int loc_len);
int  sha256_hex(const void *data, size_t len, char hex[65]);

/* brew.c */
int  brew_install(const char *package);
int  pkg_install(const char *name);       /* MacPorts, если порта нет — Homebrew */
int  macports_install(const char *port);
int  brew_setup(void);
#endif
