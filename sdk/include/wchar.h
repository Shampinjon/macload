#ifndef _MACLOAD_WCHAR_H
#define _MACLOAD_WCHAR_H
#include <stddef.h>
typedef int wint_t;
typedef union { char __mbstate8[128]; long long _mbstateL; } mbstate_t;
#define WEOF ((wint_t)-1)
size_t mbrtowc(wchar_t *, const char *, size_t, mbstate_t *);
size_t mbrlen(const char *, size_t, mbstate_t *);
size_t wcrtomb(char *, wchar_t, mbstate_t *);
size_t mbstowcs(wchar_t *, const char *, size_t);
size_t wcstombs(char *, const wchar_t *, size_t);
int    mbsinit(const mbstate_t *);
size_t wcslen(const wchar_t *);
int    wcscmp(const wchar_t *, const wchar_t *);
wchar_t *wcschr(const wchar_t *, wchar_t);
int    wcwidth(wchar_t);
int    wcswidth(const wchar_t *, size_t);
wint_t btowc(int);
int    wctob(wint_t);
#endif
