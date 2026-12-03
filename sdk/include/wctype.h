#ifndef _MACLOAD_WCTYPE_H
#define _MACLOAD_WCTYPE_H
#include <wchar.h>
typedef unsigned int wctype_t;
int iswalpha(wint_t);
int iswupper(wint_t);
int iswdigit(wint_t);
int iswspace(wint_t);
wint_t towupper(wint_t);
wint_t towlower(wint_t);
wctype_t wctype(const char *);
int iswctype(wint_t, wctype_t);
#endif
