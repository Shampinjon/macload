/* вызов функции, которой нет в нашей libSystem */
#include <stdio.h>
int swapon(const char *);
int main(void) { printf("до swapon\n"); fflush(stdout); return swapon("/dev/null"); }
