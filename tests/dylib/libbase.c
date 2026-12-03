/* Базовая библиотека: функции, данные, TLS, конструктор */
#include <stdio.h>
int base_counter = 10;
const char *base_name = "libbase";
static __thread int base_tls = 5;
__attribute__((constructor)) static void base_ctor(void) { printf("конструктор libbase\n"); base_counter++; }
int base_add(int a, int b) { return a + b; }
int base_tls_swap(int v) { int old = base_tls; base_tls = v; return old; }
int base_tls_get(void) { return base_tls; }
