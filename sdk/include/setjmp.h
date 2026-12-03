#ifndef _MACLOAD_SETJMP_H
#define _MACLOAD_SETJMP_H
typedef int jmp_buf[37];
typedef int sigjmp_buf[37 + 1];
int  setjmp(jmp_buf);
void longjmp(jmp_buf, int) __attribute__((noreturn));
int  sigsetjmp(sigjmp_buf, int);
void siglongjmp(sigjmp_buf, int) __attribute__((noreturn));
#endif
