/* TLS: __thread и _Thread_local, в т.ч. с начальными значениями и указателями */
#include <stdio.h>
#include <string.h>
#include <pthread.h>

static __thread int counter = 100;                 /* __thread_data */
static __thread char name[32];                     /* __thread_bss  */
static _Thread_local const char *greeting = "привет";   /* указатель в шаблоне: rebase */
static _Thread_local _Alignas(64) double aligned_val = 2.5;
static __thread long big[1000];

static int sum_tls(void) { int s = 0; for (int i = 0; i < 1000; i++) s += (int)big[i]; return s; }

static void *worker(void *arg)
{
    long id = (long)arg;
    int start = counter;                        /* у нового потока — исходное значение */
    counter += (int)id;
    snprintf(name, sizeof name, "поток-%ld", id);
    for (int i = 0; i < 1000; i++) big[i] = id;
    int aligned = ((unsigned long)&aligned_val % 64) == 0;
    static char out[8][128];
    snprintf(out[id], sizeof out[id], "%s: start=%d counter=%d greeting=%s sum=%d align64=%d val=%.1f",
             name, start, counter, greeting, sum_tls(), aligned, aligned_val * id);
    return out[id];
}

int main(void)
{
    counter = 1;                                /* меняем у главного — потоки не видят */
    strcpy(name, "главный");
    greeting = "изменено в main";

    pthread_t t[8];
    for (long i = 0; i < 8; i++) pthread_create(&t[i], NULL, worker, (void *)i);
    for (int i = 0; i < 8; i++) { void *r; pthread_join(t[i], &r); puts((char *)r); }
    printf("главный: name=%s counter=%d greeting=%s\n", name, counter, greeting);
    return 0;
}
