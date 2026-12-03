#ifndef _MACLOAD_CTYPE_H
#define _MACLOAD_CTYPE_H
/* Как в Apple SDK: классификация — inline-обращение к таблице _DefaultRuneLocale */
typedef struct { int __min, __max, __map; unsigned int *__types; } _RuneEntry;
typedef struct { int __nranges; _RuneEntry *__ranges; } _RuneRange;
typedef struct {
    char __magic[8];
    char __encoding[32];
    void *__sgetrune, *__sputrune;
    int __invalid_rune;
    unsigned int __runetype[256];
    int __maplower[256];
    int __mapupper[256];
    _RuneRange __runetype_ext, __maplower_ext, __mapupper_ext;
    void *__variable;
    int __variable_len;
    int __ncharclasses;
    void *__charclasses;
} _RuneLocale;
extern _RuneLocale _DefaultRuneLocale;
unsigned long __maskrune(int, unsigned long);
int __tolower(int);
int __toupper(int);
static inline int __istype(int c, unsigned long f)
{
    return (c >= 0 && c < 128) ? !!(_DefaultRuneLocale.__runetype[c] & f) : !!__maskrune(c, f);
}
static inline int isalpha(int c)  { return __istype(c, 0x00000100L); }
static inline int iscntrl(int c)  { return __istype(c, 0x00000200L); }
static inline int isdigit(int c)  { return __istype(c, 0x00000400L); }
static inline int isgraph(int c)  { return __istype(c, 0x00000800L); }
static inline int islower(int c)  { return __istype(c, 0x00001000L); }
static inline int ispunct(int c)  { return __istype(c, 0x00002000L); }
static inline int isspace(int c)  { return __istype(c, 0x00004000L); }
static inline int isupper(int c)  { return __istype(c, 0x00008000L); }
static inline int isxdigit(int c) { return __istype(c, 0x00010000L); }
static inline int isblank(int c)  { return __istype(c, 0x00020000L); }
static inline int isprint(int c)  { return __istype(c, 0x00040000L); }
static inline int isalnum(int c)  { return __istype(c, 0x00000500L); }
static inline int tolower(int c)  { return __tolower(c); }
static inline int toupper(int c)  { return __toupper(c); }
#endif
