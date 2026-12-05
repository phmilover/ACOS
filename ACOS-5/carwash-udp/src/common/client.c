#include "client.h"

#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

#define TICK_MS    10                     ///< как часто проверять повторы и пинги
#define BYE_MS     1000                   ///< сколько ждать подтверждения BYE
#define HELLO_MS   500                    ///< как часто повторять HELLO, пока нет WELCOME
#define BUSY_TRIES (CHAN_DEAD_MS + 1500)  ///< мс повторов после "already online"

/// Ждёт датаграммы не дольше @p ms и разбирает все пришедшие.
static void Pump(Chan *ch, int ms) {
    struct pollfd p = {ch->fd, POLLIN, 0};
    if (poll(&p, 1, ms) <= 0) {
        return;
    }
    char buf[DGRAM_MAX];
    Dgram d;
    // не больше окна за раз: иначе непрерывный поток не даст отдать строки программе
    for (int i = 0; i < CHAN_WINDOW / 2 && NetRecv(ch->fd, buf, sizeof(buf), NULL) >= 0; ++i) {
        if (ChanParse(buf, &d) == 0) {
            ChanInput(ch, &d);
            if (d.kind == 'U') {
                break;  // следующий снимок затёр бы строки этого
            }
        }
    }
}

int SessionOpen(Session *s, const char *name, const char *host, int port, int seconds,
                const char *hello, char *welcome, int size) {
    memset(s, 0, sizeof(*s));
    s->name = name;
    s->delayMs = 100;
    s->baseNs = NowNs();
    char err[200];
    int fd = NetOpen(host, port, err, sizeof(err));
    if (fd < 0) {
        dprintf(2, "%s: %s\n", name, err);
        return -1;
    }
    uint32_t sid = ((uint32_t)getpid() * 2654435761U) ^ (uint32_t)NowNs();
    ChanInit(&s->ch, fd, NULL, sid ? sid : 1U);
    ChanSend(&s->ch, hello);
    long long deadline = NowNs() + ((long long)seconds * 1000000000LL);
    long long busyUntil = 0, nextHello = NowNs() + (HELLO_MS * 1000000LL);
    while (!gotInterrupt) {
        Pump(&s->ch, TICK_MS);
        while (ChanNext(&s->ch, welcome, size)) {
            if (strncmp(welcome, "WELCOME ", 8) == 0) {
                return 0;
            }
            if (strncmp(welcome, "REJECT ", 7) == 0) {
                if (strstr(welcome, "already online")) {
                    if (busyUntil == 0) {
                        busyUntil = NowNs() + (BUSY_TRIES * 1000000LL);
                    }
                    if (NowNs() < busyUntil) {
                        continue;  // повторим HELLO: место может освободиться
                    }
                }
                dprintf(2, "%s: the server refused: %s\n", name, welcome + 7);
                close(fd);
                return -1;
            }
        }
        // тишина до WELCOME - не повод сдаваться: сервер мог ещё не запуститься
        s->ch.heardNs = NowNs();
        s->ch.reset = 0;
        ChanTick(&s->ch);
        // Подтверждение HELLO ещё не ответ: отказ (U) мог потеряться или устареть, поэтому
        // HELLO повторяется до WELCOME. Принятый сервером повтор он отбросит как дубль.
        if (NowNs() >= nextHello) {
            ChanRepeatFirst(&s->ch);
            nextHello = NowNs() + (HELLO_MS * 1000000LL);
        }
        if (NowNs() >= deadline) {
            break;
        }
    }
    dprintf(2, "%s: %s %s:%d\n", name,
            gotInterrupt ? "interrupted while registering at" : "no answer from the server at",
            host, port);
    close(fd);
    return -1;
}

int SessionNow(const Session *s) {
    long long ms = (NowNs() - s->baseNs) / 1000000LL;
    return s->baseMinute + (ms < 0 ? 0 : (int)(ms / s->delayMs));
}

void SessionSync(Session *s, int minute) {
    s->baseMinute = minute;
    s->baseNs = NowNs();
}

void SessionSend(Session *s, const char *fmt, ...) {
    char line[LINE_MAX_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    ChanSend(&s->ch, line);  // переполнение окна означает, что сервер молчит - заметит ChanTick
}

int SessionRecv(Session *s, char *line, int size, int timeoutMs) {
    long long deadline = timeoutMs >= 0 ? NowNs() + ((long long)timeoutMs * 1000000LL) : 0;
    int polled = 0;
    for (;;) {
        // флаг - до ожидания: сигнал мог прийти вне poll, и тогда EINTR не будет
        if (gotInterrupt) {
            return -3;
        }
        if (ChanNext(&s->ch, line, size)) {
            return 1;
        }
        if (s->ch.reset || ChanTick(&s->ch) != 0) {
            return -1;
        }
        int left = TICK_MS;
        if (timeoutMs >= 0) {
            long long ms = (deadline - NowNs()) / 1000000LL;
            if (ms <= 0 && polled) {
                return 0;
            }
            if (ms < left) {
                left = ms > 0 ? (int)ms : 0;
            }
        }
        Pump(&s->ch, left);
        polled = 1;
    }
}

void SessionBye(Session *s) {
    if (!s->ch.reset) {
        ChanSend(&s->ch, "BYE");
        long long deadline = NowNs() + (BYE_MS * 1000000LL);
        char line[LINE_MAX_LEN];
        while (!ChanFlushed(&s->ch) && !s->ch.reset && NowNs() < deadline) {
            Pump(&s->ch, TICK_MS);
            while (ChanNext(&s->ch, line, sizeof(line))) {
                // всё, что сервер ещё слал, уже не нужно
            }
            ChanTick(&s->ch);
        }
    }
    close(s->ch.fd);
}

int SessionStopped(const Session *s, const char *line) {
    int code = 0, off = 0;
    sscanf(line, "STOP %d %n", &code, &off);
    dprintf(1, "%s: the server stopped the line (%s, server exit code %d), exiting\n", s->name,
            off > 0 ? line + off : "?", code);
    return 0;
}
