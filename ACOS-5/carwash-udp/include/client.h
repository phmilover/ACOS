/**
 * @file client.h
 * @brief Общее для клиентов: регистрация на сервере, часы модели, приём строк.
 *
 * Часы модели клиент ведёт сам: сервер присылает текущую минуту в WELCOME и в OPEN (въезд
 * открыт). Дальше клиент считает минуты по своим часам (-d мс на минуту у всех одинаково,
 * берётся из WELCOME), поэтому в ленте клиента то же время, что и у сервера.
 *
 * Повторы, подтверждения и пинги идут внутри SessionRecv, поэтому клиент, который чего-то
 * ждёт (конца операции, следующей машины), ждёт именно в ней.
 */
#ifndef CLIENT_H
#define CLIENT_H

#include "chan.h"

typedef struct {
    Chan ch;
    const char *name;  ///< имя программы для сообщений об ошибках
    int delayMs;       ///< миллисекунд на минуту модели
    long long baseNs;  ///< момент, когда была минута baseMinute
    int baseMinute;
} Session;

/**
 * @brief Открывает сокет к @p host:@p port, отправляет @p hello и ждёт WELCOME.
 *
 * Сервер мог ещё не запуститься: регистрация повторяется до @p seconds секунд. Отказ
 * "already online" тоже повторяется: прежний клиент мог быть убит, а сервер ещё не заметил.
 * @param[out] welcome строка WELCOME целиком
 * @return 0 или -1 (причина уже в stderr: нет сервера, отказ REJECT)
 */
int SessionOpen(Session *s, const char *name, const char *host, int port, int seconds,
                const char *hello, char *welcome, int size);

/// Минута модели по часам клиента.
int SessionNow(const Session *s);
/// Часы: сейчас минута @p minute (WELCOME, OPEN).
void SessionSync(Session *s, int minute);

/// Сообщение серверу с гарантией доставки.
void SessionSend(Session *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/**
 * @brief Следующая строка от сервера не дольше @p timeoutMs (-1 - без ограничения).
 * @return 1 - строка, 0 - время вышло, -1 - сервер пропал, -3 - Ctrl+C пользователя
 */
int SessionRecv(Session *s, char *line, int size, int timeoutMs);

/// Вежливо отключается: BYE, ожидание подтверждения (не дольше секунды) и закрытие сокета.
void SessionBye(Session *s);

/**
 * @brief Печатает причину остановки из строки "STOP <код> <текст>" и возвращает 0.
 *
 * Клиент, остановленный сервером, завершается штатно, с кодом 0.
 */
int SessionStopped(const Session *s, const char *line);

#endif
