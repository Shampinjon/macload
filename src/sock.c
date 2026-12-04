/*
 * sock.c — сокеты BSD поверх Winsock.
 *
 * Сокет — это и описатель Windows, и номер в таблице дескрипторов msvcrt
 * (_open_osfhandle): так fd сокета живёт рядом с файлами и pipe, проходит
 * через dup2, fork и select. Для fd-сокетов read/write/close идут сюда
 * (recv/send/closesocket), а флаги (O_NONBLOCK, SO_NOSIGPIPE) — в таблице ниже.
 *
 * Отличия macOS и Windows, которые здесь переводятся:
 *   - struct sockaddr: у macOS первый байт — длина, второй — семейство,
 *     у Windows — 16-битное семейство; AF_INET6 = 30 (Windows: 23);
 *   - struct addrinfo: ai_addrlen 32-битный (Windows: size_t), коды EAI_*;
 *   - errno: EWOULDBLOCK = EAGAIN = 35, EINPROGRESS = 36, ECONNREFUSED = 61…;
 *   - флаги MSG_*, опции SO_* (SO_NOSIGPIPE, таймауты в struct timeval).
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>
#include "loader.h"

#define SET_ERRNO(e) (*libsys_errno_ptr() = (e))
int *libsys_errno_ptr(void);

#define MAXFD 2048
#define M_AF_INET6 30
#define M_O_NONBLOCK 0x4

static struct { uint8_t is, nonblock, nosigpipe; } g_sk[MAXFD];
NOFORK static int g_wsa_ready;

void sock_init(void)
{
    if (g_wsa_ready) return;
    WSADATA d;
    if (WSAStartup(MAKEWORD(2, 2), &d) == 0) g_wsa_ready = 1;
}

int sock_is(int fd) { return fd >= 0 && fd < MAXFD && g_sk[fd].is; }
static SOCKET sock_of(int fd) { return (SOCKET)_get_osfhandle(fd); }

/* dup/dup2: новый fd — тот же сокет */
void sock_dup(int from, int to)
{
    if (to < 0 || to >= MAXFD) return;
    if (sock_is(from)) g_sk[to] = g_sk[from];
    else memset(&g_sk[to], 0, sizeof g_sk[to]);
}
void sock_forget(int fd) { if (fd >= 0 && fd < MAXFD) memset(&g_sk[fd], 0, sizeof g_sk[fd]); }

/* Ошибка Winsock -> errno macOS */
static int wsa2mac(int e)
{
    switch (e) {
    case WSAEINTR: return 4;
    case WSAEBADF: case WSAENOTSOCK: return e == WSAEBADF ? 9 : 38;
    case WSAEACCES: return 13;
    case WSAEFAULT: return 14;
    case WSAEINVAL: return 22;
    case WSAEMFILE: return 24;
    case WSAEWOULDBLOCK: return 35;
    case WSAEINPROGRESS: return 36;
    case WSAEALREADY: return 37;
    case WSAEDESTADDRREQ: return 39;
    case WSAEMSGSIZE: return 40;
    case WSAEPROTOTYPE: return 41;
    case WSAENOPROTOOPT: return 42;
    case WSAEPROTONOSUPPORT: return 43;
    case WSAESOCKTNOSUPPORT: return 44;
    case WSAEOPNOTSUPP: return 102;
    case WSAEPFNOSUPPORT: return 46;
    case WSAEAFNOSUPPORT: return 47;
    case WSAEADDRINUSE: return 48;
    case WSAEADDRNOTAVAIL: return 49;
    case WSAENETDOWN: return 50;
    case WSAENETUNREACH: return 51;
    case WSAENETRESET: return 52;
    case WSAECONNABORTED: return 53;
    case WSAECONNRESET: return 54;
    case WSAENOBUFS: return 55;
    case WSAEISCONN: return 56;
    case WSAENOTCONN: return 57;
    case WSAESHUTDOWN: return 58;
    case WSAETIMEDOUT: return 60;
    case WSAECONNREFUSED: return 61;
    case WSAEHOSTDOWN: return 64;
    case WSAEHOSTUNREACH: return 65;
    case 0: return 0;
    default: return 5;
    }
}
static int fail(void) { SET_ERRNO(wsa2mac(WSAGetLastError())); return -1; }

static int af_to_win(int af) { return af == M_AF_INET6 ? AF_INET6 : af; }
static int af_to_mac(int af) { return af == AF_INET6 ? M_AF_INET6 : af; }

/* sockaddr macOS -> Windows (буфер out не меньше 128 байт) */
static int sa_in(const uint8_t *mac, unsigned len, struct sockaddr_storage *out, int *outlen)
{
    if (!mac || len < 2 || len > sizeof *out) { SET_ERRNO(22); return -1; }
    memset(out, 0, sizeof *out);
    memcpy(out, mac, len);
    ((struct sockaddr *)out)->sa_family = (ADDRESS_FAMILY)af_to_win(mac[1]);
    *outlen = (int)len;
    if (mac[1] == AF_INET && len < sizeof(struct sockaddr_in)) *outlen = sizeof(struct sockaddr_in);
    return 0;
}

/* sockaddr Windows -> macOS, с учётом размера буфера программы */
static void sa_out(const struct sockaddr *w, int wlen, uint8_t *mac, uint32_t *maclen)
{
    if (!mac || !maclen) return;
    uint8_t tmp[sizeof(struct sockaddr_storage)];
    memset(tmp, 0, sizeof tmp);
    if (wlen > (int)sizeof tmp) wlen = sizeof tmp;
    memcpy(tmp, w, (size_t)wlen);
    tmp[0] = (uint8_t)wlen;
    tmp[1] = (uint8_t)af_to_mac(w->sa_family);
    size_t n = *maclen < (uint32_t)wlen ? *maclen : (uint32_t)wlen;
    memcpy(mac, tmp, n);
    *maclen = (uint32_t)wlen;
}

static int new_fd(SOCKET s)
{
    int fd = _open_osfhandle((intptr_t)s, _O_BINARY);
    if (fd < 0) { closesocket(s); SET_ERRNO(24); return -1; }
    if (fd >= MAXFD) { _close(fd); SET_ERRNO(24); return -1; }
    memset(&g_sk[fd], 0, sizeof g_sk[fd]);
    g_sk[fd].is = 1;
    fd_set_cloexec(fd, 0);
    return fd;
}

static int check_fd(int fd)
{
    if (!sock_is(fd)) { SET_ERRNO(_get_osfhandle(fd) == -1 ? 9 : 38); return 0; }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Создание и соединение                                              */
/* ------------------------------------------------------------------ */

SYSV static int m_socket(int domain, int type, int proto)
{
    sock_init();
    SOCKET s = WSASocketW(af_to_win(domain), type, proto, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return fail();
    return new_fd(s);
}

SYSV static int m_connect(int fd, const uint8_t *addr, uint32_t len)
{
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl;
    if (sa_in(addr, len, &ss, &wl)) return -1;
    if (connect(sock_of(fd), (struct sockaddr *)&ss, wl) == 0) return 0;
    int e = WSAGetLastError();
    if (e == WSAEWOULDBLOCK) { SET_ERRNO(36); return -1; }    /* EINPROGRESS */
    SET_ERRNO(wsa2mac(e));
    return -1;
}

SYSV static int m_bind(int fd, const uint8_t *addr, uint32_t len)
{
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl;
    if (sa_in(addr, len, &ss, &wl)) return -1;
    return bind(sock_of(fd), (struct sockaddr *)&ss, wl) ? fail() : 0;
}

SYSV static int m_listen(int fd, int backlog)
{
    if (!check_fd(fd)) return -1;
    return listen(sock_of(fd), backlog) ? fail() : 0;
}

SYSV static int m_accept(int fd, uint8_t *addr, uint32_t *len)
{
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl = sizeof ss;
    SOCKET s;
    for (;;) {
        if (sig_deliverable() && sig_check() == 2) { SET_ERRNO(4); return -1; }
        s = accept(sock_of(fd), (struct sockaddr *)&ss, &wl);
        if (s != INVALID_SOCKET || WSAGetLastError() != WSAEINTR) break;
    }
    if (s == INVALID_SOCKET) return fail();
    u_long nb = 0;
    ioctlsocket(s, FIONBIO, &nb);          /* как в BSD: новый сокет блокирующий */
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    sa_out((struct sockaddr *)&ss, wl, addr, len);
    return new_fd(s);
}

SYSV static int m_shutdown(int fd, int how)
{
    if (!check_fd(fd)) return -1;
    return shutdown(sock_of(fd), how) ? fail() : 0;
}

SYSV static int m_getsockname(int fd, uint8_t *addr, uint32_t *len)
{
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl = sizeof ss;
    if (getsockname(sock_of(fd), (struct sockaddr *)&ss, &wl)) return fail();
    sa_out((struct sockaddr *)&ss, wl, addr, len);
    return 0;
}

SYSV static int m_getpeername(int fd, uint8_t *addr, uint32_t *len)
{
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl = sizeof ss;
    if (getpeername(sock_of(fd), (struct sockaddr *)&ss, &wl)) return fail();
    sa_out((struct sockaddr *)&ss, wl, addr, len);
    return 0;
}

/* socketpair: в Windows нет — соединяем два TCP-сокета через 127.0.0.1 */
SYSV static int m_socketpair(int domain, int type, int proto, int sv[2])
{
    sock_init();
    if (type != SOCK_STREAM) { SET_ERRNO(102); return -1; }
    SOCKET l = WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT), a = INVALID_SOCKET, b = INVALID_SOCKET;
    struct sockaddr_in sin;
    int sl = sizeof sin;
    memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (l == INVALID_SOCKET || bind(l, (struct sockaddr *)&sin, sizeof sin) || listen(l, 1) ||
        getsockname(l, (struct sockaddr *)&sin, &sl)) goto err;
    a = WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (a == INVALID_SOCKET || connect(a, (struct sockaddr *)&sin, sizeof sin)) goto err;
    b = accept(l, NULL, NULL);
    if (b == INVALID_SOCKET) goto err;
    SetHandleInformation((HANDLE)b, HANDLE_FLAG_INHERIT, 0);
    closesocket(l);
    sv[0] = new_fd(a);
    sv[1] = new_fd(b);
    if (sv[0] < 0 || sv[1] < 0) return -1;
    return 0;
err:
    fail();
    if (l != INVALID_SOCKET) closesocket(l);
    if (a != INVALID_SOCKET) closesocket(a);
    if (b != INVALID_SOCKET) closesocket(b);
    return -1;
}

/* ------------------------------------------------------------------ */
/* Данные                                                              */
/* ------------------------------------------------------------------ */

static int msg_flags(int f)
{
    int w = f & (MSG_OOB | MSG_PEEK | MSG_DONTROUTE);
    if (f & 0x40) w |= MSG_WAITALL;
    return w;
}

/* MSG_DONTWAIT (0x80) на время вызова делает сокет неблокирующим */
static void dontwait_begin(int fd, int flags)
{
    if ((flags & 0x80) && !g_sk[fd].nonblock) { u_long nb = 1; ioctlsocket(sock_of(fd), FIONBIO, &nb); }
}
static void dontwait_end(int fd, int flags)
{
    if ((flags & 0x80) && !g_sk[fd].nonblock) { u_long nb = 0; ioctlsocket(sock_of(fd), FIONBIO, &nb); }
}

static long long send_err(int fd)
{
    int e = WSAGetLastError();
    if (e == WSAECONNRESET || e == WSAESHUTDOWN || e == WSAECONNABORTED) {
        SET_ERRNO(32);                               /* EPIPE */
        if (!g_sk[fd].nosigpipe) sig_raise_self(13); /* SIGPIPE, как в BSD */
        return -1;
    }
    SET_ERRNO(wsa2mac(e));
    return -1;
}

SYSV static long long m_send(int fd, const void *buf, size_t n, int flags)
{
    if (!check_fd(fd)) return -1;
    if (n > 0x7fffffff) n = 0x7fffffff;
    dontwait_begin(fd, flags);
    int r = send(sock_of(fd), buf, (int)n, msg_flags(flags));
    dontwait_end(fd, flags);
    return r == SOCKET_ERROR ? send_err(fd) : r;
}

SYSV static long long m_recv(int fd, void *buf, size_t n, int flags)
{
    if (!check_fd(fd)) return -1;
    if (n > 0x7fffffff) n = 0x7fffffff;
    dontwait_begin(fd, flags);
    int r = recv(sock_of(fd), buf, (int)n, msg_flags(flags));
    dontwait_end(fd, flags);
    if (r == SOCKET_ERROR) {
        if (WSAGetLastError() == WSAESHUTDOWN) return 0;
        return fail();
    }
    return r;
}

SYSV static long long m_sendto(int fd, const void *buf, size_t n, int flags, const uint8_t *to, uint32_t tolen)
{
    if (!to) return m_send(fd, buf, n, flags);
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl;
    if (sa_in(to, tolen, &ss, &wl)) return -1;
    int r = sendto(sock_of(fd), buf, (int)n, msg_flags(flags), (struct sockaddr *)&ss, wl);
    return r == SOCKET_ERROR ? send_err(fd) : r;
}

SYSV static long long m_recvfrom(int fd, void *buf, size_t n, int flags, uint8_t *from, uint32_t *fromlen)
{
    if (!from) return m_recv(fd, buf, n, flags);
    if (!check_fd(fd)) return -1;
    struct sockaddr_storage ss;
    int wl = sizeof ss;
    dontwait_begin(fd, flags);
    int r = recvfrom(sock_of(fd), buf, (int)n, msg_flags(flags), (struct sockaddr *)&ss, &wl);
    dontwait_end(fd, flags);
    if (r == SOCKET_ERROR) return fail();
    sa_out((struct sockaddr *)&ss, wl, from, fromlen);
    return r;
}

typedef struct { void *base; size_t len; } mac_iovec;
typedef struct {
    void *name; uint32_t namelen; uint32_t pad1;
    mac_iovec *iov; int32_t iovlen; int32_t pad2;
    void *control; uint32_t controllen; int32_t flags;
} mac_msghdr;

SYSV static long long m_sendmsg(int fd, const mac_msghdr *m, int flags)
{
    size_t total = 0;
    for (int i = 0; i < m->iovlen; i++) total += m->iov[i].len;
    char *buf = malloc(total ? total : 1), *p = buf;
    for (int i = 0; i < m->iovlen; i++) { memcpy(p, m->iov[i].base, m->iov[i].len); p += m->iov[i].len; }
    long long r = m_sendto(fd, buf, total, flags, m->name, m->namelen);
    free(buf);
    return r;
}

SYSV static long long m_recvmsg(int fd, mac_msghdr *m, int flags)
{
    size_t total = 0;
    for (int i = 0; i < m->iovlen; i++) total += m->iov[i].len;
    char *buf = malloc(total ? total : 1);
    long long r = m->name ? m_recvfrom(fd, buf, total, flags, m->name, &m->namelen) : m_recv(fd, buf, total, flags);
    if (r > 0) {
        size_t left = (size_t)r;
        char *p = buf;
        for (int i = 0; i < m->iovlen && left; i++) {
            size_t k = m->iov[i].len < left ? m->iov[i].len : left;
            memcpy(m->iov[i].base, p, k);
            p += k; left -= k;
        }
    }
    m->controllen = 0;
    m->flags = 0;
    free(buf);
    return r;
}

/* read/write/close для fd-сокетов (зовутся из libsystem.c) */
int sock_read(int fd, void *buf, unsigned n) { return (int)m_recv(fd, buf, n, 0); }
int sock_write(int fd, const void *buf, unsigned n) { return (int)m_send(fd, buf, n, 0); }
int sock_close(int fd)
{
    SOCKET s = sock_of(fd);
    sock_forget(fd);
    closesocket(s);
    _close(fd);                 /* освобождает номер в msvcrt; описатель уже закрыт */
    return 0;
}

/* ------------------------------------------------------------------ */
/* Опции                                                               */
/* ------------------------------------------------------------------ */

#define M_SOL_SOCKET 0xffff
typedef struct { int64_t sec; int32_t usec; int32_t pad; } mac_timeval;

SYSV static int m_setsockopt(int fd, int level, int name, const void *val, uint32_t len)
{
    if (!check_fd(fd)) return -1;
    SOCKET s = sock_of(fd);
    if (level == M_SOL_SOCKET) {
        switch (name) {
        case 0x1022: g_sk[fd].nosigpipe = val && len >= 4 && *(const int *)val; return 0;   /* SO_NOSIGPIPE */
        case 0x0200: return 0;                                  /* SO_REUSEPORT */
        case 0x1005: case 0x1006: {                             /* SO_SNDTIMEO / SO_RCVTIMEO */
            const mac_timeval *tv = val;
            DWORD ms = (DWORD)(tv->sec * 1000 + tv->usec / 1000);
            return setsockopt(s, SOL_SOCKET, name == 0x1005 ? SO_SNDTIMEO : SO_RCVTIMEO, (const char *)&ms, sizeof ms) ? fail() : 0;
        }
        case 0x0080: {                                          /* SO_LINGER */
            const int *l = val;
            struct linger wl = { (u_short)(l[0] != 0), (u_short)l[1] };
            return setsockopt(s, SOL_SOCKET, SO_LINGER, (const char *)&wl, sizeof wl) ? fail() : 0;
        }
        }
        return setsockopt(s, SOL_SOCKET, name, val, (int)len) ? fail() : 0;
    }
    if (level == IPPROTO_TCP && name != TCP_NODELAY) return 0;   /* TCP_KEEPALIVE и т.п. — молча */
    return setsockopt(s, level, name, val, (int)len) ? fail() : 0;
}

SYSV static int m_getsockopt(int fd, int level, int name, void *val, uint32_t *len)
{
    if (!check_fd(fd)) return -1;
    SOCKET s = sock_of(fd);
    if (level == M_SOL_SOCKET) {
        if (name == 0x1007) {                                  /* SO_ERROR: в errno macOS */
            int e = 0, el = sizeof e;
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &el)) return fail();
            if (*len >= 4) { *(int *)val = wsa2mac(e); *len = 4; }
            return 0;
        }
        if (name == 0x1022) { if (*len >= 4) { *(int *)val = g_sk[fd].nosigpipe; *len = 4; } return 0; }
        if (name == 0x1005 || name == 0x1006) {
            DWORD ms = 0;
            int ml = sizeof ms;
            if (getsockopt(s, SOL_SOCKET, name == 0x1005 ? SO_SNDTIMEO : SO_RCVTIMEO, (char *)&ms, &ml)) return fail();
            if (*len >= sizeof(mac_timeval)) {
                mac_timeval *tv = val;
                tv->sec = ms / 1000; tv->usec = (int32_t)(ms % 1000 * 1000); tv->pad = 0;
                *len = sizeof(mac_timeval);
            }
            return 0;
        }
    }
    int wl = (int)*len;
    if (getsockopt(s, level == M_SOL_SOCKET ? SOL_SOCKET : level, name, val, &wl)) return fail();
    *len = (uint32_t)wl;
    return 0;
}

/* fcntl для сокетов: O_NONBLOCK */
int sock_getfl(int fd) { return 2 | (g_sk[fd].nonblock ? M_O_NONBLOCK : 0); }
int sock_setfl(int fd, long fl)
{
    u_long nb = (fl & M_O_NONBLOCK) ? 1 : 0;
    if (ioctlsocket(sock_of(fd), FIONBIO, &nb)) return fail();
    g_sk[fd].nonblock = (uint8_t)nb;
    return 0;
}
int sock_fionbio(int fd, int on) { return sock_setfl(fd, on ? M_O_NONBLOCK : 0); }
int sock_nread(int fd)
{
    u_long n = 0;
    ioctlsocket(sock_of(fd), FIONREAD, &n);
    return (int)n;
}

/* Готовность для select/poll: бит 1 — чтение, 2 — запись, 4 — ошибка (неудачный connect) */
int sock_ready(int fd)
{
    SOCKET s = sock_of(fd);
    fd_set r, w, e;
    FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&e);
    FD_SET(s, &r); FD_SET(s, &w); FD_SET(s, &e);
    struct timeval tv = { 0, 0 };
    if (select(0, &r, &w, &e, &tv) == SOCKET_ERROR) return 4;
    return (FD_ISSET(s, &r) ? 1 : 0) | (FD_ISSET(s, &w) ? 2 : 0) | (FD_ISSET(s, &e) ? 4 : 0);
}

/* ------------------------------------------------------------------ */
/* Имена: getaddrinfo, getnameinfo, gethostbyname, inet_*              */
/* ------------------------------------------------------------------ */

typedef struct mac_addrinfo {
    int32_t flags, family, socktype, protocol;
    uint32_t addrlen;
    uint32_t pad;
    char *canonname;
    uint8_t *addr;
    struct mac_addrinfo *next;
} mac_addrinfo;

static int ai_flags_to_win(int f)
{
    int w = f & (AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST);
    if (f & 0x1000) w |= AI_NUMERICSERV;
    if (f & 0x400) w |= AI_ADDRCONFIG;
    if (f & 0x800) w |= AI_V4MAPPED;
    if (f & 0x100) w |= AI_ALL;
    return w;
}

static int eai_to_mac(int e)
{
    switch (e) {
    case 0: return 0;
    case WSATRY_AGAIN: return 2;            /* EAI_AGAIN */
    case WSAEINVAL: return 3;               /* EAI_BADFLAGS */
    case WSANO_RECOVERY: return 4;          /* EAI_FAIL */
    case WSAEAFNOSUPPORT: return 5;         /* EAI_FAMILY */
    case WSA_NOT_ENOUGH_MEMORY: return 6;   /* EAI_MEMORY */
    case WSAHOST_NOT_FOUND: case WSANO_DATA: return 8;   /* EAI_NONAME */
    case WSATYPE_NOT_FOUND: return 9;       /* EAI_SERVICE */
    case WSAESOCKTNOSUPPORT: return 10;     /* EAI_SOCKTYPE */
    default: return 4;
    }
}

SYSV static int m_getaddrinfo(const char *node, const char *serv, const mac_addrinfo *hints, mac_addrinfo **res)
{
    sock_init();
    *res = NULL;
    ADDRINFOW h, *wr = NULL;
    memset(&h, 0, sizeof h);
    if (hints) {
        h.ai_flags = ai_flags_to_win(hints->flags);
        h.ai_family = af_to_win(hints->family);
        h.ai_socktype = hints->socktype;
        h.ai_protocol = hints->protocol;
    }
    wchar_t *wn = node ? u8_to_w(node) : NULL, *ws = serv ? u8_to_w(serv) : NULL;
    int e = GetAddrInfoW(wn, ws, hints ? &h : NULL, &wr);
    free(wn); free(ws);
    if (e) return eai_to_mac(e);
    mac_addrinfo **tail = res;
    for (ADDRINFOW *a = wr; a; a = a->ai_next) {
        mac_addrinfo *m = calloc(1, sizeof *m);
        m->flags = hints ? hints->flags : 0;
        m->family = af_to_mac(a->ai_family);
        m->socktype = a->ai_socktype;
        m->protocol = a->ai_protocol;
        m->addr = calloc(1, a->ai_addrlen + 2);
        uint32_t ml = (uint32_t)a->ai_addrlen;
        sa_out(a->ai_addr, (int)a->ai_addrlen, m->addr, &ml);
        m->addrlen = (uint32_t)a->ai_addrlen;
        if (a->ai_canonname) m->canonname = w_to_u8(a->ai_canonname);
        *tail = m;
        tail = &m->next;
    }
    FreeAddrInfoW(wr);
    return 0;
}

SYSV static void m_freeaddrinfo(mac_addrinfo *ai)
{
    while (ai) {
        mac_addrinfo *n = ai->next;
        free(ai->canonname);
        free(ai->addr);
        free(ai);
        ai = n;
    }
}

SYSV static const char *m_gai_strerror(int e)
{
    static const char *const msg[] = {
        "Success", "Address family for hostname not supported", "Temporary failure in name resolution",
        "Invalid value for ai_flags", "Non-recoverable failure in name resolution",
        "ai_family not supported", "Memory allocation failure", "No address associated with hostname",
        "nodename nor servname provided, or not known", "servname not supported for ai_socktype",
        "ai_socktype not supported", "System error", "Invalid value for hints",
        "Resolved protocol is unknown", "Argument buffer overflow",
    };
    return e >= 0 && e < (int)(sizeof msg / sizeof msg[0]) ? msg[e] : "Unknown error";
}

SYSV static int m_getnameinfo(const uint8_t *sa, uint32_t salen, char *host, uint32_t hostlen,
                              char *serv, uint32_t servlen, int flags)
{
    sock_init();
    struct sockaddr_storage ss;
    int wl;
    if (sa_in(sa, salen, &ss, &wl)) return 5;
    wchar_t wh[1025], wsv[64];
    int e = GetNameInfoW((struct sockaddr *)&ss, wl, host ? wh : NULL, host ? 1025 : 0,
                         serv ? wsv : NULL, serv ? 64 : 0, flags & 0x1f);
    if (e) return eai_to_mac(e);
    if (host && hostlen) { char *u = w_to_u8(wh); snprintf(host, hostlen, "%s", u); free(u); }
    if (serv && servlen) { char *u = w_to_u8(wsv); snprintf(serv, servlen, "%s", u); free(u); }
    return 0;
}

/* struct hostent macOS: h_addrtype и h_length — int (у Windows — short) */
typedef struct { char *name; char **aliases; int32_t addrtype, length; char **addr_list; } mac_hostent;
static mac_hostent g_he;
static char g_he_name[256];
static char *g_he_alias[1];
static char g_he_addr[8][16];
static char *g_he_list[9];
int g_h_errno;

static mac_hostent *conv_hostent(struct hostent *h)
{
    if (!h) { g_h_errno = 1; return NULL; }   /* HOST_NOT_FOUND */
    snprintf(g_he_name, sizeof g_he_name, "%s", h->h_name ? h->h_name : "");
    g_he.name = g_he_name;
    g_he.aliases = g_he_alias;
    g_he.addrtype = af_to_mac(h->h_addrtype);
    g_he.length = h->h_length;
    int i = 0;
    for (; i < 8 && h->h_addr_list[i]; i++) {
        memcpy(g_he_addr[i], h->h_addr_list[i], (size_t)(h->h_length > 16 ? 16 : h->h_length));
        g_he_list[i] = g_he_addr[i];
    }
    g_he_list[i] = NULL;
    g_he.addr_list = g_he_list;
    return &g_he;
}
SYSV static mac_hostent *m_gethostbyname(const char *n) { sock_init(); return conv_hostent(gethostbyname(n)); }
SYSV static mac_hostent *m_gethostbyaddr(const void *a, uint32_t l, int t)
{
    sock_init();
    return conv_hostent(gethostbyaddr(a, (int)l, af_to_win(t)));
}
SYSV static int *m_h_errno_ptr(void) { return &g_h_errno; }

SYSV static int m_inet_pton(int af, const char *src, void *dst)
{
    sock_init();
    int r = InetPtonA(af_to_win(af), src, dst);
    if (r < 0) { SET_ERRNO(47); return -1; }
    return r;
}
SYSV static const char *m_inet_ntop(int af, const void *src, char *dst, uint32_t size)
{
    sock_init();
    const char *r = InetNtopA(af_to_win(af), (void *)src, dst, size);
    if (!r) SET_ERRNO(WSAGetLastError() == WSAEAFNOSUPPORT ? 47 : 28);
    return r;
}
SYSV static uint32_t m_inet_addr(const char *s) { return inet_addr(s); }
SYSV static int m_inet_aton(const char *s, uint32_t *out)
{
    uint32_t a = inet_addr(s);
    if (a == INADDR_NONE && strcmp(s, "255.255.255.255")) return 0;
    *out = a;
    return 1;
}
SYSV static char *m_inet_ntoa(uint32_t a)
{
    static char buf[16];
    const uint8_t *b = (const uint8_t *)&a;
    snprintf(buf, sizeof buf, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return buf;
}
SYSV static unsigned m_if_nametoindex(const char *n) { return 0; }
SYSV static char *m_if_indextoname(unsigned i, char *b) { SET_ERRNO(6); return NULL; }
SYSV static int m_getifaddrs(void **p) { *p = NULL; return 0; }
SYSV static void m_freeifaddrs(void *p) { }

#define F(sym, fn) { #sym, (void *)(fn) }
const struct shim_entry sock_shims[] = {
    F(_socket, m_socket), F(_connect, m_connect), F(_bind, m_bind), F(_listen, m_listen),
    F(_accept, m_accept), F(_shutdown, m_shutdown), F(_getsockname, m_getsockname),
    F(_getpeername, m_getpeername), F(_socketpair, m_socketpair),
    F(_send, m_send), F(_recv, m_recv), F(_sendto, m_sendto), F(_recvfrom, m_recvfrom),
    F(_sendmsg, m_sendmsg), F(_recvmsg, m_recvmsg),
    F(_setsockopt, m_setsockopt), F(_getsockopt, m_getsockopt),
    F(_getaddrinfo, m_getaddrinfo), F(_freeaddrinfo, m_freeaddrinfo), F(_gai_strerror, m_gai_strerror),
    F(_getnameinfo, m_getnameinfo), F(_gethostbyname, m_gethostbyname), F(_gethostbyaddr, m_gethostbyaddr),
    F(___h_errno, m_h_errno_ptr), F(_h_errno, &g_h_errno),
    F(_inet_pton, m_inet_pton), F(_inet_ntop, m_inet_ntop), F(_inet_addr, m_inet_addr),
    F(_inet_aton, m_inet_aton), F(_inet_ntoa, m_inet_ntoa),
    F(_if_nametoindex, m_if_nametoindex), F(_if_indextoname, m_if_indextoname),
    F(_getifaddrs, m_getifaddrs), F(_freeifaddrs, m_freeifaddrs),
    { NULL, NULL }
};
