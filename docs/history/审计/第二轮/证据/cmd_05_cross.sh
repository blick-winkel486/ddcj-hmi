#!/bin/bash
set -o pipefail
E="/mnt/d/it/实习/电卫士/docs/history/审计/第二轮/证据"
S="/mnt/d/it/实习/电卫士/qt-app"
B="$HOME/rk3568/build"
cd "$S" || exit 91
{
    echo "WORKING_DIRECTORY=$S"
    echo "COMMAND: timeout 900s bash ./交叉编译.sh  (无 deploy 参数)"
    timeout --signal=TERM --kill-after=15s 900s bash ./交叉编译.sh
    s=$?
    echo "CROSS_BUILD_EXIT=$s"
    exit "$s"
} 2>&1 | tee "$E/09_cross_全量构建.log"
s=${PIPESTATUS[0]}
{
    echo "CROSS_BUILD_EXIT=$s"
    echo "CROSS_BUILD_DIR=$B"
    echo "=== qmake feature switches and link flags ==="
    if [ -f "$B/Makefile" ]; then
        grep -nE 'DDCJ_HAVE_(GST|RKNN)|lrknnrt|gstreamer|^(CC|CXX)[[:space:]]*=' "$B/Makefile" || true
    else
        echo "Makefile missing"
    fi
    echo "=== target pkg-config modules ==="
    PKG_CONFIG_SYSROOT_DIR="$HOME/rk3568/sysroot" \
    PKG_CONFIG_LIBDIR="$HOME/rk3568/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:$HOME/rk3568/sysroot/usr/share/pkgconfig" \
        pkg-config --modversion gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0 2>&1 || true
    echo "=== RKNN files in sysroot ==="
    ls -l "$HOME/rk3568/sysroot/usr/include/rknn_api.h" \
          "$HOME/rk3568/sysroot/usr/lib/aarch64-linux-gnu/librknnrt.so" 2>&1 || true
} >"$E/10_cross_宏与依赖.log" 2>&1
{
    echo "CROSS_BUILD_EXIT=$s"
    if [ -f "$B/ddcj_terminal" ]; then
        ls -lh "$B/ddcj_terminal" "$B/ddcj_terminal.unstripped" 2>&1 || true
        sha256sum "$B/ddcj_terminal"
        file "$B/ddcj_terminal" "$B/ddcj_terminal.unstripped" 2>&1 || true
        echo "=== ELF header (stripped deliverable) ==="
        readelf -h "$B/ddcj_terminal"
        echo "=== program interpreter ==="
        readelf -l "$B/ddcj_terminal"
        echo "=== dynamic section (stripped deliverable) ==="
        readelf -d "$B/ddcj_terminal"
        echo "=== dynamic symbols: RKNN/GST linkage ==="
        readelf --dyn-syms --wide "$B/ddcj_terminal" | grep -Ei 'rknn|gst_' || true
        echo "=== section presence: stripped vs unstripped ==="
        readelf -S "$B/ddcj_terminal"
        readelf -S "$B/ddcj_terminal.unstripped" 2>&1 || true
    else
        echo "cross binary missing"
    fi
} >"$E/11_cross_ELF与动态链接.log" 2>&1
exit "$s"