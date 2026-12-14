#!/bin/bash
set -o pipefail
E="/mnt/d/it/实习/电卫士/docs/history/审计/第二轮/证据"
B="/tmp/ddcj-r2-tests-1501d83-audit"
S="/mnt/d/it/实习/电卫士/qt-app/tests"
if [ -e "$B" ]; then
    echo "拒绝复用已有目录，无法证明全量构建: $B" >&2
    exit 90
fi
mkdir -p "$B"
cd "$B" || exit 91
{
    echo "WORKING_DIRECTORY=$B"
    echo "COMMAND: timeout 60s qmake $S/tests.pro"
    timeout 60s qmake "$S/tests.pro"
    s=$?
    echo "TEST_QMAKE_EXIT=$s"
    exit "$s"
} 2>&1 | tee "$E/04_tests_qmake.log"
s=${PIPESTATUS[0]}
if [ "$s" -ne 0 ]; then exit "$s"; fi
{
    echo "WORKING_DIRECTORY=$B"
    echo "COMMAND: timeout 360s make -j4"
    timeout --signal=TERM --kill-after=10s 360s make -j4
    s=$?
    echo "TEST_MAKE_EXIT=$s"
    exit "$s"
} 2>&1 | tee "$E/05_tests_make.log"
s=${PIPESTATUS[0]}
if [ "$s" -ne 0 ]; then exit "$s"; fi
{
    echo "WORKING_DIRECTORY=$B"
    file "$B/ddcj_pure_tests"
    echo "COMMAND: QT_QPA_PLATFORM=offscreen timeout 180s ./ddcj_pure_tests"
    QT_QPA_PLATFORM=offscreen timeout --signal=TERM --kill-after=5s 180s "$B/ddcj_pure_tests"
    s=$?
    echo "TEST_RUN_EXIT=$s"
    exit "$s"
} 2>&1 | tee "$E/06_tests_run.log"
exit ${PIPESTATUS[0]}