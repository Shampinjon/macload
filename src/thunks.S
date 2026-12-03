/*
 * thunks.S — переходники между System V (macOS) и Win64.
 *
 * SYSV_VARIADIC: вход для вариадических функций (printf и т.п.).
 * Вызывающий macOS-код положил аргументы в rdi,rsi,rdx,rcx,r8,r9 и xmm0-7,
 * остальное — на стек. Мы сохраняем регистры в «register save area» ровно
 * так, как это делает va_start в SysV (6×8 байт GPR, затем 8×16 байт XMM),
 * и вызываем обычную Win64-функцию impl(regs, overflow_area).
 * Win64-callee сохраняет надмножество регистров, которые SysV считает
 * callee-saved, так что вызывать её отсюда безопасно.
 */
    .text

.macro SYSV_VARIADIC name, impl
    .globl \name
    .p2align 4
\name:
    pushq   %rbp
    movq    %rsp, %rbp
    subq    $224, %rsp              /* 32 shadow + 16 pad + 176 save area, кратно 16 */
    movq    %rdi, 48(%rsp)
    movq    %rsi, 56(%rsp)
    movq    %rdx, 64(%rsp)
    movq    %rcx, 72(%rsp)
    movq    %r8,  80(%rsp)
    movq    %r9,  88(%rsp)
    movaps  %xmm0, 96(%rsp)
    movaps  %xmm1, 112(%rsp)
    movaps  %xmm2, 128(%rsp)
    movaps  %xmm3, 144(%rsp)
    movaps  %xmm4, 160(%rsp)
    movaps  %xmm5, 176(%rsp)
    movaps  %xmm6, 192(%rsp)
    movaps  %xmm7, 208(%rsp)
    leaq    48(%rsp), %rcx          /* arg1: register save area */
    leaq    16(%rbp), %rdx          /* arg2: аргументы на стеке  */
    call    \impl
    leave
    ret
.endm

SYSV_VARIADIC thunk_printf,   impl_printf
SYSV_VARIADIC thunk_fprintf,  impl_fprintf
SYSV_VARIADIC thunk_sprintf,  impl_sprintf
SYSV_VARIADIC thunk_snprintf, impl_snprintf
SYSV_VARIADIC thunk_dprintf,  impl_dprintf
SYSV_VARIADIC thunk_sscanf,   impl_sscanf
SYSV_VARIADIC thunk_sprintf_chk,  impl_sprintf_chk
SYSV_VARIADIC thunk_snprintf_chk, impl_snprintf_chk

/*
 * ___chkstk_darwin: clang на macOS вызывает его для кадров > 4 КБ.
 * rax = размер кадра. Нужно «потрогать» каждую страницу стека сверху вниз,
 * не меняя ни одного регистра и не сдвигая rsp (в отличие от __chkstk Windows).
 */
    .globl  m_chkstk_darwin
    .p2align 4
m_chkstk_darwin:
    pushq   %rcx
    pushq   %rax
    leaq    24(%rsp), %rcx          /* rsp вызывающего до call */
1:  cmpq    $0x1000, %rax
    jb      2f
    subq    $0x1000, %rcx
    testq   %rcx, (%rcx)
    subq    $0x1000, %rax
    jmp     1b
2:  subq    %rax, %rcx
    testq   %rcx, (%rcx)
    popq    %rax
    popq    %rcx
    ret
