#ifndef _MACLOAD_MACHO_DYLD_H
#define _MACLOAD_MACHO_DYLD_H
#include <stdint.h>
uint32_t    _dyld_image_count(void);
const void *_dyld_get_image_header(uint32_t);
intptr_t    _dyld_get_image_vmaddr_slide(uint32_t);
const char *_dyld_get_image_name(uint32_t);
int         _NSGetExecutablePath(char *, uint32_t *);
#endif
