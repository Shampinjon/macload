/*
 * macload — загрузчик macOS (Mach-O x86_64) программ для Windows.
 *
 *   macload [-v] [-s] программа [аргументы...]   запустить
 *   macload --dump программа                показать устройство файла
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

typedef int  (SYSV *mac_main_t)(int, char **, char **, char **);
typedef void (SYSV *mac_init_t)(int, char **, char **, char **);

static macho_image g_img;

/* ------------------------------------------------------------------ */
/* Консоль. Все строки — и наши, и программы — в UTF-8, а консоль     */
/* Windows по умолчанию в OEM-кодировке (CP866 для русской локали).    */
/* Переключаем её в UTF-8 в самом начале и возвращаем как было при     */
/* выходе: кодовая страница принадлежит консоли, а не процессу, и     */
/* иначе cmd после нас так и остался бы в UTF-8.                       */
/* ------------------------------------------------------------------ */

static UINT g_old_out_cp, g_old_in_cp;

static void console_utf8(void)
{
    UINT out = GetConsoleOutputCP(), in = GetConsoleCP();   /* 0 — консоли нет */
    if (out && out != CP_UTF8 && SetConsoleOutputCP(CP_UTF8)) g_old_out_cp = out;
    if (in && in != CP_UTF8 && SetConsoleCP(CP_UTF8)) g_old_in_cp = in;
}

void console_restore(void)
{
    if (g_old_out_cp) { SetConsoleOutputCP(g_old_out_cp); g_old_out_cp = 0; }
    if (g_old_in_cp)  { SetConsoleCP(g_old_in_cp); g_old_in_cp = 0; }
}

void macload_exit_process(int code)
{
    fflush(NULL);
    console_restore();
    ExitProcess(code);
}

static BOOL WINAPI ctrl_handler(DWORD type)
{
    (void)type;
    console_restore();     /* Ctrl+C / закрытие окна */
    return FALSE;          /* дальше — стандартная обработка (завершение) */
}

static struct {
    int argc;
    char **argv, **envp, *apple[2];
} g_run;

static const char *exc_name(DWORD code, int *sig)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:      *sig = 11; return "EXC_BAD_ACCESS (SIGSEGV)";
    case EXCEPTION_ILLEGAL_INSTRUCTION:   *sig = 4;  return "EXC_BAD_INSTRUCTION (SIGILL)";
    case EXCEPTION_PRIV_INSTRUCTION:      *sig = 4;  return "EXC_BAD_INSTRUCTION (SIGILL)";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:    *sig = 8;  return "EXC_ARITHMETIC (SIGFPE)";
    case EXCEPTION_STACK_OVERFLOW:        *sig = 11; return "stack overflow (SIGSEGV)";
    case EXCEPTION_BREAKPOINT:            *sig = 5;  return "EXC_BREAKPOINT (SIGTRAP)";
    default:                              *sig = 6;  return "exception";
    }
}

/* Падение внутри macOS-кода: печатаем, где именно, с учётом символов Mach-O */
static LONG WINAPI crash_handler(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    int sig;
    const char *what = exc_name(er->ExceptionCode, &sig);
    uint64_t pc = (uint64_t)(uintptr_t)er->ExceptionAddress, off = 0;

    fflush(stdout);
    fprintf(stderr, "\nmacload: %s (code 0x%08lx) at %p", what, er->ExceptionCode, (void *)(uintptr_t)pc);
    const char *sym = macho_symbolize(&g_img, pc, &off);
    if (sym) fprintf(stderr, " = %s+0x%llx", sym, (unsigned long long)off);
    else if (pc >= (uint64_t)(uintptr_t)g_img.base && pc < (uint64_t)(uintptr_t)g_img.base + (g_img.vm_hi - g_img.vm_lo))
        fprintf(stderr, " = vm 0x%llx", (unsigned long long)(pc - g_img.slide));
    else
        fprintf(stderr, " (вне образа: в macload/CRT)");
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        fprintf(stderr, ", %s по адресу %p",
                er->ExceptionInformation[0] == 0 ? "чтение" : er->ExceptionInformation[0] == 1 ? "запись" : "исполнение",
                (void *)er->ExceptionInformation[1]);
    fprintf(stderr, "\n");
    fflush(stderr);
    macload_exit_process(128 + sig);
    return EXCEPTION_EXECUTE_HANDLER;
}

static DWORD WINAPI run_thread(LPVOID unused)
{
    (void)unused;
    void *inits[256];
    int n = macho_init_funcs(&g_img, inits, 256);
    for (int i = 0; i < n; i++) {
        LOG("инициализатор %p\n", inits[i]);
        ((mac_init_t)inits[i])(g_run.argc, g_run.argv, g_run.envp, g_run.apple);
    }

    mac_main_t entry = (mac_main_t)macho_entry(&g_img);
    LOG("вызов main @ %p\n", (void *)entry);
    int r = entry(g_run.argc, g_run.argv, g_run.envp, g_run.apple);
    LOG("main вернул %d\n", r);
    libsys_exit(r);
}

static void usage(void)
{
    fprintf(stderr,
            "macload %s — запуск macOS (Mach-O x86_64) программ на Windows\n"
            "  macload [-v] [-s] программа [аргументы...]\n"
            "    -v  подробный лог загрузки\n"
            "    -s  загрузить не по родному адресу (проверка rebase)\n"
            "  macload --dump программа     устройство файла, нереализованные функции\n"
            "  macload --version            версия\n"
            "  macload --check-update       проверить, есть ли новая версия\n"
            "  macload --update [-y]        скачать и установить новую версию\n",
            macload_version());
    exit(2);
}

int main(void)
{
    console_utf8();
    atexit(console_restore);
    SetConsoleCtrlHandler(ctrl_handler, TRUE);

    /* argv mingw — в ANSI-кодировке; берём UTF-16 и переводим в UTF-8 */
    int argc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = calloc(argc + 1, sizeof(char *));
    for (int k = 0; k < argc; k++) argv[k] = w_to_u8(wargv[k]);
    LocalFree(wargv);

    update_cleanup();
    if (argc >= 2 && !strcmp(argv[1], "--version")) { printf("macload %s\n", macload_version()); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "--check-update")) return update_check();
    if (argc >= 2 && !strcmp(argv[1], "--update"))
        return update_install(argc >= 3 && !strcmp(argv[2], "-y"));

    int i = 1, dump = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-v")) g_verbose = 1;
        else if (!strcmp(argv[i], "-s")) g_force_slide = 1;
        else if (!strcmp(argv[i], "--dump")) dump = 1;
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else usage();
    }
    if (i >= argc) usage();
    const char *path = argv[i];

    if (macho_parse(&g_img, path) < 0) return 1;
    if (dump) { macho_dump(&g_img); return 0; }

    if (macho_map(&g_img) < 0) return 1;
    if (macho_fixup(&g_img) < 0) return 1;
    if (macho_setup_tlv(&g_img) < 0) return 1;
    if (macho_protect(&g_img) < 0) return 1;
    libsys_init();
    SetUnhandledExceptionFilter(crash_handler);

    /* argv программы: путь к ней и её аргументы */
    g_run.argc = argc - i;
    g_run.argv = &argv[i];
    g_run.envp = libsys_environ();
    static char exe[MAX_PATH + 32];
    snprintf(exe, sizeof exe, "executable_path=%s", path);
    g_run.apple[0] = exe;
    g_run.apple[1] = NULL;

    /* Отдельный поток с полностью закоммиченным стеком: macOS-код не умеет
     * «прощупывать» guard-страницы Windows по одной, поэтому заранее
     * выделяем весь стек (8 МБ — как на macOS по умолчанию). */
    SIZE_T stack = g_img.stacksize ? g_img.stacksize : (8u << 20);
    HANDLE t = CreateThread(NULL, stack, run_thread, NULL, 0, NULL);
    if (!t) { fprintf(stderr, "macload: CreateThread: %lu\n", GetLastError()); return 1; }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(t, &code);
    return (int)code;
}
