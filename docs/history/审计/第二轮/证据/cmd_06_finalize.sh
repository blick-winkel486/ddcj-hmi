#!/bin/bash
E="/mnt/d/it/实习/电卫士/docs/history/审计/第二轮/证据"
R="/mnt/d/it/实习/电卫士"
H="/tmp/ddcj-r2-host-1501d83-audit"
C="$HOME/rk3568/build"
{
    date -u +%Y-%m-%dT%H:%M:%SZ
    echo "HEAD=$(git -C "$R" rev-parse HEAD)"
    echo "TAG=$(git -C "$R" describe --tags --exact-match HEAD)"
    echo "=== tracked business-source diff against baseline ==="
    git -C "$R" diff --stat 1501d83 -- \
        qt-app/src qt-app/tests qt-app/qt-app.pro qt-app/qml.qrc qt-app/交叉编译.sh
    git -C "$R" diff --exit-code 1501d83 -- \
        qt-app/src qt-app/tests qt-app/qt-app.pro qt-app/qml.qrc qt-app/交叉编译.sh
    echo "BUSINESS_SOURCE_DIFF_EXIT=$?"
    echo "=== working tree (audit evidence included) ==="
    git -C "$R" status --short
    echo "=== exact artifact sizes ==="
    stat -c '%n %s bytes' "$H/ddcj_terminal" \
        "$C/ddcj_terminal" "$C/ddcj_terminal.unstripped"
    file "$C/ddcj_terminal" "$C/ddcj_terminal.unstripped"
    echo "=== qrc entries ==="
    /usr/lib/qt5/bin/rcc --list "$R/qt-app/qml.qrc" | wc -l
    echo "=== compiler warning counts ==="
    printf 'host_make_warning_count='
    grep -c 'warning:' "$E/02_host_make.log" || true
    printf 'tests_make_warning_count='
    grep -c 'warning:' "$E/05_tests_make.log" || true
    printf 'cross_make_warning_count='
    grep -c 'warning:' "$E/09_cross_全量构建.log" || true
    echo "=== runtime warning/error counts ==="
    printf 'smoke_recursive_layout_count='
    grep -c 'Qt Quick Layouts: Detected recursive rearrange' "$E/07_host_普通冒烟.log" || true
    printf 'pages_recursive_layout_count='
    grep -c 'Qt Quick Layouts: Detected recursive rearrange' "$E/08_host_页面遍历.log" || true
    printf 'smoke_qml_reference_type_syntax_error_count='
    grep -cE 'QQml.*[Ee]rror|ReferenceError|TypeError|SyntaxError' "$E/07_host_普通冒烟.log" || true
    printf 'pages_qml_reference_type_syntax_error_count='
    grep -cE 'QQml.*[Ee]rror|ReferenceError|TypeError|SyntaxError' "$E/08_host_页面遍历.log" || true
    printf 'pages_failed_or_mismatch_count='
    grep -cE '\[shot\] (FAILED|MISMATCH)' "$E/08_host_页面遍历.log" || true
    printf 'page_png_count='
    ls -1 /tmp/ddcj-r2-shots-1501d83-audit/*.png | wc -l
    echo "=== test totals ==="
    grep '^Totals:' "$E/06_tests_run.log"
    echo "=== process residue ==="
    if pgrep -af '[d]dcj_terminal|[r]tu_slave_pty|[交]叉编译.sh|[m]ake -j|[a]arch64-none-linux-gnu-g\+\+'; then
        echo "PROCESS_RESIDUE=yes"
    else
        echo "PROCESS_RESIDUE=no"
    fi
} >"$E/12_收尾数字与洁净核对.log" 2>&1
sed -n '1,240p' "$E/12_收尾数字与洁净核对.log"