/* Плагин для dlopen: зовёт функцию программы через плоский поиск символов */
#include <stdio.h>
extern int host_value(void);
__attribute__((constructor)) static void plugin_ctor(void) { printf("конструктор плагина\n"); }
int plugin_entry(int x) { return x * 100 + host_value(); }
