/* вызов функции, которой нет в нашей libSystem */
#include <stdio.h>
int fork(void);
int main(void) { printf("до fork\n"); fflush(stdout); return fork(); }
