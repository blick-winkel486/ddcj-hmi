#!/bin/bash
set -o pipefail
E="/mnt/d/it/实习/电卫士/docs/history/审计/第二轮/证据"
B="/tmp/ddcj-r2-host-1501d83-audit"
S="/mnt/d/it/实习/电卫士/qt-app"
mkdir -p "$E"
if [ -e "$B" ]; then
    echo "拒绝复用已有目录，无法证明全量构建: $B" >&2
    exit 90
fi
mkdir -p "$B"
{
    echo "COMMAND: bounded environment inventory"
    date -u +%Y-%m-%dT%H:%M:%SZ
    uname -a
    sed -n '1,12p' /etc/os-release
    echo "qmake:"
    command -v qmake
    qmake -v
    echo "make:"
    make --version | sed -n '1p'
    echo "compiler:"
    g++ --version | sed -n '1p'
    echo "nproc=$(nproc)"
    echo "git=$(git -C /mnt/d/it/实习/电卫士 rev-parse HEAD)"
    echo "host pkg-config GST:"
    pkg-config --modversion gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0 2>&1 || true
    echo "host rknn_api.h=$(test -e /usr/include/rknn_api.h && echo present || echo absent)"
    echo "host librknnrt.so=$(test -e /usr/lib/librknnrt.so && echo present || echo absent)"
    echo "cross qmake:"
    ~/rk3568/host/bin/qmake -v 2>&1 || true
    echo "cross sysroot=$(test -d ~/rk3568/sysroot && echo present || echo absent)"
    echo "HOST_BUILD_DIR=$B"
} >"$E/00_环境.log" 2>&1
cd "$B" || exit 91
{
    echo "WORKING_DIRECTORY=$B"
    echo "COMMAND: timeout 60s qmake $S/qt-app.pro"
    timeout 60s qmake "$S/qt-app.pro"
    s=$?
    echo "QMAKE_EXIT=$s"
    exit "$s"
} 2>&1 | tee "$E/01_host_qmake.log"
s=${PIPESTATUS[0]}
if [ "$s" -ne 0 ]; then exit "$s"; fi
{
    echo "WORKING_DIRECTORY=$B"
    echo "COMMAND: timeout 720s make -j4"
    timeout --signal=TERM --kill-after=10s 720s make -j4
    s=$?
    echo "MAKE_EXIT=$s"
    exit "$s"
} 2>&1 | tee "$E/02_host_make.log"
s=${PIPESTATUS[0]}
if [ "$s" -ne 0 ]; then exit "$s"; fi
{
    echo "HOST_BUILD_DIR=$B"
    ls -lh "$B/ddcj_terminal" "$B/qrc_qml.cpp" "$B/qrc_qml.o"
    sha256sum "$B/ddcj_terminal"
    file "$B/ddcj_terminal" "$B/qrc_qml.o"
    echo "=== ELF header ==="
    readelf -h "$B/ddcj_terminal"
    echo "=== dynamic section ==="
    readelf -d "$B/ddcj_terminal"
    echo "=== host ldd ==="
    ldd "$B/ddcj_terminal"
    echo "=== qmake resource and optional-feature rules ==="
    grep -nE 'qrc_qml|/rcc|DDCJ_HAVE_(GST|RKNN)' "$B/Makefile" || true
    echo "=== qrc entries ==="
    /usr/lib/qt5/bin/rcc --list "$S/qml.qrc"
    echo "=== source objects ==="
    printf 'object_count='
    printf '%s\n' "$B"/*.o | wc -l
} >"$E/03_host_产物与资源.log" 2>&1