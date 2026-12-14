#!/bin/bash
# ============================================================
# DDCJ 七寸显控终端 Qt 界面一键运行 (WSL + WSLg)
# 用法:
#   运行Qt界面.bat        -> Qt 5.15.13 构建(板子 Debian11 同版本, 默认)
#   运行Qt界面.bat 6      -> Qt 6.4.2  构建
# 说明:
#   - 每次运行都会 touch qml.qrc 强制重编 QML 资源(只改 .qml 时 make 不会
#     自动重编, 这是已知坑), 所以改完界面直接跑本脚本即可生效;
#   - 首次运行自动 qmake + make;
#   - 脚本经 stdin 由 wsl 执行, 内容不进进程 cmdline, pkill 不会误杀自身。
# ============================================================
set -u

BASE="/mnt/d/it/实习/电卫士/qt-app"
QT6_BUILD=0
[ "${1:-}" = "6" ] && QT6_BUILD=1

# --- WSLg 显示环境; XDG_RUNTIME_DIR 指向 /tmp 绕过 /run/user 权限残留问题 ---
export XDG_RUNTIME_DIR="/tmp/wslrt-$(id -u)"
mkdir -p "$XDG_RUNTIME_DIR" 2>/dev/null
chmod 700 "$XDG_RUNTIME_DIR" 2>/dev/null
export DISPLAY="${DISPLAY:-:0}"

cd "$BASE" || { echo "[ERR] project not found: $BASE"; exit 1; }

if [ "$QT6_BUILD" = "1" ]; then
    # ★ G-205（2026-12-10）：Qt6 构建产物放进独立 build 目录 —— 原来直接写在工程根
    #   （$BASE），与源码、Qt5 产物混放：清理不便，也容易被"根目录下有个 ddcj_terminal"
    #   误导成 Qt5 产物。
    BUILD="$BASE/build-qt6"; QMAKE="qmake6"; VER="Qt6.4.2"
else
    BUILD="$BASE/build-qt5"; QMAKE="qmake"; VER="Qt5.15.13 (board version)"
fi

# --- 首次运行: 生成 Makefile ---
if [ ! -f "$BUILD/Makefile" ]; then
    echo "[build] first run: generating Makefile ($VER)"
    mkdir -p "$BUILD"
    ( cd "$BUILD" && "$QMAKE" "$BASE/qt-app.pro" ) || { echo "[ERR] qmake failed"; exit 1; }
fi

# --- 强制重编 QML 资源 + 增量编译(改了 .qml 也能生效) ---
echo "[build] $VER incremental build..."
touch "$BASE/qml.qrc"
( cd "$BUILD" && make -j"$(nproc)" ) || { echo "[ERR] build failed, see messages above"; exit 1; }

# --- 杀掉旧实例后启动(脚本内容不在 cmdline 中, 不会自杀) ---
#    多等 1.5s 让 WSLg 合成器销毁旧窗口, 否则残留"幽灵窗口"(进程已死但定格, 点击无响应)
pkill -f 'ddcj[_]terminal' 2>/dev/null
sleep 1.5

echo "[run] $VER -> launching on WSLg desktop..."
cd "$BUILD"
# 后台启动 + 存活自检: 启动后 3 秒还在, 才算真的起来了
./ddcj_terminal -platform xcb &
APP_PID=$!
sleep 3
if kill -0 "$APP_PID" 2>/dev/null; then
    echo "[OK] Qt app is running (pid $APP_PID). Close the window to exit."
    wait "$APP_PID"
    echo "[done] app exited normally"
else
    echo "[FAIL] app exited within 3s - check messages above"
    exit 1
fi
