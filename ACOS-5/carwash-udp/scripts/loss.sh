#!/bin/bash
# Как работа линии зависит от потерь: scripts/loss.sh [ПОТЕРИ...]  (проценты, по умолчанию 0 10 20 30)
# На каждый уровень - обычный день с теми же seed; печатает, сколько машин вымыто, сколько
# датаграмм отправил сервер и сколько из них были повторами. Переменные: SEEDS, D, PORT.
cd "$(dirname "$0")/.." || exit 1
LEVELS=${*:-0 10 20 30}
SEEDS=${SEEDS:-1 2 3 4 5}
D=${D:-20}
port=${PORT:-5600}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
printf '%6s %5s %5s %7s %9s %8s %6s %5s\n' loss% seed code washed datagrams resent lost viol
for loss in $LEVELS; do
    for seed in $SEEDS; do
        port=$((port + 1))
        CW_LOSS=$loss LOGS="$TMP/logs" PORT=$port scripts/run.sh -q -d "$D" -s "$seed" \
            -l "$TMP/j.log" > "$TMP/out" 2>&1
        code=$?
        udp=$(grep '^udp:' "$TMP/out" | tail -1)
        printf '%6s %5s %5s %7s %9s %8s %6s %5s\n' "$loss" "$seed" "$code" \
            "$(sed -n 's/^Cars:.*washed \([0-9]*\).*/\1/p' "$TMP/out")" \
            "$(echo "$udp" | sed 's/udp: \([0-9]*\) datagrams.*/\1/')" \
            "$(echo "$udp" | sed 's/.* \([0-9]*\) resent.*/\1/')" \
            "$(echo "$udp" | sed -n 's/.* \([0-9]*\) lost on purpose.*/\1/p' | grep . || echo 0)" \
            "$(sed -n 's/^Invariant violations: //p' "$TMP/out")"
    done
done
