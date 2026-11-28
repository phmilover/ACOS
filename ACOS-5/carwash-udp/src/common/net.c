#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "config.h"
#include "rng.h"
#include "util.h"

NetStats netStats;

/// Настройки имитации плохой сети.
static struct {
    int ready;  ///< окружение уже прочитано
    int loss, dup, reorder, trace;
    Rng rng;
} faults;

/// Задержанная датаграмма (CW_REORDER): уйдёт после следующей.
static struct {
    int len, fd, hasTo;
    struct sockaddr_in to;
    char buf[DGRAM_MAX];
} held;

static int EnvPercent(const char *name) {
    const char *v = getenv(name);
    int n = 0;
    if (!v || ParseInt(v, &n) != 0 || n < 0) {
        return 0;
    }
    return n > 100 ? 100 : n;
}

void NetSetFaults(int loss, int dup, int reorder, unsigned seed) {
    faults.ready = 1;
    faults.loss = loss;
    faults.dup = dup;
    faults.reorder = reorder;
    RngInit(&faults.rng, seed, 7U);
    held.len = 0;
}

static void ReadEnv(void) {
    if (faults.ready) {
        return;
    }
    // у каждого процесса свои потери, иначе все клиенты теряли бы одни и те же датаграммы
    NetSetFaults(EnvPercent("CW_LOSS"), EnvPercent("CW_DUP"), EnvPercent("CW_REORDER"),
                 (unsigned)getpid() ^ (unsigned)NowNs());
    faults.trace = getenv("CW_TRACE") != NULL;
}

static int Chance(int percent) {
    return percent > 0 && RngRange(&faults.rng, 1, 100) <= percent;
}

static void Trace(char dir, const struct sockaddr_in *peer, const char *buf, int len) {
    if (!faults.trace) {
        return;
    }
    char name[48] = "server";
    if (peer) {
        NetAddrName(peer, name, sizeof(name));
    }
    while (len > 0 && buf[len - 1] == '\n') {
        --len;
    }
    const char *nl = memchr(buf, '\n', (size_t)len);  // снимок - несколько строк, хватит первой
    dprintf(2, "udp %c %s | %.*s%s\n", dir, name, nl ? (int)(nl - buf) : len, buf,
            nl ? " ..." : "");
}

static void Put(int fd, const struct sockaddr_in *to, const char *buf, int len) {
    // ошибку не проверяем: для UDP "не ушло" и "потерялось в пути" - одно и то же,
    // сообщение повторит канал (в том числе пока сервер ещё не запущен: ECONNREFUSED)
    ssize_t r = to ? sendto(fd, buf, (size_t)len, 0, (const struct sockaddr *)to, sizeof(*to))
                   : send(fd, buf, (size_t)len, 0);
    if (r == len) {
        ++netStats.sent;
        Trace('>', to, buf, len);
    }
}

void NetSendTo(int fd, const struct sockaddr_in *to, const char *buf, int len) {
    ReadEnv();
    if (fd < 0 || len <= 0 || len > DGRAM_MAX) {
        return;
    }
    if (Chance(faults.loss)) {
        ++netStats.dropped;
        Trace('x', to, buf, len);
        return;
    }
    if (!held.len && Chance(faults.reorder)) {
        held.len = len;
        held.fd = fd;
        held.hasTo = to != NULL;
        if (to) {
            held.to = *to;
        }
        memcpy(held.buf, buf, (size_t)len);
        return;
    }
    Put(fd, to, buf, len);
    if (Chance(faults.dup)) {
        Put(fd, to, buf, len);
    }
    if (held.len) {
        Put(held.fd, held.hasTo ? &held.to : NULL, held.buf, held.len);
        held.len = 0;
    }
}

int NetRecv(int fd, char *buf, int size, struct sockaddr_in *from) {
    ReadEnv();
    struct sockaddr_in addr;
    socklen_t alen = sizeof(addr);
    memset(&addr, 0, sizeof(addr));
    ssize_t r = recvfrom(fd, buf, (size_t)size - 1, MSG_DONTWAIT, (struct sockaddr *)&addr, &alen);
    if (r < 0) {
        return -1;  // пусто, EINTR или ICMP "порт закрыт": ждём дальше, молчание заметит канал
    }
    buf[r] = '\0';
    ++netStats.received;
    if (from) {
        *from = addr;
    }
    Trace('<', from ? &addr : NULL, buf, (int)r);
    return (int)r;
}

void NetAddrName(const struct sockaddr_in *addr, char *buf, int size) {
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &addr->sin_addr, ip, sizeof(ip));
    snprintf(buf, size, "%s:%d", ip, ntohs(addr->sin_port));
}

/// Приёмный буфер побольше: сервер читает датаграммы всех клиентов из одного сокета.
static void Tune(int fd) {
    int bytes = 256 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
}

int NetBind(const char *ip, int port, char *err, int errSize) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        snprintf(err, errSize, "bad IPv4 address '%s'", ip);
        return -1;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        snprintf(err, errSize, "socket: %s", strerror(errno));
        return -1;
    }
    // без SO_REUSEADDR: второй сервер на том же порту должен получить ошибку, а не часть датаграмм
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        snprintf(err, errSize, "bind %s:%d: %s", ip, port, strerror(errno));
        close(fd);
        return -1;
    }
    Tune(fd);
    return fd;
}

int NetOpen(const char *host, int port, char *err, int errSize) {
    char service[8];
    snprintf(service, sizeof(service), "%d", port);
    struct addrinfo hints, *list = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    int rc = getaddrinfo(host, service, &hints, &list);
    if (rc != 0) {
        snprintf(err, errSize, "cannot resolve '%s': %s", host, gai_strerror(rc));
        return -1;
    }
    for (struct addrinfo *a = list; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
            freeaddrinfo(list);
            Tune(fd);
            return fd;
        }
        close(fd);
    }
    freeaddrinfo(list);
    snprintf(err, errSize, "cannot open a socket to %s:%d: %s", host, port, strerror(errno));
    return -1;
}

void NetStatsText(char *buf, int size) {
    int n = snprintf(buf, size, "udp: %ld datagrams out, %ld in, %ld resent, %ld duplicates",
                     netStats.sent, netStats.received, netStats.resent, netStats.duplicates);
    if (netStats.dropped > 0 && n > 0 && n < size) {
        snprintf(buf + n, size - n, ", %ld lost on purpose", netStats.dropped);
    }
}

int NetParsePort(const char *s, int *port) {
    if (ParseInt(s, port) != 0 || *port < 1 || *port > 65535) {
        dprintf(2, "bad port '%s': expected a number 1..65535\n", s);
        return -1;
    }
    return 0;
}
