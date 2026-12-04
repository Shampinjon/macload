/* Сокеты: TCP-сервер и клиент через fork, неблокирующий connect, poll,
 * отказ в соединении, socketpair, getaddrinfo, inet_pton/inet_ntop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

static int listener(struct sockaddr_in *sin)
{
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(sin, 0, sizeof *sin);
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)sin, sizeof *sin) || listen(s, 4)) { printf("bind/listen: %d\n", errno); exit(1); }
    socklen_t l = sizeof *sin;
    getsockname(s, (struct sockaddr *)sin, &l);
    return s;
}

static void names(void)
{
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int e = getaddrinfo("localhost", "80", &hints, &res);
    if (e) { printf("getaddrinfo(localhost): ошибка\n"); return; }
    struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
    char buf[64];
    printf("localhost: семейство INET %d, адрес %s, порт %d, addrlen %d\n", res->ai_family == AF_INET,
           inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof buf), ntohs(sin->sin_port), (int)res->ai_addrlen);
    freeaddrinfo(res);

    hints.ai_family = AF_INET6;
    hints.ai_flags = AI_NUMERICHOST;
    e = getaddrinfo("::1", "443", &hints, &res);
    if (!e) {
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)res->ai_addr;
        printf("::1: семейство INET6 %d, адрес %s, порт %d\n", res->ai_family == AF_INET6,
               inet_ntop(AF_INET6, &s6->sin6_addr, buf, sizeof buf), ntohs(s6->sin6_port));
        freeaddrinfo(res);
    } else printf("getaddrinfo(::1): ошибка\n");

    unsigned char a4[4], a6[16];
    printf("inet_pton: %d %d, обратно: ", inet_pton(AF_INET, "192.168.1.10", a4), inet_pton(AF_INET6, "2001:db8::1", a6));
    printf("%s ", inet_ntop(AF_INET, a4, buf, sizeof buf));
    printf("%s\n", inet_ntop(AF_INET6, a6, buf, sizeof buf));
    printf("плохой адрес: %d\n", inet_pton(AF_INET, "300.1.2.3", a4));

    hints.ai_family = AF_UNSPEC;
    hints.ai_flags = AI_NUMERICHOST;
    printf("getaddrinfo(не адрес, NUMERICHOST): ошибка %d\n", getaddrinfo("not-an-address", NULL, &hints, &res) != 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOFBF, 0);
    names();

    /* сервер и клиент */
    struct sockaddr_in sin;
    int ls = listener(&sin);
    printf("порт выдан: %d\n", ntohs(sin.sin_port) > 0);
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        close(ls);
        int c = socket(AF_INET, SOCK_STREAM, 0), one = 1;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        if (connect(c, (struct sockaddr *)&sin, sizeof sin)) _exit(10);
        const char *msg = "привет от клиента\n";
        write(c, msg, strlen(msg));
        char buf[64];
        int n = (int)recv(c, buf, sizeof buf - 1, 0);
        buf[n > 0 ? n : 0] = 0;
        close(c);
        _exit(strcmp(buf, "ответ сервера") ? 11 : 0);
    }
    struct sockaddr_in peer;
    socklen_t pl = sizeof peer;
    int a = accept(ls, (struct sockaddr *)&peer, &pl);
    char buf[256], ip[64];
    int n = 0, r;
    while (n < (int)sizeof buf - 1 && (r = (int)read(a, buf + n, sizeof buf - 1 - n)) > 0) {
        n += r;
        if (buf[n - 1] == '\n') break;
    }
    buf[n] = 0;
    printf("сервер принял от %s: %s", inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip), buf);
    send(a, "ответ сервера", strlen("ответ сервера"), 0);
    int st;
    waitpid(p, &st, 0);
    printf("клиент завершился с кодом %d\n", WEXITSTATUS(st));
    n = (int)read(a, buf, sizeof buf);
    printf("после закрытия клиентом read = %d\n", n);
    close(a);

    /* неблокирующий connect + poll */
    int c = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
    printf("O_NONBLOCK установлен: %d\n", (fcntl(c, F_GETFL) & O_NONBLOCK) != 0);
    r = connect(c, (struct sockaddr *)&sin, sizeof sin);
    printf("неблокирующий connect: %s\n", r == 0 ? "сразу" : errno == EINPROGRESS ? "EINPROGRESS" : "ошибка");
    struct pollfd pf = { c, POLLOUT, 0 };
    int pr = poll(&pf, 1, 2000);
    int err = -1;
    socklen_t el = sizeof err;
    getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &el);
    printf("poll: %d, POLLOUT: %d, SO_ERROR: %d\n", pr, (pf.revents & POLLOUT) != 0, err);
    a = accept(ls, NULL, NULL);
    char z;
    r = (int)recv(c, &z, 1, 0);
    printf("recv без данных: %d, EAGAIN: %d\n", r, r < 0 && errno == EAGAIN);
    send(a, "Z", 1, 0);
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(c, &rs);
    struct timeval tv = { 2, 0 };
    printf("select ждёт данные: %d, ", select(c + 1, &rs, NULL, NULL, &tv));
    r = (int)recv(c, &z, 1, 0);
    printf("пришло: %c\n", r == 1 ? z : '?');
    close(a);
    close(c);

    /* отказ в соединении */
    close(ls);
    c = socket(AF_INET, SOCK_STREAM, 0);
    r = connect(c, (struct sockaddr *)&sin, sizeof sin);
    printf("connect к закрытому порту: %d, ECONNREFUSED: %d\n", r, errno == ECONNREFUSED);
    close(c);

    /* socketpair */
    int sv[2];
    printf("socketpair: %d\n", socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    write(sv[0], "пара", strlen("пара"));
    n = (int)read(sv[1], buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    printf("через пару: %s\n", buf);
    close(sv[0]); close(sv[1]);
    printf("готово\n");
    return 0;
}
