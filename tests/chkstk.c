/* Только для macload: зовём ___chkstk_darwin так, как это делает Apple clang
 * для кадров > 4 КБ (upstream clang эти вызовы для Darwin не генерирует).
 * Контракт: rax = размер, все регистры сохраняются, rsp не меняется. */
#include <stdio.h>
int main(void)
{
    long size = 0x40000, after;
    __asm__ volatile(
        "movq %1, %%rax\n\t"
        "call ____chkstk_darwin\n\t"
        "subq %%rax, %%rsp\n\t"
        "movq $1, (%%rsp)\n\t"        /* самая нижняя страница нового кадра */
        "addq %%rax, %%rsp\n\t"
        "movq %%rax, %0"
        : "=r"(after) : "r"(size) : "rax", "memory");
    printf("chkstk: rax до=%#lx после=%#lx\n", size, after);
    return 0;
}
