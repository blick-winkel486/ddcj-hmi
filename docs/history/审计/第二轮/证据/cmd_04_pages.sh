#!/bin/bash
set -o pipefail
E="/mnt/d/it/实习/电卫士/docs/history/审计/第二轮/证据"
B="/tmp/ddcj-r2-host-1501d83-audit"
S="/tmp/ddcj-r2-shots-1501d83-audit"
if [ ! -x "$B/ddcj_terminal" ]; then
    echo "host binary missing: $B/ddcj_terminal" >&2
    exit 91
fi
if [ -e "$S" ]; then
    echo "拒绝复用已有截图目录: $S" >&2
    exit 90
fi
mkdir -p "$B/page-home" "$B/page-xdg" "$S"
chmod 700 "$B/page-xdg"
cd "$B" || exit 92
{
    echo "目的: 仅遍历页面/滚动帧/弹窗以发现 QML 运行错误，不作视觉验收"
    echo "COMMAND: HOME=$B/page-home XDG_RUNTIME_DIR=$B/page-xdg DDCJ_MODBUS=none DDCJ_SHOT_DIR=$S QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software timeout -k 8s 180s ./ddcj_terminal"
    HOME="$B/page-home" XDG_RUNTIME_DIR="$B/page-xdg" \
        DDCJ_MODBUS=none DDCJ_SHOT_DIR="$S" \
        QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
        timeout --signal=TERM --kill-after=8s 180s "$B/ddcj_terminal"
    s=$?
    echo "PAGE_TRAVERSE_EXIT=$s"
    printf 'PNG_COUNT='
    ls -1 "$S"/*.png 2>/dev/null | wc -l
    echo "=== QML/crash/shot scan ==="
    grep -nEi 'QQml|ReferenceError|TypeError|SyntaxError|Segmentation fault|core dumped|Aborted|ASSERT|crash|\[shot\] (FAILED|MISMATCH)' "$E/08_host_页面遍历.log" 2>/dev/null || true
    echo "=== remaining app processes ==="
    pgrep -af '[d]dcj_terminal' || true
    exit 0
} 2>&1 | tee "$E/08_host_页面遍历.log"