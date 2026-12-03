/* Проверяем printf: SysV va_list, переполнение регистров, LP64 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static int my_log(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);   /* va_list приложения -> наш vsnprintf */
    va_end(ap);
    return r;
}

int main(void)
{
    printf("[%5d] [%-5d] [%05d] [%+d] [% d]\n", 42, 42, 42, 42, 42);
    printf("[%x] [%X] [%#x] [%o] [%#o]\n", 255, 255, 255, 8, 8);
    printf("[%ld] [%lu] [%lld]\n", 1L << 40, (unsigned long)-1, -1234567890123LL);
    printf("[%zu] [%hhd] [%hd] [%c]\n", sizeof(long), (char)300, (short)70000, 'Z');
    printf("[%s] [%.3s] [%10s] [%-10s]\n", "строка", "abcdef", "right", "left");
    printf("[%f] [%.2f] [%10.4f] [%e] [%g] [%G]\n", 3.14159, 2.71828, -1.5, 12345.678, 0.0001, 1e20);
    printf("[%*d] [%-*d] [%.*f]\n", 6, 7, 6, 7, 3, 1.23456);
    /* 10 целых и 10 дробных: часть уйдёт на стек (overflow area) */
    printf("%d %d %d %d %d %d %d %d %d %d\n", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
    printf("%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f\n",
           1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0);
    printf("%d %.1f %s %d %.1f %s %d %.1f %s %d %.1f %s %ld\n",
           1, 1.5, "a", 2, 2.5, "b", 3, 3.5, "c", 4, 4.5, "d", 5L);
    printf("100%%\n");

    char buf[16];
    int r = snprintf(buf, sizeof buf, "%s-%d", "очень длинная строка", 12345);
    printf("snprintf вернул %d, буфер '%s' (%zu)\n", r, buf, strlen(buf));
    r = sprintf(buf, "%04x", 0xbeef);
    printf("sprintf: %d '%s'\n", r, buf);
    char big[128];
    r = my_log(big, sizeof big, "vsnprintf: %d %s %.2f %ld", -7, "ok", 0.125, 9000000000L);
    printf("%s (%d)\n", big, r);

    int n = 0;
    printf("abc%n|\n", &n);
    printf("%%n = %d\n", n);
    return 0;
}
