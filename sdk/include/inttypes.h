#ifndef _MACLOAD_INTTYPES_H
#define _MACLOAD_INTTYPES_H
#include <stdint.h>
#define PRIdMAX "jd"
intmax_t  strtoimax(const char *, char **, int);
uintmax_t strtoumax(const char *, char **, int);
#endif
