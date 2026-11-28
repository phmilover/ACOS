/**
 * @file net.h
 * @brief UDP: сокеты, отправка и приём датаграмм, имитация плохой сети и трассировка.
 *
 * Все датаграммы всех программ уходят через NetSendTo, поэтому плохую сеть можно устроить
 * без прав суперпользователя - переменными окружения (проценты от 0 до 100):
 *
 *   CW_LOSS=20     каждая пятая отправленная датаграмма теряется
 *   CW_DUP=10      часть датаграмм уходит дважды
 *   CW_REORDER=10  часть датаграмм задерживается и уходит после следующей
 *   CW_TRACE=1     каждая датаграмма печатается в stderr
 *
 * Надёжность поверх этого обеспечивает канал (chan.h).
 */
#ifndef NET_H
#define NET_H

#include <netinet/in.h>

#define DGRAM_MAX 4096  ///< самая длинная датаграмма (снимок для наблюдателя)

/// Счётчики датаграмм этого процесса.
typedef struct {
    long sent;        ///< отправлено (вместе с повторами и дублями)
    long received;    ///< принято
    long resent;      ///< повторных отправок сообщений без подтверждения
    long dropped;     ///< потеряно имитацией (CW_LOSS)
    long duplicates;  ///< принято сообщений, которые уже были получены
} NetStats;

extern NetStats netStats;

/**
 * @brief UDP-сокет сервера, привязанный к @p ip:@p port.
 * @param ip адрес интерфейса ("0.0.0.0" - все интерфейсы)
 * @return дескриптор или -1, причина - в @p err
 */
int NetBind(const char *ip, int port, char *err, int errSize);

/**
 * @brief UDP-сокет клиента, "подключённый" к @p host:@p port (имя или IP).
 *
 * Соединения у UDP нет: connect только запоминает адрес, и сокет принимает датаграммы лишь
 * от сервера. Запущен ли сервер, выясняет регистрация (client.h).
 * @return дескриптор или -1, причина - в @p err
 */
int NetOpen(const char *host, int port, char *err, int errSize);

/// Отправляет датаграмму; @p to = NULL для подключённого сокета клиента. Потеря - не ошибка.
void NetSendTo(int fd, const struct sockaddr_in *to, const char *buf, int len);

/**
 * @brief Принимает одну датаграмму, не блокируясь; в конце буфера ставит '\0'.
 * @param[out] from адрес отправителя или NULL
 * @return длина или -1, если принимать нечего
 */
int NetRecv(int fd, char *buf, int size, struct sockaddr_in *from);

/// "192.168.1.5:51234".
void NetAddrName(const struct sockaddr_in *addr, char *buf, int size);

/// Задаёт имитацию сбоев из программы (для тестов); иначе она берётся из окружения.
void NetSetFaults(int loss, int dup, int reorder, unsigned seed);

/// "udp: 120 datagrams out, 118 in, 3 resent" - строка для итогов.
void NetStatsText(char *buf, int size);

/// Разбирает номер порта 1..65535. @return 0 или -1 (сообщение в stderr)
int NetParsePort(const char *s, int *port);

#endif
