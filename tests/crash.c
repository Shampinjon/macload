#include <stdio.h>
__attribute__((noinline)) void walk_bad_pointer(int *p) { printf("сейчас упадём...\n"); *p = 1; }
int main(void) { walk_bad_pointer((int *)16); return 0; }
