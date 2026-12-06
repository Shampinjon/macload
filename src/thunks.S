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
SYSV_VARIADIC thunk_asprintf, impl_asprintf
SYSV_VARIADIC thunk_asprintf_l, impl_asprintf_l
SYSV_VARIADIC thunk_snprintf_l, impl_snprintf_l
SYSV_VARIADIC thunk_sscanf_l, impl_sscanf_l
SYSV_VARIADIC thunk_warn,     impl_warn
SYSV_VARIADIC thunk_warnx,    impl_warnx
SYSV_VARIADIC thunk_err,      impl_err
SYSV_VARIADIC thunk_errx,     impl_errx
SYSV_VARIADIC thunk_swprintf, impl_swprintf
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

/* exec-семейство с переменным числом аргументов (process.c) */
SYSV_VARIADIC thunk_execl,  impl_execl
SYSV_VARIADIC thunk_execlp, impl_execlp
SYSV_VARIADIC thunk_execle, impl_execle

/*
 * fork(): вызывается из macOS-кода (SysV). Сохраняем callee-saved регистры
 * SysV, rsp и адрес возврата в g_fork_ctx — потомок продолжит отсюда же
 * (fork_resume) с нулём в eax. Затем обычный Win64-вызов fork_parent().
 */
    .globl  m_fork
    .p2align 4
m_fork:
    leaq    g_fork_ctx(%rip), %rax
    movq    %rbx, 0(%rax)
    movq    %rbp, 8(%rax)
    movq    %r12, 16(%rax)
    movq    %r13, 24(%rax)
    movq    %r14, 32(%rax)
    movq    %r15, 40(%rax)
    leaq    8(%rsp), %rcx
    movq    %rcx, 48(%rax)          /* rsp после возврата */
    movq    (%rsp), %rcx
    movq    %rcx, 56(%rax)          /* адрес возврата */
    stmxcsr 64(%rax)
    fnstcw  68(%rax)
    subq    $40, %rsp               /* shadow space + выравнивание */
    call    fork_parent
    addq    $40, %rsp
    ret

/* fork_resume(ctx) — в потомке: регистры и стек как у родителя, fork() вернул 0 */
    .globl  fork_resume
    .p2align 4
fork_resume:
    movq    0(%rcx), %rbx
    movq    8(%rcx), %rbp
    movq    16(%rcx), %r12
    movq    24(%rcx), %r13
    movq    32(%rcx), %r14
    movq    40(%rcx), %r15
    ldmxcsr 64(%rcx)
    fldcw   68(%rcx)
    movq    48(%rcx), %rsp
    xorl    %eax, %eax
    jmpq    *56(%rcx)

/* call_on_stack(fn, top): вызвать fn() на другом стеке (не возвращается) */
    .globl  call_on_stack
    .p2align 4
call_on_stack:
    movq    %rdx, %rsp
    andq    $-16, %rsp
    subq    $32, %rsp
    callq   *%rcx
    ud2

/*
 * sysv_call2(f, a, b): Win64-код вызывает SysV-функцию f(a, b).
 * SysV портит rdi, rsi и xmm6-15, которые Win64 считает сохраняемыми.
 * (gcc 13 умеет это сам, но в части мест падает с internal compiler error.)
 */
    .globl  sysv_call2
    .globl  sysv_call3
    .p2align 4
sysv_call2:
sysv_call3:
    pushq   %rdi
    pushq   %rsi
    subq    $168, %rsp
    movdqu  %xmm6, 0(%rsp)
    movdqu  %xmm7, 16(%rsp)
    movdqu  %xmm8, 32(%rsp)
    movdqu  %xmm9, 48(%rsp)
    movdqu  %xmm10, 64(%rsp)
    movdqu  %xmm11, 80(%rsp)
    movdqu  %xmm12, 96(%rsp)
    movdqu  %xmm13, 112(%rsp)
    movdqu  %xmm14, 128(%rsp)
    movdqu  %xmm15, 144(%rsp)
    movq    %rcx, %rax
    movq    %rdx, %rdi
    movq    %r8, %rsi
    movq    %r9, %rdx
    callq   *%rax
    movdqu  0(%rsp), %xmm6
    movdqu  16(%rsp), %xmm7
    movdqu  32(%rsp), %xmm8
    movdqu  48(%rsp), %xmm9
    movdqu  64(%rsp), %xmm10
    movdqu  80(%rsp), %xmm11
    movdqu  96(%rsp), %xmm12
    movdqu  112(%rsp), %xmm13
    movdqu  128(%rsp), %xmm14
    movdqu  144(%rsp), %xmm15
    addq    $168, %rsp
    popq    %rsi
    popq    %rdi
    ret

/*
 * sigsetjmp/siglongjmp (и setjmp/longjmp): буфер Apple — int[38], нам хватает
 * 80 байт: callee-saved регистры SysV, rsp, адрес возврата, mxcsr, x87 CW,
 * флаг «сохранять маску» и сама маска (g_sig_blocked, signals.c).
 */
    .globl  m_sigsetjmp
    .globl  m_setjmp
    .p2align 4
m_setjmp:
    movl    $1, %esi
m_sigsetjmp:
    movq    %rbx, 0(%rdi)
    movq    %rbp, 8(%rdi)
    movq    %r12, 16(%rdi)
    movq    %r13, 24(%rdi)
    movq    %r14, 32(%rdi)
    movq    %r15, 40(%rdi)
    leaq    8(%rsp), %rcx
    movq    %rcx, 48(%rdi)
    movq    (%rsp), %rcx
    movq    %rcx, 56(%rdi)
    stmxcsr 64(%rdi)
    fnstcw  68(%rdi)
    movl    %esi, 72(%rdi)
    movl    g_sig_blocked(%rip), %eax
    movl    %eax, 76(%rdi)
    xorl    %eax, %eax
    ret

    .globl  m_siglongjmp
    .globl  m_longjmp
    .p2align 4
m_longjmp:
m_siglongjmp:
    cmpl    $0, 72(%rdi)
    je      1f
    movl    76(%rdi), %eax
    movl    %eax, g_sig_blocked(%rip)
1:  movl    %esi, %eax
    testl   %eax, %eax
    jnz     2f
    movl    $1, %eax
2:  movq    0(%rdi), %rbx
    movq    8(%rdi), %rbp
    movq    16(%rdi), %r12
    movq    24(%rdi), %r13
    movq    32(%rdi), %r14
    movq    40(%rdi), %r15
    ldmxcsr 64(%rdi)
    fldcw   68(%rdi)
    movq    48(%rdi), %rsp
    jmpq    *56(%rdi)

SYSV_VARIADIC thunk_fscanf, impl_fscanf

/*
 * Трассировка (trace.c). Переходник: r11 = запись, затем сюда.
 * Сохраняем аргументы SysV (rdi rsi rdx rcx r8 r9, al, xmm0-7),
 * trace_enter(запись, регистры) пишет журнал и возвращает адрес функции.
 */
    .globl  trace_common
    .p2align 4
trace_common:
    pushq   %rdi
    pushq   %rsi
    pushq   %rdx
    pushq   %rcx
    pushq   %r8
    pushq   %r9
    pushq   %rax
    pushq   %r11
    subq    $168, %rsp
    movdqu  %xmm0, 32(%rsp)
    movdqu  %xmm1, 48(%rsp)
    movdqu  %xmm2, 64(%rsp)
    movdqu  %xmm3, 80(%rsp)
    movdqu  %xmm4, 96(%rsp)
    movdqu  %xmm5, 112(%rsp)
    movdqu  %xmm6, 128(%rsp)
    movdqu  %xmm7, 144(%rsp)
    movq    %r11, %rcx
    leaq    168(%rsp), %rdx
    callq   trace_enter
    movq    %rax, %r10
    movdqu  32(%rsp), %xmm0
    movdqu  48(%rsp), %xmm1
    movdqu  64(%rsp), %xmm2
    movdqu  80(%rsp), %xmm3
    movdqu  96(%rsp), %xmm4
    movdqu  112(%rsp), %xmm5
    movdqu  128(%rsp), %xmm6
    movdqu  144(%rsp), %xmm7
    addq    $168, %rsp
    popq    %r11
    popq    %rax
    popq    %r9
    popq    %r8
    popq    %rcx
    popq    %rdx
    popq    %rsi
    popq    %rdi
    jmpq    *%r10

/* Сюда возвращается отслеживаемая функция: результат в rax/rdx/xmm0/xmm1 */
    .globl  trace_ret
    .p2align 4
trace_ret:
    subq    $8, %rsp                /* место под настоящий адрес возврата */
    pushq   %rax
    pushq   %rdx
    pushq   %rcx
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    subq    $128, %rsp
    movdqu  %xmm0, 32(%rsp)
    movdqu  %xmm1, 48(%rsp)
    movdqu  %xmm2, 64(%rsp)
    movdqu  %xmm3, 80(%rsp)
    movdqu  %xmm4, 96(%rsp)
    movdqu  %xmm5, 112(%rsp)
    movq    %rax, %rcx
    leaq    208(%rsp), %rdx
    callq   trace_leave
    movq    %rax, 200(%rsp)
    movdqu  32(%rsp), %xmm0
    movdqu  48(%rsp), %xmm1
    movdqu  64(%rsp), %xmm2
    movdqu  80(%rsp), %xmm3
    movdqu  96(%rsp), %xmm4
    movdqu  112(%rsp), %xmm5
    addq    $128, %rsp
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rcx
    popq    %rdx
    popq    %rax
    ret
