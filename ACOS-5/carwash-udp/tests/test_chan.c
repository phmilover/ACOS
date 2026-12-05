/*
 * Тест канала (chan.h) без сервера: два конца на двух UDP-сокетах 127.0.0.1.
 *
 * При потерях, дублях и перестановках все сообщения должны прийти по разу и по порядку в обе
 * стороны; устаревший снимок отбрасывается; чужой сеанс не принимается; молчащий сосед и
 * ответ "не знаю тебя" замечаются.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "chan.h"
#include "util.h"

#define MESSAGES 600

static int failures = 0;

static void Check(int ok, const char *what) {
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static Chan left, right;

/// Два сокета на свободных портах, "подключённые" друг к другу.
static void Pair(void) {
    int fd[2];
    struct sockaddr_in addr[2];
    for (int i = 0; i < 2; ++i) {
        char err[100];
        fd[i] = NetBind("127.0.0.1", 0, err, sizeof(err));
        socklen_t len = sizeof(addr[i]);
        if (fd[i] < 0 || getsockname(fd[i], (struct sockaddr *)&addr[i], &len) != 0) {
            perror("socket");
            exit(1);
        }
    }
    if (connect(fd[0], (struct sockaddr *)&addr[1], sizeof(addr[1])) != 0 ||
        connect(fd[1], (struct sockaddr *)&addr[0], sizeof(addr[0])) != 0) {
        perror("connect");
        exit(1);
    }
    ChanInit(&left, fd[0], NULL, 0x1234);
    ChanInit(&right, fd[1], NULL, 0x1234);
}

static void Close(void) {
    close(left.fd);
    close(right.fd);
}

static void Pump(Chan *c) {
    char buf[DGRAM_MAX];
    Dgram d;
    while (NetRecv(c->fd, buf, sizeof(buf), NULL) >= 0) {
        if (ChanParse(buf, &d) == 0) {
            ChanInput(c, &d);
        }
    }
}

/// Принимает всё готовое и проверяет, что номера идут подряд. @return сколько принято всего
static int Drain(Chan *c, int expected, int *inOrder) {
    char line[LINE_MAX_LEN];
    while (ChanNext(c, line, sizeof(line))) {
        int n = -1;
        if (sscanf(line, "MSG %d", &n) != 1 || n != expected) {
            *inOrder = 0;
        }
        ++expected;
    }
    return expected;
}

static void Exchange(int loss, int dup, int reorder, const char *what) {
    NetSetFaults(loss, dup, reorder, 42);
    Pair();
    int sentL = 0, sentR = 0, gotL = 0, gotR = 0, inOrder = 1;
    long long deadline = NowNs() + (60LL * 1000000000LL);
    while ((gotL < MESSAGES || gotR < MESSAGES) && NowNs() < deadline) {
        char line[32];
        for (int i = 0; i < 8; ++i) {
            if (sentL < MESSAGES && left.nextSeq - left.acked <= CHAN_WINDOW) {
                snprintf(line, sizeof(line), "MSG %d", sentL++);
                ChanSend(&left, line);
            }
            if (sentR < MESSAGES && right.nextSeq - right.acked <= CHAN_WINDOW) {
                snprintf(line, sizeof(line), "MSG %d", sentR++);
                ChanSend(&right, line);
            }
        }
        usleep(1000);
        Pump(&left);
        Pump(&right);
        gotR = Drain(&right, gotR, &inOrder);
        gotL = Drain(&left, gotL, &inOrder);
        if (ChanTick(&left) != 0 || ChanTick(&right) != 0) {
            break;
        }
    }
    char text[160];
    snprintf(text, sizeof(text), "%s: %d and %d of %d messages, once and in order", what, gotR,
             gotL, MESSAGES);
    Check(gotL == MESSAGES && gotR == MESSAGES && inOrder, text);
    Close();
}

static void Loose(void) {
    NetSetFaults(0, 0, 0, 1);
    Pair();
    Dgram d;
    char line[LINE_MAX_LEN];
    ChanParse("U 00001234 5 0 SNAP new\nEND", &d);
    ChanInput(&right, &d);
    int a = ChanNext(&right, line, sizeof(line)) && strcmp(line, "SNAP new") == 0;
    int b = ChanNext(&right, line, sizeof(line)) && strcmp(line, "END") == 0;
    ChanParse("U 00001234 4 0 SNAP old", &d);
    ChanInput(&right, &d);
    Check(a && b && !ChanNext(&right, line, sizeof(line)),
          "a snapshot arrives line by line, an older one is dropped");
    ChanParse("D 00009999 1 0 MSG 0", &d);
    ChanInput(&right, &d);
    Check(!ChanNext(&right, line, sizeof(line)), "a datagram of another session is ignored");
    Check(ChanParse("hello there", &d) != 0 && ChanParse("Z 1 1 1", &d) != 0,
          "garbage is not a datagram");
    ChanAnswer(left.fd, NULL, 'X', 0x1234, NULL);
    usleep(10000);
    Pump(&right);
    Check(right.reset == 1, "the answer \"I do not know you\" is noticed");
    Close();
}

static void Silence(void) {
    Pair();
    left.heardNs -= (CHAN_DEAD_MS + 1) * 1000000LL;
    Check(ChanTick(&left) == -1, "a silent peer is considered gone");
    right.heardNs = NowNs();
    int full = 0;
    for (int i = 0; i <= CHAN_WINDOW; ++i) {
        full = ChanSend(&right, "MSG");
    }
    Check(full == -1 && !ChanFlushed(&right), "the window is limited when nothing is confirmed");
    Close();
}

int main(void) {
    Exchange(0, 0, 0, "clean network");
    Exchange(30, 0, 0, "30% loss");
    Exchange(0, 30, 30, "30% duplicates and 30% reordering");
    Exchange(25, 15, 15, "loss, duplicates and reordering together");
    Loose();
    Silence();
    printf("channel test: %d failure(s)\n", failures);
    return failures != 0;
}
