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
 * tlv_get_addr: адрес TLS-переменной текущего потока.
 * rdi = дескриптор, результат в rax. Особое соглашение Darwin:
 * вызывающий код рассчитывает, что сохранятся ВСЕ регистры, кроме rax
 * (clang не сохраняет вокруг этого вызова даже rcx/rdx/rsi/r8-r11).
 * Поэтому сохраняем всё сами и зовём обычную Win64-функцию tlv_lookup.
 */
    .globl  m_tlv_get_addr
    .p2align 4
m_tlv_get_addr:
    pushq   %rcx
    pushq   %rdx
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11                    /* 8 push: rsp ≡ 8 (mod 16)              */
    subq    $168, %rsp              /* 32 shadow + 8×16 XMM + 8 выравнивание  */
    movdqa  %xmm0, 32(%rsp)
    movdqa  %xmm1, 48(%rsp)
    movdqa  %xmm2, 64(%rsp)
    movdqa  %xmm3, 80(%rsp)
    movdqa  %xmm4, 96(%rsp)
    movdqa  %xmm5, 112(%rsp)
    movdqa  %xmm6, 128(%rsp)
    movdqa  %xmm7, 144(%rsp)
    movq    %rdi, %rcx              /* Win64: первый аргумент в rcx */
    call    tlv_lookup
    movdqa  32(%rsp), %xmm0
    movdqa  48(%rsp), %xmm1
    movdqa  64(%rsp), %xmm2
    movdqa  80(%rsp), %xmm3
    movdqa  96(%rsp), %xmm4
    movdqa  112(%rsp), %xmm5
    movdqa  128(%rsp), %xmm6
    movdqa  144(%rsp), %xmm7
    addq    $168, %rsp
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rdx
    popq    %rcx
    ret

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
