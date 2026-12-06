/*
 * macload — загрузчик macOS (Mach-O x86_64) программ для Windows.
 *
 *   macload [-v] [-s] программа [аргументы...]   запустить
 *   macload --dump программа                показать устройство файла
 */
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"
#include "net.h"

typedef int  (SYSV *mac_main_t)(int, char **, char **, char **);


/* ------------------------------------------------------------------ */
/* Консоль. Все строки — и наши, и программы — в UTF-8, а консоль     */
/* Windows по умолчанию в OEM-кодировке (CP866 для русской локали).    */
/* Переключаем её в UTF-8 в самом начале и возвращаем как было при     */
/* выходе: кодовая страница принадлежит консоли, а не процессу, и     */
/* иначе cmd после нас так и остался бы в UTF-8.                       */
/* ------------------------------------------------------------------ */

NOFORK static UINT g_old_out_cp, g_old_in_cp;   /* у потомков fork — свои (нулевые) */

static void console_utf8(void)
{
    UINT out = GetConsoleOutputCP(), in = GetConsoleCP();   /* 0 — консоли нет */
    if (out && out != CP_UTF8 && SetConsoleOutputCP(CP_UTF8)) g_old_out_cp = out;
    if (in && in != CP_UTF8 && SetConsoleCP(CP_UTF8)) g_old_in_cp = in;
}

void console_restore(void)
{
    tty_restore();
    if (g_old_out_cp) { SetConsoleOutputCP(g_old_out_cp); g_old_out_cp = 0; }
    if (g_old_in_cp)  { SetConsoleCP(g_old_in_cp); g_old_in_cp = 0; }
}

void macload_exit_process(int code)
{
    trace_note("=== выход с кодом %d", code);
    fflush(NULL);
    console_restore();
    ExitProcess(code);
}

/* Смерть от сигнала: потомку macload — особый код (его разберёт waitpid),
 * наверху — привычный для shell 128 + номер сигнала */
void exit_signal(int sig)
{
    trace_note("=== смерть от сигнала %d", sig);
    fflush(NULL);
    if (g_is_child) ExitProcess(0x4D4C0000u | (unsigned)sig);
    macload_exit_process(128 + sig);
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
    const char *image = NULL;
    const char *sym = dyld_symbolize(pc, &off, &image);
    if (sym) fprintf(stderr, " = %s+0x%llx в %s", sym, (unsigned long long)off, image);
    else if (image) fprintf(stderr, " в %s", image);
    else {
        char mn[MAX_PATH] = "?";
        HMODULE hm = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)(uintptr_t)pc, &hm) && hm) {
            GetModuleFileNameA(hm, mn, MAX_PATH);
            const char *b = strrchr(mn, '\\');
            fprintf(stderr, " (вне образов: %s+0x%llx)", b ? b + 1 : mn, (unsigned long long)(pc - (uint64_t)(uintptr_t)hm));
        } else fprintf(stderr, " (вне образов)");
    }
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        fprintf(stderr, ", %s по адресу %p",
                er->ExceptionInformation[0] == 0 ? "чтение" : er->ExceptionInformation[0] == 1 ? "запись" : "исполнение",
                (void *)er->ExceptionInformation[1]);
    fprintf(stderr, "\n");
    /* Кто вызвал: ищем на стеке адреса возврата в образах Mach-O и в модулях Windows */
    {
        uint64_t *sp = (uint64_t *)(uintptr_t)ep->ContextRecord->Rsp;
        int shown = 0;
        for (int i = 0; i < 4096 && shown < 8; i++) {
            uint64_t v;
            if (IsBadReadPtr(sp + i, 8)) break;
            v = sp[i];
            uint64_t o2 = 0; const char *im2 = NULL;
            const char *s2 = dyld_symbolize(v, &o2, &im2);
            if (s2) { fprintf(stderr, "  из %s+0x%llx (%s)\n", s2, (unsigned long long)o2, im2); shown++; }
            else if (im2) { fprintf(stderr, "  из %p в %s\n", (void *)(uintptr_t)v, im2); shown++; }
        }
    }
    fflush(stderr);
    exit_signal(sig);
    return EXCEPTION_EXECUTE_HANDLER;
}

void call_on_stack(void (*fn)(void), void *top) __attribute__((noreturn));


/* Аварийный тормоз: если свободная память системы (оперативная + файл подкачки) почти кончилась,
 * останавливаем процесс сами, пока Windows не повесила весь компьютер. Работает в каждом процессе vdk;
 * порог — MACLOAD_MIN_FREE_MB (по умолчанию 6 ГБ). */
static DWORD WINAPI mem_watchdog(LPVOID arg)
{
    (void)arg;
    const char *e = getenv("MACLOAD_MIN_FREE_MB");
    unsigned long long min_free = (e && *e ? (unsigned long long)atoll(e) : 6144ull) << 20;
    if (!min_free) return 0;
    for (;;) {
        Sleep(300);
        MEMORYSTATUSEX ms = { sizeof ms };
        if (!GlobalMemoryStatusEx(&ms) || ms.ullAvailPageFile >= min_free) continue;
        PROCESS_MEMORY_COUNTERS_EX pc = { sizeof pc };
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pc, sizeof pc);
        int nproc = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe = { sizeof pe };
            for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
                if (!_wcsicmp(pe.szExeFile, L"vdk.exe") || !_wcsicmp(pe.szExeFile, L"macload.exe")) nproc++;
            CloseHandle(snap);
        }
        char msg[512];
        int ml = snprintf(msg, sizeof msg,
                "\r\nvdk: свободной памяти системы осталось %llu МБ (порог %llu МБ) — останавливаю процесс, чтобы не повесить компьютер.\r\n"
                "     В этом процессе занято %llu МБ, процессов vdk сейчас: %d. Порог: MACLOAD_MIN_FREE_MB.\r\n",
                (unsigned long long)(ms.ullAvailPageFile >> 20), (unsigned long long)(min_free >> 20),
                (unsigned long long)(pc.PrivateUsage >> 20), nproc);
        DWORD wn;
        fputs(msg, stderr);
        fflush(stderr);
        /* stderr процесса мог быть перенаправлен (компоновщик под clang): пишем ещё прямо в консоль и в файл */
        HANDLE con = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (con != INVALID_HANDLE_VALUE) { WriteFile(con, msg, (DWORD)ml, &wn, NULL); CloseHandle(con); }
        const wchar_t *root = posixfs_root();
        if (root) {
            wchar_t lp[MAX_PATH * 2];
            _snwprintf(lp, MAX_PATH * 2, L"%ls\\tmp\\vdk-memstop.log", root);
            HANDLE lf = CreateFileW(lp, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
            if (lf != INVALID_HANDLE_VALUE) { WriteFile(lf, msg, (DWORD)ml, &wn, NULL); CloseHandle(lf); }
        }
        if (g_memprof) {
            memprof_dump(stderr);
            if (root) {
                wchar_t pp[MAX_PATH * 2];
                _snwprintf(pp, MAX_PATH * 2, L"%ls\\tmp\\vdk-memprof.txt", root);
                FILE *pf = _wfopen(pp, L"w");
                if (pf) { memprof_dump(pf); fclose(pf); }
            }
        }
        ExitProcess(137);
    }
}

static void program_start(void)
{
    /* конструкторы: сначала библиотеки (в порядке зависимостей), потом программа */
    dyld_run_initializers(g_run.argc, g_run.argv, g_run.envp, g_run.apple);

    mac_main_t entry = (mac_main_t)macho_entry(g_main_image);
    LOG("вызов main @ %p\n", (void *)entry);
    int r = entry(g_run.argc, g_run.argv, g_run.envp, g_run.apple);
    LOG("main вернул %d\n", r);
    libsys_exit(r);
}

/* Поток программы. Стек — в арене (vmem.c), полностью закоммиченный:
 * macOS-код не умеет «прощупывать» guard-страницы Windows по одной,
 * а fork() должен найти стек в потомке по тому же адресу. */
static DWORD WINAPI run_thread(LPVOID param)
{
    size_t size = (size_t)(uintptr_t)param;
    sig_bind_thread();
    uint8_t *lo = vm_alloc(size, PAGE_READWRITE);
    if (!lo) program_start();          /* без арены — на обычном стеке потока */
    g_stack_lo = (uintptr_t)lo;
    g_stack_hi = (uintptr_t)lo + size;
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    tib->StackBase = (void *)g_stack_hi;
    tib->StackLimit = (void *)g_stack_lo;
    call_on_stack(program_start, (void *)(g_stack_hi - 64));
}

/* Стек программы — свой (в арене), и в macOS-коде нет таблиц раскрутки
 * Windows: до «необработанного исключения» дело может не дойти. Векторный
 * обработчик вызывается первым — им и ловим падения. */
static LONG WINAPI crash_vectored(EXCEPTION_POINTERS *ep)
{
    switch (ep->ExceptionRecord->ExceptionCode) {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION: case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_STACK_OVERFLOW:
        return crash_handler(ep);
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

void install_crash_handler(void)
{
    SetUnhandledExceptionFilter(crash_handler);
    AddVectoredExceptionHandler(1, crash_vectored);
}

/* «macload bash»: имя без пути ищем в текущей папке, затем в папках песочницы,
 * как это делает shell по PATH. NULL — нигде нет. */
static const char *const g_bin_dirs[] = {
    "/usr/local/bin", "/opt/local/bin", "/usr/bin", "/bin",
    "/usr/local/sbin", "/opt/local/sbin", "/usr/sbin", "/sbin", NULL
};

static int is_file_w(const wchar_t *w)
{
    DWORD a = GetFileAttributesW(w);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static const char *find_program(const char *name)
{
    if (strchr(name, '/') || strchr(name, '\\') || (name[0] && name[1] == ':')) return name;
    wchar_t *w = u8_to_w(name);
    int here = is_file_w(w);
    free(w);
    if (here) return name;
    for (int i = 0; g_bin_dirs[i]; i++) {
        char *p = malloc(strlen(g_bin_dirs[i]) + strlen(name) + 2);
        sprintf(p, "%s/%s", g_bin_dirs[i], name);
        w = path_to_win(p);
        int ok = is_file_w(w);
        free(w);
        if (ok) return p;
        free(p);
    }
    return NULL;
}

static void usage(void)
{
    fprintf(stderr,
            "vdk %s — Vodka Opens Darwin Kernel Apps: запуск программ macOS на Windows\n\n"
            "  vdk                    открыть bash (при первом запуске предложит установить)\n"
            "  vdk программа [арг...] запустить программу macOS (git, curl, bash ...)\n"
            "  vdk install пакет      установить пакет (сборки Homebrew для Intel Mac)\n"
            "  vdk setup              установить базовый набор (bash, ls, cat ...)\n"
            "  vdk update [-y]        проверить обновление и установить (-y — без вопроса)\n"
            "  vdk channel [dev|stable]  обновляться релизами или сборками для разработки\n"
            "  vdk info программа     устройство файла, нереализованные функции\n"
            "  vdk version            версия\n"
            "  vdk help               эта справка\n\n"
            "Программа ищется в текущей папке и в песочнице (/usr/local/bin, /opt/local/bin,\n"
            "/usr/bin, /bin). Если её имя совпадает с командой vdk: vdk -- имя\n"
            "Команды работают и внутри bash. Старые ключи (--brew, --update ...) пока работают.\n",
            macload_version());
    exit(2);
}

/* vdk.exe переименовывается из macload.exe: так выглядит файл после обновления
 * старой версии (она кладёт новый файл под своим именем) */
static void rename_old_exe(void)
{
    wchar_t exe[MAX_PATH], to[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t *sl = wcsrchr(exe, L'\\');
    if (!sl || _wcsicmp(sl + 1, L"macload.exe")) return;
    wcscpy(to, exe);
    wcscpy(wcsrchr(to, L'\\') + 1, L"vdk.exe");
    if (MoveFileExW(exe, to, 0))
        fprintf(stderr, "vdk: программа теперь называется vdk (файл переименован в vdk.exe).\n"
                        "  Вместо macload пишите vdk: например, vdk update, vdk install git.\n");
}



/* «SDK» для компилятора: заголовки и libSystem.tbd -> /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk */
extern const unsigned char sdk_blob[];
extern const unsigned sdk_blob_len;
static void install_sdk(void)
{
    const wchar_t *root = posixfs_root();
    if (!root) return;
    wchar_t base[MAX_PATH * 2], mark[MAX_PATH * 2];
    swprintf(base, MAX_PATH * 2, L"%ls\\Library\\Developer\\CommandLineTools\\SDKs\\MacOSX.sdk", root);
    swprintf(mark, MAX_PATH * 2, L"%ls\\.vdk-sdk", base);
    uint32_t h = 2166136261u;                                   /* FNV-1a блоба: знак «уже поставлено» */
    for (unsigned i = 0; i < sdk_blob_len; i++) h = (h ^ sdk_blob[i]) * 16777619u;
    char want[32];
    snprintf(want, sizeof want, "%08x %u", h, sdk_blob_len);
    char have[32] = "";
    HANDLE mh = CreateFileW(mark, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (mh != INVALID_HANDLE_VALUE) { DWORD n = 0; ReadFile(mh, have, sizeof have - 1, &n, NULL); have[n] = 0; CloseHandle(mh); }
    if (!strcmp(have, want)) return;
    for (unsigned off = 0; off + 8 <= sdk_blob_len; ) {
        uint32_t pl, dl;
        memcpy(&pl, sdk_blob + off, 4); off += 4;
        char path[512];
        if (pl >= sizeof path || off + pl + 4 > sdk_blob_len) return;
        memcpy(path, sdk_blob + off, pl); path[pl] = 0; off += pl;
        memcpy(&dl, sdk_blob + off, 4); off += 4;
        if (off + dl > sdk_blob_len) return;
        wchar_t full[MAX_PATH * 3];
        int n = swprintf(full, MAX_PATH * 3, L"%ls\\", base);
        for (const char *c = path; *c && n < MAX_PATH * 3 - 2; c++) full[n++] = *c == '/' ? L'\\' : (wchar_t)(unsigned char)*c;
        full[n] = 0;
        for (wchar_t *c = full + wcslen(root) + 1; *c; c++)          /* создать каталоги по пути */
            if (*c == L'\\') { *c = 0; CreateDirectoryW(full, NULL); *c = L'\\'; }
        HANDLE f = CreateFileW(full, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD w;
        WriteFile(f, sdk_blob + off, dl, &w, NULL);
        CloseHandle(f);
        off += dl;
    }
    mh = CreateFileW(mark, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (mh != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(mh, want, (DWORD)strlen(want), &w, NULL); CloseHandle(mh); }
}

/* Скрипт tools/port.sh -> /opt/local/bin/port (MacPorts-совместимая команда) */
static const char port_script[] =
"#!/bin/sh\n"
"# port — MacPorts-совместимая команда песочницы vdk: ставит пакеты через `vdk install`\n"
"while [ $# -gt 0 ]; do\n"
"    case \"$1\" in -*) shift ;; *) break ;; esac\n"
"done\n"
"cmd=$1\n"
"[ $# -gt 0 ] && shift\n"
"case \"$cmd\" in\n"
"install)\n"
"    rc=0\n"
"    for p in \"$@\"; do\n"
"        case \"$p\" in\n"
"        +* | -* | *=*) ;;\n"
"        *) \"${VDK_EXE:-vdk}\" install \"$p\" || rc=$? ;;\n"
"        esac\n"
"    done\n"
"    exit $rc ;;\n"
"installed)\n"
"    # весь список — одной записью: если читатель (GNU grep > /dev/null) закроет pipe на первой же строке,\n"
"    # мы уже закончили писать и не получим SIGPIPE (иначе `set -o pipefail` в скрипте считает порт непоставленным)\n"
"    out=\n"
"    for f in /opt/local/var/vdk/*.contents; do\n"
"        [ -e \"$f\" ] || continue\n"
"        b=${f##*/}\n"
"        out=\"$out  ${b%.contents} @installed (active)\n"
"\"\n"
"    done\n"
"    if [ -n \"$out\" ]; then\n"
"        printf 'The following ports are currently installed:\\n%s' \"$out\"\n"
"    else\n"
"        echo \"None of the specified ports are installed.\"\n"
"    fi\n"
"    exit 0 ;;\n"
"version) echo \"Version: 2.10.0\" ;;\n"
"selfupdate | sync | clean | upgrade | select | reclaim | rev-upgrade | \"\") exit 0 ;;\n"
"*) echo \"port: command '$cmd' is not supported in vdk\" >&2; exit 1 ;;\n"
"esac\n";
static void install_port_script(void)
{
    const wchar_t *root = posixfs_root();
    if (!root) return;
    wchar_t path[MAX_PATH + 40];
    swprintf(path, MAX_PATH + 40, L"%ls\\opt", root); CreateDirectoryW(path, NULL);
    wcscat(path, L"\\local"); CreateDirectoryW(path, NULL);
    wcscat(path, L"\\bin"); CreateDirectoryW(path, NULL);
    wcscat(path, L"\\port");
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        static char b[sizeof port_script + 8];
        DWORD n = 0;
        ReadFile(h, b, sizeof b, &n, NULL);
        CloseHandle(h);
        if (n == sizeof port_script - 1 && !memcmp(b, port_script, n)) return;
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    }
    h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, port_script, sizeof port_script - 1, &w, NULL);
    CloseHandle(h);
}

/* /usr/bin/vdk в песочнице: команды vdk работают внутри bash */
static void install_vdk_wrapper(void)
{
    wchar_t exe[MAX_PATH], path[MAX_PATH + 32];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    for (wchar_t *c = exe; *c; c++) if (*c == L'\\') *c = L'/';   /* с «/» bash запускает путь напрямую, а не ищет по PATH */
    SetEnvironmentVariableW(L"VDK_EXE", exe);
    const wchar_t *root = posixfs_root();
    if (!root) return;
    swprintf(path, MAX_PATH + 32, L"%ls\\usr\\bin", root);
    CreateDirectoryW(path, NULL);
    wcscat(path, L"\\vdk");
    static const char text[] = "#!/bin/sh\nexec \"$VDK_EXE\" \"$@\"\n";
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        char b[64] = "";
        DWORD n = 0;
        ReadFile(h, b, sizeof b - 1, &n, NULL);
        CloseHandle(h);
        if (n == sizeof text - 1 && !memcmp(b, text, n)) return;
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    }
    h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, text, sizeof text - 1, &w, NULL);
    CloseHandle(h);
}


/* Программы macOS, встроенные в .exe (tools/sudo.c, tools/sysctl.c, tools/sw_vers.c): ставим в песочницу,
 * если их нет или они устарели. /usr защищён от программ — rm их не сотрёт. */
extern const unsigned char sudo_macho[], sysctl_macho[], sw_vers_macho[], sysutils_macho[];
extern const unsigned sudo_macho_len, sysctl_macho_len, sw_vers_macho_len, sysutils_macho_len;
static void install_builtin(const wchar_t *dir, const wchar_t *name, const unsigned char *data, unsigned len)
{
    const wchar_t *root = posixfs_root();
    if (!root) return;
    wchar_t path[MAX_PATH * 2];
    _snwprintf(path, MAX_PATH * 2, L"%ls\\usr", root);
    CreateDirectoryW(root, NULL);
    CreateDirectoryW(path, NULL);
    wcscat(path, L"\\");
    wcscat(path, dir);
    CreateDirectoryW(path, NULL);
    wcscat(path, L"\\");
    wcscat(path, name);
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        int same = 0;
        LARGE_INTEGER sz;
        if (GetFileSizeEx(h, &sz) && sz.QuadPart == len) {
            unsigned char *b = malloc(len);
            DWORD got = 0;
            same = b && ReadFile(h, b, len, &got, NULL) && got == len && !memcmp(b, data, len);
            free(b);
        }
        CloseHandle(h);
        if (same) return;
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    }
    h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, data, len, &w, NULL);
    CloseHandle(h);
}
static void install_sudo(void)
{
    install_builtin(L"bin", L"sudo", sudo_macho, sudo_macho_len);
    install_builtin(L"sbin", L"sysctl", sysctl_macho, sysctl_macho_len);
    install_builtin(L"bin", L"sw_vers", sw_vers_macho, sw_vers_macho_len);
    static const wchar_t *const su[] = { L"xcode-select", L"arch", L"caffeinate", L"open", L"system_profiler", L"plutil", L"xcrun" };
    for (int i = 0; i < 7; i++) install_builtin(L"bin", su[i], sysutils_macho, sysutils_macho_len);
}

int main(void)
{
    int argc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);

    /* Потомок fork(): память придёт от родителя, ничего не инициализируем */
    if (argc >= 2 && !wcscmp(wargv[1], L"--fork-child")) {
        install_crash_handler();
        return fork_child_main(0, NULL);
    }

    /* Арена по фиксированному адресу: с этого момента вся наша память там */
    if (vm_init(0) == 0) vm_activate();
    else LOG("арена не зарезервирована: fork() недоступен\n");

    console_utf8();
    atexit(console_restore);
    SetConsoleCtrlHandler(ctrl_handler, TRUE);

    /* argv mingw — в ANSI-кодировке; берём UTF-16 и переводим в UTF-8 */
    char **argv = calloc(argc + 1, sizeof(char *));
    for (int k = 0; k < argc; k++) argv[k] = w_to_u8(wargv[k]);
    LocalFree(wargv);

    update_cleanup();
    /* --version по-старому: «macload X» — так её читает --update у версий до 0.0.6 */
    if (argc >= 2 && !strcmp(argv[1], "--version")) { printf("macload %s\n", macload_version_full()); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "version")) { printf("vdk %s\n", macload_version_full()); return 0; }
    if (argc >= 2 && (!strcmp(argv[1], "help") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) usage();
    rename_old_exe();
    if (argc >= 2 && (!strcmp(argv[1], "--channel") || !strcmp(argv[1], "channel")))
        return update_channel(argc >= 3 ? argv[2] : NULL);
    if (argc >= 2 && !strcmp(argv[1], "--check-update")) return update_check();
    if (argc >= 2 && !strcmp(argv[1], "update"))
        return update_install(argc >= 3 && !strcmp(argv[2], "-y"));
    if (!posixfs_root_safe()) {
        char *r = posixfs_root() ? w_to_u8(posixfs_root()) : "?";
        fprintf(stderr, "vdk: папка песочницы %s накрывает диск или папки Windows.\n"
                        "  Укажите в MACLOAD_ROOT отдельную папку, например C:\\macload-root.\n", r);
        return 1;
    }
    {   /* защита от бесконечного размножения процессов (скрипт -> скрипт -> ...) */
        wchar_t dv[16];
        DWORD dn = GetEnvironmentVariableW(L"MACLOAD_DEPTH", dv, 16);
        long depth = dn && dn < 16 ? wcstol(dv, NULL, 10) : 0;
        if (depth >= 200) {
            fprintf(stderr, "vdk: цепочка вложенных запусков процессов слишком глубокая (%ld) — остановлено, похоже на зацикливание\n", depth);
            return 126;
        }
        swprintf(dv, 16, L"%ld", depth + 1);
        SetEnvironmentVariableW(L"MACLOAD_DEPTH", dv);
    }
    if (!GetEnvironmentVariableW(L"MACLOAD_CHILD", NULL, 0)) {
        install_sudo(); install_vdk_wrapper(); install_port_script(); install_sdk();   /* верхний запуск */
        wchar_t sid[16];                          /* «окно»: общая метка пароля sudo для всех подоболочек */
        swprintf(sid, 16, L"%lu", (unsigned long)GetCurrentProcessId());
        if (!GetEnvironmentVariableW(L"MACLOAD_SESSION", NULL, 0)) SetEnvironmentVariableW(L"MACLOAD_SESSION", sid);
    }
    if (argc >= 2 && (!strcmp(argv[1], "install") || !strcmp(argv[1], "--brew"))) {
        if (argc < 3) { fprintf(stderr, "vdk: укажите пакет: vdk install git\n"); return 2; }
        return !strcmp(argv[1], "install") ? pkg_install(argv[2]) : brew_install(argv[2]);
    }
    if (argc >= 2 && (!strcmp(argv[1], "setup") || !strcmp(argv[1], "--setup"))) return brew_setup();
    if (argc >= 2 && !strcmp(argv[1], "info")) {                 /* vdk info программа = --dump */
        if (argc < 3) { fprintf(stderr, "vdk: укажите программу: vdk info git\n"); return 2; }
        static char *info_argv[4];
        info_argv[0] = argv[0]; info_argv[1] = "--dump"; info_argv[2] = argv[2];
        argv = info_argv; argc = 3;
    }

    /* Без аргументов (например, двойной щелчок): открыть bash, а если его ещё нет —
     * предложить поставить базовый набор */
    if (argc == 1) {
        if (!find_program("bash")) {
            printf("vdk %s — запуск программ macOS на Windows.\n\n"
                   "Программы работают в песочнице (папка root рядом с vdk.exe). Внутри неё они\n"
                   "могут удалять и менять файлы так же, как на Mac: команда вроде rm -rf сотрёт\n"
                   "данные песочницы без возврата. Ответственность за потерянные файлы и данные\n"
                   "программ несёте исключительно вы. Файлы Windows вне песочницы программы\n"
                   "могут только читать, а /bin, /sbin и /usr (кроме /usr/local) защищены.\n\n"
                   "В песочнице пока нет bash. Установить базовый набор из Homebrew\n"
                   "(bash и основные команды, несколько десятков МБ)? [Д/н] ", macload_version());
            fflush(stdout);
            char ans[64] = "";
            if (!fgets(ans, sizeof ans, stdin)) ans[0] = 0;
            if (ans[0] == 'n' || ans[0] == 'N' || !strncmp(ans, "н", 2) || !strncmp(ans, "Н", 2)) { usage(); }
            if (brew_setup() != 0) {
                printf("Нажмите Enter, чтобы закрыть окно.");
                fflush(stdout);
                fgets(ans, sizeof ans, stdin);
                return 1;
            }
        }
        static char *shell_argv[3];
        shell_argv[0] = argv[0];
        shell_argv[1] = "bash";
        argv = shell_argv;
        argc = 2;
    }
    if (argc >= 2 && !strcmp(argv[1], "--update"))
        return update_install(argc >= 3 && !strcmp(argv[2], "-y"));

    int i = 1, dump = 0;
    const char *argv0 = NULL;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-v")) g_verbose = 1;
        else if (!strcmp(argv[i], "--argv0") && i + 1 < argc) argv0 = argv[++i];
        else if (!strcmp(argv[i], "-s")) g_force_slide = 1;
        else if (!strcmp(argv[i], "--dump")) dump = 1;
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else usage();
    }
    if (i >= argc) usage();
    const char *path = find_program(argv[i]);
    if (!path) {
        fprintf(stderr, "vdk: программа «%s» не найдена ни в текущей папке, ни в песочнице\n"
                        "  (/usr/local/bin, /opt/local/bin, /usr/bin, /bin, ...).\n"
                        "  Установить её из Homebrew: vdk install %s\n", argv[i], argv[i]);
        return 127;
    }
    if (path != argv[i] && !argv0) argv0 = argv[i];     /* argv[0] — как набрали: «bash» */

    if (dump) { dyld_dump(path); return 0; }

    trace_init();                             /* MACLOAD_TRACE=1 */
    if (!dyld_load_main(path)) return 1;      /* программа и все её .dylib */
    if (dyld_prepare() < 0) return 1;        /* привязки, TLS, права страниц */
    libsys_init();
    install_crash_handler();

    /* Запущены снаружи песочницы — начинаем в домашней папке песочницы. Путь к
     * программе в argv[0] делаем полным: по относительному она бы себя не нашла. */
    if (!g_is_child && !getenv("MACLOAD_KEEP_CWD") && posixfs_enter_sandbox()) {
        LOG("текущая папка — домашняя папка песочницы\n");
        if (!argv0 && path[0] != '/') {
            char *full = w_to_u8(g_main_image->path_w);
            for (char *c = full; *c; c++) if (*c == '\\') *c = '/';
            argv[i] = full;
        }
    }

    /* argv программы: путь к ней и её аргументы */
    g_run.argc = argc - i;
    g_run.argv = &argv[i];
    if (argv0) argv[i] = (char *)argv0;   /* exec: argv[0] не обязан совпадать с путём */
    g_run.envp = libsys_environ();
    static char exe[MAX_PATH + 32];
    snprintf(exe, sizeof exe, "executable_path=%s", path);
    g_run.apple[0] = exe;
    g_run.apple[1] = NULL;

    /* Отдельный поток с полностью закоммиченным стеком: macOS-код не умеет
     * «прощупывать» guard-страницы Windows по одной, поэтому заранее
     * выделяем весь стек (8 МБ — как на macOS по умолчанию). */
    SIZE_T stack = g_main_image->stacksize ? g_main_image->stacksize : (8u << 20);
    CloseHandle(CreateThread(NULL, 64 * 1024, mem_watchdog, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL));
    HANDLE t = CreateThread(NULL, vm_base() ? (1u << 20) : stack, run_thread, (LPVOID)(uintptr_t)stack, 0, NULL);
    if (!t) {
        DWORD e = GetLastError();
        MEMORYSTATUSEX ms = { sizeof ms };
        PROCESS_MEMORY_COUNTERS_EX pc = { sizeof pc };
        GlobalMemoryStatusEx(&ms);
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pc, sizeof pc);
        fprintf(stderr, "vdk: CreateThread: %lu (лимит памяти системы %llu МБ, свободно %llu МБ; в этом процессе занято %llu МБ; арена %p, стек %llu КБ)\n",
                e, (unsigned long long)(ms.ullTotalPageFile >> 20), (unsigned long long)(ms.ullAvailPageFile >> 20),
                (unsigned long long)(pc.PrivateUsage >> 20), (void *)vm_base(), (unsigned long long)(stack >> 10));
        return 1;
    }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(t, &code);
    return (int)code;
}
