#include "chan.h"

#include <stdio.h>
#include <string.h>

#include "soft_assert.h"
#include "util.h"

#define RESEND_BURST 16  ///< сколько самых старых сообщений повторять за раз

void ChanInit(Chan *c, int fd, const struct sockaddr_in *to, uint32_t sid) {
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    if (to) {
        c->to = *to;
        c->hasTo = 1;
    }
    c->sid = sid;
    c->nextSeq = 1;
    c->expect = 1;
    c->taken = 1;
    c->rtoMs = CHAN_RTO_MS;
    c->heardNs = c->sentNs = c->resendNs = NowNs();
}

/// Новая отправка или подтверждение: пауза перед повтором снова короткая.
static void RestartTimer(Chan *c) {
    c->rtoMs = CHAN_RTO_MS;
    c->resendNs = NowNs() + (c->rtoMs * 1000000LL);
}

/// Собирает и отправляет датаграмму этого канала.
static void Emit(Chan *c, char kind, uint32_t seq, const char *body) {
    char buf[DGRAM_MAX];
    int n = snprintf(buf, sizeof(buf), "%c %08x %u %u%s%s", kind, c->sid, seq, c->expect - 1,
                     body ? " " : "", body ? body : "");
    if (n >= (int)sizeof(buf)) {
        n = (int)sizeof(buf) - 1;
    }
    NetSendTo(c->fd, c->hasTo ? &c->to : NULL, buf, n);
    c->sentNs = NowNs();
}

int ChanParse(const char *buf, Dgram *d) {
    int used = 0;
    if (sscanf(buf, "%c %x %u %u%n", &d->kind, &d->sid, &d->seq, &d->ack, &used) != 4 ||
        !strchr("DUAX", d->kind)) {
        return -1;
    }
    d->body = buf + used;
    if (*d->body == ' ') {
        ++d->body;
    }
    return 0;
}

int ChanSend(Chan *c, const char *line) {
    if (c->nextSeq - c->acked > CHAN_WINDOW) {
        return -1;  // сосед давно ничего не подтверждает
    }
    uint32_t seq = c->nextSeq++;
    char *slot = c->out[seq % CHAN_WINDOW];
    int n = snprintf(slot, LINE_MAX_LEN, "%s", line);
    (void)SOFT_ASSERT(n < LINE_MAX_LEN, "protocol line is too long, it is cut");
    slot[strcspn(slot, "\r\n")] = '\0';
    if (seq == c->acked + 1) {
        RestartTimer(c);
    }
    Emit(c, 'D', seq, slot);
    return 0;
}

void ChanRepeatFirst(Chan *c) {
    if (c->nextSeq > 1 && c->nextSeq <= CHAN_WINDOW) {
        ++netStats.resent;
        Emit(c, 'D', 1, c->out[1]);
    }
}

void ChanSendLoose(Chan *c, const char *lines) {
    Emit(c, 'U', ++c->uSent, lines);
}

void ChanInput(Chan *c, const Dgram *d) {
    if (d->sid != c->sid && !(d->kind == 'U' && d->sid == 0)) {
        return;  // датаграмма прошлого запуска
    }
    c->heardNs = NowNs();
    if (d->kind == 'X') {
        c->reset = 1;
        return;
    }
    // подтверждение есть в любой датаграмме; старое (переставленная копия) ничего не меняет
    if (d->ack > c->acked && d->ack < c->nextSeq) {
        c->acked = d->ack;
        RestartTimer(c);
    }
    if (d->kind == 'U') {
        if (d->seq != 0 && d->seq <= c->uSeen) {
            return;  // снимок старее уже показанного
        }
        c->uSeen = d->seq;
        c->looseLen = snprintf(c->loose, sizeof(c->loose), "%s", d->body);
        if (c->looseLen >= (int)sizeof(c->loose)) {
            c->looseLen = (int)sizeof(c->loose) - 1;
        }
        c->loosePos = 0;
    } else if (d->kind == 'D') {
        uint32_t i = d->seq % CHAN_WINDOW;
        if (d->seq < c->expect) {
            ++netStats.duplicates;  // наше подтверждение потерялось
        } else if (d->seq - c->taken < CHAN_WINDOW) {
            if (c->present[i]) {
                ++netStats.duplicates;
            } else {
                // пришедшее раньше времени запоминаем: повторять придётся только пропуск
                snprintf(c->in[i], LINE_MAX_LEN, "%s", d->body);
                c->present[i] = 1;
            }
            while (c->expect - c->taken < CHAN_WINDOW && c->present[c->expect % CHAN_WINDOW]) {
                ++c->expect;
            }
        }
        Emit(c, 'A', 0, NULL);
    }
}

int ChanNext(Chan *c, char *out, int size) {
    if (c->taken < c->expect) {
        uint32_t i = c->taken % CHAN_WINDOW;
        snprintf(out, size, "%s", c->in[i]);
        c->present[i] = 0;
        ++c->taken;
        return 1;
    }
    if (c->loosePos < c->looseLen) {
        const char *s = c->loose + c->loosePos;
        int n = (int)strcspn(s, "\n");
        snprintf(out, size, "%.*s", n, s);
        c->loosePos += n + 1;
        return 1;
    }
    return 0;
}

int ChanTick(Chan *c) {
    long long now = NowNs();
    if (now - c->heardNs > CHAN_DEAD_MS * 1000000LL) {
        return -1;
    }
    if (!ChanFlushed(c) && now >= c->resendNs) {
        for (uint32_t seq = c->acked + 1; seq < c->nextSeq && seq <= c->acked + RESEND_BURST;
             ++seq) {
            ++netStats.resent;
            Emit(c, 'D', seq, c->out[seq % CHAN_WINDOW]);
        }
        c->rtoMs = c->rtoMs * 2 < CHAN_RTO_MAX_MS ? c->rtoMs * 2 : CHAN_RTO_MAX_MS;
        c->resendNs = now + (c->rtoMs * 1000000LL);
    }
    if (now - c->sentNs >= CHAN_PING_MS * 1000000LL) {
        Emit(c, 'A', 0, NULL);
    }
    return 0;
}

int ChanFlushed(const Chan *c) {
    return c->acked + 1 == c->nextSeq;
}

void ChanAnswer(int fd, const struct sockaddr_in *to, char kind, uint32_t sid, const char *body) {
    char buf[LINE_MAX_LEN];
    int n =
        snprintf(buf, sizeof(buf), "%c %08x 0 0%s%s", kind, sid, body ? " " : "", body ? body : "");
    if (n >= (int)sizeof(buf)) {
        n = (int)sizeof(buf) - 1;
    }
    NetSendTo(fd, to, buf, n);
}
