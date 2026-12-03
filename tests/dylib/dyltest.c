/* Программа с библиотеками: @rpath, реэкспорт, слабые импорты, TLS, dlopen, dladdr */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>

extern int mid_twice(int), mid_has_ghost(void), mid_call(int (*)(int), int);
extern int base_add(int, int), base_tls_swap(int), base_tls_get(void), re_marker(void);   /* через libre */
extern int base_counter;
extern const char *base_name;

int host_value(void) { return 7; }          /* нужна плагину */
__attribute__((constructor)) static void main_ctor(void) { printf("конструктор программы\n"); }
static int plus10(int v) { return v + 10; }

static void *worker(void *arg)
{
    int id = (int)(long)arg;
    int start = base_tls_swap(id * 3);
    for (volatile int i = 0; i < 100000; i++) {}
    return (void *)(long)(start * 1000 + base_tls_get());
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

int main(void)
{
    printf("mid_twice(21) = %d\n", mid_twice(21));
    printf("base_add через реэкспорт libre: %d, re_marker = %d\n", base_add(2, 3), re_marker());
    printf("данные из dylib: base_name = %s, base_counter = %d\n", base_name, base_counter);
    printf("слабый импорт из отсутствующей слабой библиотеки: %s\n", mid_has_ghost() ? "есть?!" : "NULL");
    printf("колбэк из dylib в программу: %d\n", mid_call(plus10, 5));

    base_tls_swap(42);
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, worker, (void *)(i + 1));
    printf("TLS в dylib:");
    for (int i = 0; i < 4; i++) { void *r; pthread_join(t[i], &r); printf(" %ld", (long)r); }
    printf(" | главный поток: %d\n", base_tls_get());

    void *h = dlopen("@executable_path/lib/plugin.dylib", RTLD_NOW);
    printf("dlopen(plugin): %s\n", h ? "ok" : dlerror());
    int (*entry)(int) = h ? (int (*)(int))dlsym(h, "plugin_entry") : NULL;
    printf("plugin_entry(3) = %d\n", entry ? entry(3) : -1);
    printf("повторный dlopen — тот же дескриптор: %d\n", dlopen("@executable_path/lib/plugin.dylib", RTLD_NOW) == h);
    printf("dlsym(RTLD_DEFAULT, mid_twice) совпадает: %d\n", dlsym(RTLD_DEFAULT, "mid_twice") == (void *)mid_twice);
    void *none = dlsym(h, "нет_такого");
    const char *err = dlerror();
    printf("dlsym несуществующего: %s, dlerror есть: %d, второй раз пусто: %d\n", none ? "нашёл?!" : "NULL", err != NULL, dlerror() == NULL);
    printf("dlopen несуществующего: %s\n", dlopen("нет_такой.dylib", RTLD_NOW) ? "открылся?!" : "NULL");
    dlerror();

    Dl_info info;
    int ok = dladdr((void *)base_add, &info);
    printf("dladdr(base_add): %d, файл libbase.dylib: %d, имя: %s\n", ok, ok && ends_with(info.dli_fname, "libbase.dylib"),
           ok && info.dli_sname ? info.dli_sname : "(нет)");
    printf("образов загружено: %u\n", _dyld_image_count());
    char path[2048];
    uint32_t size = sizeof path;
    printf("_NSGetExecutablePath: %d, оканчивается на .macho: %d\n", _NSGetExecutablePath(path, &size), ends_with(path, ".macho"));
    return 0;
}
