#!/bin/bash
# Покрытие кода тестами (цель coverage): tests/coverage.sh LLVM_PROFDATA LLVM_COV
# Бинарники из bin-cov/ пишут по профилю на процесс; убитые kill -9 свой профиль не пишут.
cd "$(dirname "$0")/.." || exit 1
rm -rf build-cov/prof
mkdir -p build-cov/prof
LLVM_PROFILE_FILE="$PWD/build-cov/prof/%p.profraw" tests/run_tests.sh bin-cov || exit 1
"$1" merge -sparse build-cov/prof/*.profraw -o build-cov/cw.profdata || exit 1
objects=()
for f in bin-cov/cw-cars bin-cov/cw-post bin-cov/cw-view bin-cov/test-chan; do
    objects+=(-object "$f")
done
"$2" report bin-cov/cw-server "${objects[@]}" -instr-profile=build-cov/cw.profdata src
