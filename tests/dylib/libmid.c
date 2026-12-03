/* Зависит от libbase (@rpath), слабый импорт из отсутствующей слабой библиотеки, колбэк */
#include <stdio.h>
extern int base_add(int, int);
extern int base_counter;
extern int ghost_fn(void) __attribute__((weak_import));
__attribute__((constructor)) static void mid_ctor(void)
{
    printf("конструктор libmid (libbase уже готова: base_counter=%d)\n", base_counter);
}
int mid_twice(int x) { return base_add(x, x); }
int mid_has_ghost(void) { return ghost_fn != 0; }
int mid_call(int (*cb)(int), int v) { return cb(v) + 1; }
