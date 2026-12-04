/*
 * trace.c — трассировка вызовов: MACLOAD_TRACE=1.
 *
 * Каждый импорт программы macOS (вызов в нашу libSystem или в другую
 * библиотеку) получает переходник: он пишет в журнал имя функции и первые
 * аргументы, а при возврате — результат и errno. Журнал — по файлу на
 * процесс: <песочница>\tmp\macload-trace-<pid>.log, без буферизации, чтобы
 * последние строки сохранились при зависании и падении.
 *
 * Возврат перехватываем подменой адреса возврата; настоящие адреса лежат
 * в теневом стеке потока (в арене — переживает fork). Если кадры бросили
 * через longjmp, лишние записи снимаются по значению rsp.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "loader.h"

void trace_common(void);    /* thunks.S */
void trace_ret(void);

int g_trace;

typedef struct { const char *name; void *target; uint8_t hook_ret, strarg; } trace_entry;
typedef struct { uintptr_t slot; void *ret; trace_entry *e; } trace_frame;
#define TR_DEPTH 2048
typedef struct { int n; trace_frame f[TR_DEPTH]; } trace_stack;

#define TR_MAX 65536
static trace_entry *g_ents;
static int g_nents;
static uint8_t *g_stubs;
static struct { void *target; int idx; } *g_hash;    /* TR_MAX*2 ячеек */
static HANDLE g_fh = INVALID_HANDLE_VALUE;
static DWORD g_fh_pid;
static CRITICAL_SECTION g_lock;
static DWORD g_tls = TLS_OUT_OF_INDEXES;

static void tr_open(void)
{
    g_fh_pid = GetCurrentProcessId();
    if (!posixfs_root()) return;
    wchar_t path[1024];
    _snwprintf(path, 1024, L"%ls\\tmp", posixfs_root());
    CreateDirectoryW(path, NULL);
    _snwprintf(path, 1024, L"%ls\\tmp\\macload-trace-%lu.log", posixfs_root(), (unsigned long)g_fh_pid);
    g_fh = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
}

static void tr_write(const char *s, int n)
{
    if (g_fh_pid != GetCurrentProcessId()) {          /* потомок fork: свой файл */
        InitializeCriticalSection(&g_lock);
        g_tls = TlsAlloc();
        tr_open();
    }
    if (g_fh == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(g_fh, s, (DWORD)n, &w, NULL);
}

void trace_note(const char *fmt, ...)
{
    if (!g_trace) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    DWORD e = GetLastError();
    tr_write(buf, n);
    SetLastError(e);
}

/* Функции, у которых аргумент — строка (номер аргумента + 1) */
static const struct { const char *name; int arg; } g_strfn[] = {
    {"open", 1}, {"openat", 2}, {"stat", 1}, {"lstat", 1}, {"fstatat", 2}, {"access", 1}, {"faccessat", 2},
    {"execve", 1}, {"execv", 1}, {"execvp", 1}, {"posix_spawn", 2}, {"posix_spawnp", 2}, {"fopen", 1},
    {"getenv", 1}, {"opendir", 1}, {"chdir", 1}, {"mkdir", 1}, {"unlink", 1}, {"rmdir", 1}, {"rename", 1},
    {"readlink", 1}, {"realpath", 1}, {"dlopen", 1}, {"dlsym", 2}, {"getaddrinfo", 1}, {"gethostbyname", 1},
    {"setenv", 1}, {"putenv", 1}, {"strerror", 0}, {"perror", 1}, {"puts", 1}, {"fputs", 1}, {"system", 1},
    {"popen", 1}, {"mkstemp", 1}, {"chmod", 1}, {"utimes", 1}, {"symlink", 1}, {"link", 1},
    {NULL, 0}
};

static int strarg_of(const char *name)
{
    char base[64];
    const char *s = name[0] == '_' ? name + 1 : name;
    size_t n = strcspn(s, "$");
    if (n >= sizeof base) return 0;
    memcpy(base, s, n);
    base[n] = 0;
    if (!strcmp(base, "write")) return 100;           /* write(fd, buf, n): покажем текст */
    for (int i = 0; g_strfn[i].name; i++) if (!strcmp(g_strfn[i].name, base)) return g_strfn[i].arg;
    return 0;
}

/* Не подменяем адрес возврата: функции возвращаются дважды или смотрят на него */
static int no_ret_hook(const char *name)
{
    return strstr(name, "setjmp") || strstr(name, "fork") || strstr(name, "longjmp") ||
           strstr(name, "context") || !strcmp(name, "_exit") || !strcmp(name, "__exit") ||
           strstr(name, "pthread_exit") || strstr(name, "execv") || strstr(name, "execl");
}

int trace_init(void)
{
    char v[16];
    DWORD n = GetEnvironmentVariableA("MACLOAD_TRACE", v, sizeof v);
    if (!n || n >= sizeof v || !strcmp(v, "0")) return 0;
    g_ents = vm_alloc(TR_MAX * sizeof *g_ents, PAGE_READWRITE);
    g_hash = vm_alloc(TR_MAX * 2 * sizeof *g_hash, PAGE_READWRITE);
    g_stubs = vm_alloc(TR_MAX * 32, PAGE_EXECUTE_READWRITE);
    if (!g_ents || !g_hash || !g_stubs) return 0;
    InitializeCriticalSection(&g_lock);
    g_tls = TlsAlloc();
    tr_open();
    g_trace = 1;
    char *cl = NULL;
    int len = WideCharToMultiByte(CP_UTF8, 0, GetCommandLineW(), -1, NULL, 0, NULL, NULL);
    if (len > 0 && (cl = malloc(len))) WideCharToMultiByte(CP_UTF8, 0, GetCommandLineW(), -1, cl, len, NULL, NULL);
    trace_note("=== macload %s, pid %lu: %s", macload_version(), (unsigned long)GetCurrentProcessId(), cl ? cl : "?");
    free(cl);
    return 1;
}

/* Код ли по этому адресу (данные оборачивать нельзя) */
static int is_code(void *a)
{
    int r = dyld_addr_is_code(a);
    if (r >= 0) return r;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(a, &mi, sizeof mi) || mi.State != MEM_COMMIT) return 0;
    return (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

void *trace_wrap(const char *sym, void *target)
{
    if (!g_trace || !target || strstr(sym, "chkstk") || strstr(sym, "tlv_") || !is_code(target)) return target;   /* chkstk: все регистры сохраняет */
    unsigned h = (unsigned)(((uintptr_t)target >> 4) * 2654435761u) & (TR_MAX * 2 - 1);
    while (g_hash[h].target) {
        if (g_hash[h].target == target) return g_stubs + 32 * g_hash[h].idx;
        h = (h + 1) & (TR_MAX * 2 - 1);
    }
    if (g_nents >= TR_MAX) return target;
    int i = g_nents++;
    g_hash[h].target = target;
    g_hash[h].idx = i;
    trace_entry *e = &g_ents[i];
    e->name = sym;
    e->target = target;
    e->hook_ret = !no_ret_hook(sym);
    e->strarg = (uint8_t)strarg_of(sym);
    uint8_t *s = g_stubs + 32 * i;
    uint64_t ep = (uint64_t)(uintptr_t)e, cp = (uint64_t)(uintptr_t)trace_common;
    s[0] = 0x49; s[1] = 0xBB; memcpy(s + 2, &ep, 8);    /* movabs r11, entry */
    s[10] = 0x49; s[11] = 0xBA; memcpy(s + 12, &cp, 8); /* movabs r10, trace_common */
    s[20] = 0x41; s[21] = 0xFF; s[22] = 0xE2;           /* jmp r10 */
    return s;
}

static trace_stack *stack_get(void)
{
    trace_stack *t = TlsGetValue(g_tls);
    if (!t) {
        t = ml_calloc(1, sizeof *t);
        TlsSetValue(g_tls, t);
    }
    return t;
}

/* Безопасно прочитать строку программы */
static int peek_str(char *out, int cap, const void *p, int maxlen)
{
    if (!p) return snprintf(out, cap, "NULL");
    char tmp[128];
    SIZE_T got = 0;
    int want = maxlen < (int)sizeof tmp ? maxlen : (int)sizeof tmp;
    if (!ReadProcessMemory(GetCurrentProcess(), p, tmp, want, &got) || got == 0) {
        /* строка у края страницы: читаем по байту */
        got = 0;
        while ((int)got < want && ReadProcessMemory(GetCurrentProcess(), (const char *)p + got, tmp + got, 1, NULL)) got++;
        if (!got) return snprintf(out, cap, "%p", p);
    }
    int o = 0;
    out[o++] = '"';
    for (int i = 0; i < (int)got && o < cap - 6; i++) {
        unsigned char c = (unsigned char)tmp[i];
        if (!c && maxlen == 128) break;
        if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 32) o += snprintf(out + o, cap - o, "\\x%02x", c);
        else out[o++] = (char)c;
    }
    out[o++] = '"';
    out[o] = 0;
    return o;
}

static int fmt_val(char *out, int cap, uint64_t v)
{
    int64_t s = (int64_t)v;
    if (s > -100000 && s < 1000000) return snprintf(out, cap, "%lld", (long long)s);
    return snprintf(out, cap, "0x%llx", (unsigned long long)v);
}

/* regs: r11, rax, r9, r8, rcx, rdx, rsi, rdi, адрес возврата */
void *trace_enter(trace_entry *e, uint64_t *regs)
{
    DWORD le = GetLastError();
    uint64_t a[3] = { regs[7], regs[6], regs[5] };
    char line[512];
    int o = snprintf(line, sizeof line, "%lu %s(", (unsigned long)GetCurrentThreadId(), e->name);
    for (int i = 0; i < 3; i++) {
        if (i) o += snprintf(line + o, sizeof line - o, ", ");
        if (e->strarg == i + 1) o += peek_str(line + o, sizeof line - o, (void *)a[i], 128);
        else if (e->strarg == 100 && i == 1) {
            int n = a[2] > 100 ? 100 : (int)a[2];
            o += peek_str(line + o, sizeof line - o, (void *)a[i], n);
        } else o += fmt_val(line + o, sizeof line - o, a[i]);
        if (o >= (int)sizeof line - 40) break;
    }
    o += snprintf(line + o, sizeof line - o, ")%s\n", e->hook_ret ? "" : " [без возврата]");
    EnterCriticalSection(&g_lock);
    tr_write(line, o);
    LeaveCriticalSection(&g_lock);
    if (e->hook_ret) {
        trace_stack *t = stack_get();
        if (t && t->n < TR_DEPTH) {
            trace_frame *f = &t->f[t->n++];
            f->slot = (uintptr_t)&regs[8];
            f->ret = (void *)regs[8];
            f->e = e;
            regs[8] = (uint64_t)(uintptr_t)trace_ret;
        }
    }
    SetLastError(le);
    return e->target;
}

/* rsp — значение rsp сразу после ret из функции */
void *trace_leave(uint64_t rax, uintptr_t rsp)
{
    DWORD le = GetLastError();
    trace_stack *t = stack_get();
    while (t->n > 0 && t->f[t->n - 1].slot + 8 < rsp) t->n--;      /* брошенные кадры (longjmp) */
    if (t->n == 0 || t->f[t->n - 1].slot + 8 != rsp) {
        trace_note("trace: теневой стек нарушен (rsp %p)", (void *)rsp);
        TerminateProcess(GetCurrentProcess(), 0x4D4C0006u);
    }
    trace_frame *f = &t->f[--t->n];
    char line[256], v[64];
    fmt_val(v, sizeof v, rax);
    int o;
    if ((int)rax == -1 || (int64_t)rax == -1)
        o = snprintf(line, sizeof line, "%lu   %s = %s (errno %d)\n", (unsigned long)GetCurrentThreadId(), f->e->name, v, ts_get()->err);
    else
        o = snprintf(line, sizeof line, "%lu   %s = %s\n", (unsigned long)GetCurrentThreadId(), f->e->name, v);
    EnterCriticalSection(&g_lock);
    tr_write(line, o);
    LeaveCriticalSection(&g_lock);
    SetLastError(le);
    return f->ret;
}

/* Переходник -> настоящий адрес функции */
const void *trace_unwrap(const void *p)
{
    const uint8_t *b = p;
    if (!g_stubs || b < g_stubs || b >= g_stubs + 32 * (size_t)g_nents) return p;
    return g_ents[(b - g_stubs) / 32].target;
}
