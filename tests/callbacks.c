/* Колбэки из нашего кода в macOS-код + статические указатели (rebase) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int order[8], norder;

__attribute__((constructor)) static void ctor(void) { order[norder++] = 1; }

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}
static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void bye1(void) { printf("atexit: bye1 (вызывается последним)\n"); }
static void bye2(void) { printf("atexit: bye2 (вызывается первым)\n"); }

/* таблица указателей в __DATA: загрузчик должен сделать rebase каждого */
static const char *names[] = { "яблоко", "груша", "абрикос", "вишня", "банан" };
static int (*cmps[])(const void *, const void *) = { cmp_int, cmp_str };
static struct { const char *name; int *ptr; } link = { "order", order };

int main(void)
{
    printf("конструктор отработал до main: %s\n", norder == 1 && order[0] == 1 ? "да" : "нет");

    int a[] = { 5, -3, 99, 0, 42, 7, -100, 8 };
    qsort(a, 8, sizeof a[0], cmps[0]);
    for (int i = 0; i < 8; i++) printf("%d ", a[i]);
    printf("\n");

    qsort(names, 5, sizeof names[0], cmps[1]);
    for (int i = 0; i < 5; i++) printf("%s ", names[i]);
    printf("\n");

    int key = 42;
    int *found = bsearch(&key, a, 8, sizeof a[0], cmp_int);
    printf("bsearch(42): индекс %d\n", found ? (int)(found - a) : -1);
    printf("link: %s -> %s\n", link.name, link.ptr == order ? "ok" : "BAD");

    atexit(bye1);
    atexit(bye2);
    return 7;
}
