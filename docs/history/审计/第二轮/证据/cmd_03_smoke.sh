#!/bin/bash
set -o pipefail
E="/mnt/d/it/实习/电卫士/docs/history/审计/第二轮/证据"
B="/tmp/ddcj-r2-host-1501d83-audit"
if [ ! -x "$B/ddcj_terminal" ]; then
    echo "host binary missing: $B/ddcj_terminal" >&2
    exit 91
fi
mkdir -p "$B/smoke-home" "$B/smoke-xdg"
chmod 700 "$B/smoke-xdg"
cd "$B" || exit 92
{
    echo "WORKING_DIRECTORY=$B"
    echo "COMMAND: env -u DDCJ_SHOT_DIR HOME=$B/smoke-home XDG_RUNTIME_DIR=$B/smoke-xdg DDCJ_MODBUS=none QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software timeout -k 8s 15s ./ddcj_terminal"
    env -u DDCJ_SHOT_DIR HOME="$B/smoke-home" XDG_RUNTIME_DIR="$B/smoke-xdg" \
        DDCJ_MODBUS=none QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
        timeout --signal=TERM --kill-after=8s 15s "$B/ddcj_terminal"
    s=$?
    echo "SMOKE_EXIT=$s (124=进程存活至有界超时后由 timeout 终止)"
    echo "=== QML/crash scan ==="
    grep -nEi 'QQml|ReferenceError|TypeError|SyntaxError|Segmentation fault|core dumped|Aborted|ASSERT|crash|\[shot\]' "$E/07_host_普通冒烟.log" 2>/dev/null || true
    echo "=== remaining app processes ==="
    pgrep -af '[d]dcj_terminal' || true
    exit 0
} 2>&1 | tee "$E/07_host_普通冒烟.log"