#!/bin/bash
# ============================================================
# 用「虚拟串口」在电脑上跑界面 —— 走真 RTU 帧，不需要板子、不需要 485
# ------------------------------------------------------------
# 干的事：
#   1) 起虚拟串口从站（pty），拿到 /dev/pts/N
#   2) 让界面通过 DDCJ_MODBUS=rtu:/dev/pts/N@115200 连它
#   3) 界面上的合闸/挂牌/对时/改参数，走的就是真 RTU 帧（CRC + 3.5 字符切帧）
#
# 双击 运行界面_RTU虚拟串口.bat 即可。关掉界面窗口后从站也会一起退出。
# 日志: /tmp/rtu_slave.log（从站逐帧）、build-qt5 的 stdout（主站回执）
# ============================================================
set -u

# 项目根目录。与 run_qt.sh 保持同一写法：路径基本不变，写死比半路拼更不容易错。
BASE="/mnt/d/it/实习/电卫士"
SLAVE="$BASE/开发资料/modbus/01_模拟从站/rtu_slave_pty.py"
PORTFILE="$BASE/开发资料/modbus/01_模拟从站/_rtu_port.txt"
BUILD="$BASE/qt-app/build-qt5"

[ -f "$SLAVE" ] || { echo "[ERR] 找不到从站脚本: $SLAVE"; exit 1; }
[ -d "$BUILD" ] || { echo "[ERR] 找不到构建目录，请先双击 运行Qt界面.bat 生成一次"; exit 1; }

# WSLg 显示环境（与 run_qt.sh 同口径）
export XDG_RUNTIME_DIR="/tmp/wslrt-$(id -u)"
mkdir -p "$XDG_RUNTIME_DIR" 2>/dev/null
chmod 700 "$XDG_RUNTIME_DIR" 2>/dev/null
export DISPLAY="${DISPLAY:-:0}"

cd "$BUILD" || exit 1
echo "[build] 增量编译（改了 .qml 也能生效）..."
touch "$BASE/qt-app/qml.qrc"
make -j"$(nproc)" >/tmp/rtu_ui_build.log 2>&1 || {
    echo "[ERR] 编译失败，见 /tmp/rtu_ui_build.log"; exit 1
}

rm -f "$PORTFILE"
echo "[slave] 启动虚拟串口从站..."
# ★ 必须断掉 stdin：本脚本是用 `bash -s < run_rtu_ui.sh` 喂进来的，
#   此刻 stdin 就是这份脚本本身。从站是常驻进程，若继承 stdin 就会
#   和 bash 抢着读同一条管道，把还没执行的行当命令吃掉。
python3 "$SLAVE" < /dev/null >/tmp/rtu_slave.log 2>&1 &
SPID=$!
cleanup() { kill "$SPID" 2>/dev/null; }
trap cleanup EXIT INT TERM

for _ in $(seq 1 40); do sleep 0.1; [ -s "$PORTFILE" ] && break; done
PORT=$(cat "$PORTFILE" 2>/dev/null)
if [ -z "$PORT" ]; then
    echo "[ERR] 从站没给出虚拟串口，日志："; tail -20 /tmp/rtu_slave.log; exit 1
fi
echo "[slave] 虚拟串口 = $PORT  （从站日志 /tmp/rtu_slave.log）"

pkill -f 'ddcj[_]terminal' 2>/dev/null
sleep 1.5    # 等 WSLg 销毁旧窗口，否则会残留"幽灵窗口"

echo "[run] 主站通道 = rtu:$PORT@115200 8N1"
DDCJ_MODBUS="rtu:$PORT@115200" ./ddcj_terminal -platform xcb
echo "[done] 界面已退出"
