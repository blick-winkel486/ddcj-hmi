#!/bin/bash
# qt-app 交叉编译一键脚本（WSL 内运行）
# 用法: bash 交叉编译.sh                  → 只编译
#       bash 交叉编译.sh deploy <host>    → 编译 + 部署到板子并重启服务
#       （<host> 也可省略，改用环境变量 DDCJ_BOARD_HOST）
# ★ 2026-12-09 / 审计 G-112：目标板主机与 SSH 凭据不再写死在仓库里。
#   主机: 第二个参数 <host> 或环境变量 DDCJ_BOARD_HOST（无则报错提示）；
#   凭据: 环境变量 DDCJ_SSH_PASS（经 sshpass -e 读取，不进命令行/进程表）或 ssh key 免密，
#         密码/key 一律不落仓库。
set -e
SRC="/mnt/d/it/实习/电卫士/qt-app"
SR=~/rk3568/sysroot
L=$SR/usr/lib/aarch64-linux-gnu

export PKG_CONFIG_SYSROOT_DIR=$SR
export PKG_CONFIG_LIBDIR=$L/pkgconfig:$SR/usr/share/pkgconfig

rm -rf ~/rk3568/build && mkdir -p ~/rk3568/build && cd ~/rk3568/build
# ★ 2026-12-09 / 审计 G-111：显式启用 GStreamer/RKNN，不依赖 WSL 上不可靠的
#   QMAKE_HOST.arch 探测（交叉 host=x86、target=aarch64，探测永不触发）。
~/rk3568/host/bin/qmake "$SRC/qt-app.pro" -spec linux-aarch64-sdk-g++ \
    "CONFIG+=ddcj_gst" "CONFIG+=ddcj_rknn"

# ★ 2026-12-09 / 审计 G-111：fail-fast —— 交叉产物缺视频/AI 开关就是"编过了但没功能"
#   的静默事故（19MB 产物照常产出、服务照常起、视频页只显示未链接）。
#   qmake 后检查生成的 Makefile 是否含两个宏定义，缺一即报错退出。
if ! grep -q "DDCJ_HAVE_GST" Makefile; then
    echo "错误: 交叉构建缺少 DDCJ_HAVE_GST（GStreamer 未启用）——检查 sysroot 是否装齐 gstreamer dev 与 pkg-config。" >&2
    echo "      拒绝静默产出「没视频」的产物。" >&2
    exit 1
fi
if ! grep -q "DDCJ_HAVE_RKNN" Makefile; then
    echo "错误: 交叉构建缺少 DDCJ_HAVE_RKNN（RKNN 未启用）——检查 librknnrt / rknn_api.h。" >&2
    exit 1
fi
# ★ G-204（2026-12-10）：ccache。原来每次 rm -rf build 全量重建（这是"换确定性"的
#   有意选择），迭代部署周期在分钟级。ccache 只按"预处理后源码 + 编译参数"命中缓存，
#   与"全量重建"不冲突（qml.qrc 每次 touch 仍会重编资源，属预期）。
#   实现方式：qmake 之后给生成的 Makefile 里的 CC/CXX 前置 ccache —— 不去猜交叉
#   spec 里编译器叫什么（aarch64-linux-gnu-g++ / buildroot 名都可能）。
#   没有 ccache 就跳过，绝不因为缺工具让构建失败。
if command -v ccache >/dev/null 2>&1; then
    export CCACHE_DIR="${CCACHE_DIR:-$HOME/.ccache-dd}"
    ccache --max-size=2G >/dev/null 2>&1 || true
    # 只给还没加过前缀的行加（重复执行不会叠成 "ccache ccache g++"）
    sed -i -E 's/^(CXX|CC)([ \t]*=[ \t]*)([^c ].*)$/\1\2ccache \3/' Makefile
    echo "[构建] 已启用 ccache（$CCACHE_DIR，上限 2G）"
else
    echo "[构建] 未安装 ccache，按原样全量编译" >&2
fi
make -j$(nproc)

echo "=== 编译完成 ==="
ls -lh ddcj_terminal
file ddcj_terminal | head -1

# ★ 2026-12-09 / 审计 G-113：部署产物先 strip（19MB ELF → 数 MB），省 eMMC；
#   未 strip 的原件另存 ddcj_terminal.unstripped，上板出栈/SIGSEGV 时还能 addr2line。
STRIP_BIN=$(command -v aarch64-linux-gnu-strip || command -v aarch64-none-linux-gnu-strip || true)
# ★ 2026-12-10：上面两个裸命令常不在 PATH（本机工具链在 prebuilts/…/bin 下）。
#   从 Makefile 实际使用的 CXX 反推工具链目录：<gccroot>/bin/<triple>-g++ →
#   <gccroot>/<triple>/bin/strip（RK SDK 的布局）。找不到就仍回退主机 strip。
if [ -z "$STRIP_BIN" ]; then
    CXXBIN=$(grep -m1 '^CXX[[:space:]]*=' Makefile | sed -E 's/^CXX[[:space:]]*=[[:space:]]*//' | awk '{print $1}')
    if [ -n "$CXXBIN" ] && [ -x "$CXXBIN" ]; then
        TRIPLE=$(basename "$CXXBIN" | sed 's/-g++$//')
        CAND="$(dirname "$CXXBIN")/../$TRIPLE/bin/strip"
        [ -x "$CAND" ] && STRIP_BIN="$CAND"
    fi
fi
cp -f ddcj_terminal ddcj_terminal.unstripped
if [ -n "$STRIP_BIN" ]; then
    "$STRIP_BIN" --strip-unneeded ddcj_terminal
else
    echo "提示: 未找到 aarch64-linux-gnu-strip，退回主机 strip（binutils 一般能处理 aarch64 ELF）" >&2
    if ! strip --strip-unneeded ddcj_terminal; then
        echo "警告: strip 失败，恢复未 strip 产物继续（省空间失败，但产物可用）" >&2
        cp -f ddcj_terminal.unstripped ddcj_terminal
    fi
fi
ls -lh ddcj_terminal
# R2-B-01：strip 前的 file 输出不能作为最终产物证据，这里重新报告最终 ELF。
echo "=== 最终 ELF（strip 后） ==="
echo "strip 工具: ${STRIP_BIN:-strip（主机回退）}"
file ddcj_terminal ddcj_terminal.unstripped
stat -c '最终字节数: %n %s' ddcj_terminal ddcj_terminal.unstripped

if [ "$1" = "deploy" ]; then
    # ★ 2026-12-09 / 审计 G-114：单测作为部署前置 —— 交叉产物与 host 单测是两条构建路径，
    #   但部署动作必须建立在"逻辑没坏"的前提上：不通过就中止，不把坏产物传到板上。
    #   单测工程与主工程互不依赖（见 tests/tests.pro），缺二进制时提示先构建而不是替他构建。
    TEST_BIN="$SRC/tests/build/ddcj_pure_tests"
    if [ ! -x "$TEST_BIN" ]; then
        echo "错误: 未找到单测可执行文件 $TEST_BIN —— 先在 qt-app/tests/build 里 qmake .. && make。" >&2
        exit 1
    fi
    echo "=== 部署前置：跑纯逻辑单测 ==="
    if ! QT_QPA_PLATFORM=offscreen "$TEST_BIN" >/tmp/ddcj_pure_tests_deploy.log 2>&1; then
        echo "错误: 单测未通过，中止部署（日志末尾）：" >&2
        tail -n 20 /tmp/ddcj_pure_tests_deploy.log >&2 || true
        exit 1
    fi
    grep -E '^Totals:' /tmp/ddcj_pure_tests_deploy.log || true

    # ★ 2026-12-09 / 审计 G-112：主机与凭据参数化，不再写死 IP/明文密码。
    TARGET_HOST="${2:-${DDCJ_BOARD_HOST:-}}"
    if [ -z "$TARGET_HOST" ]; then
        echo "错误: 未指定目标板主机。用法: bash 交叉编译.sh deploy <host>，或设置环境变量 DDCJ_BOARD_HOST" >&2
        exit 1
    fi
    if [ -n "${DDCJ_SSH_PASS:-}" ]; then
        export SSHPASS="$DDCJ_SSH_PASS"
        SSH_PASS="sshpass -e"        # -e 从 SSHPASS 读取，不出现在命令行/进程表
    else
        SSH_PASS=""                  # 未设密码 → 走 ssh key / 已配置免密
    fi
    SSH_OPTS="-o StrictHostKeyChecking=no"
    # ★ 不能直接 scp 覆盖正在运行的可执行文件 —— 会报 "dest open: Failure"（本质 ETXTBSY）。
    #   正确姿势：传临时名 → 停服务 → mv 原子替换 → 启动，停机窗口 <1s。
    #
    # ★ 2026-12-09 / 审计 G-113：传前本地算 md5，传后远端 md5sum 比对；
    #   不一致立即中止（不 stop/mv/重启，板上旧可执行文件继续可用，传坏的 .new 删掉）。
    LOCAL_MD5=$(md5sum ddcj_terminal | cut -d' ' -f1)
    echo "本地 md5: $LOCAL_MD5"
    $SSH_PASS scp $SSH_OPTS ddcj_terminal \
        "root@$TARGET_HOST:/root/qt-app/ddcj_terminal.new"
    REMOTE_MD5=$($SSH_PASS ssh $SSH_OPTS "root@$TARGET_HOST" \
        "md5sum /root/qt-app/ddcj_terminal.new | cut -d' ' -f1")
    if [ "$LOCAL_MD5" != "$REMOTE_MD5" ]; then
        echo "错误: 传输校验不一致（本地 $LOCAL_MD5 / 板上 ${REMOTE_MD5:-空}）——中止部署，现有可执行文件未替换。" >&2
        $SSH_PASS ssh $SSH_OPTS "root@$TARGET_HOST" "rm -f /root/qt-app/ddcj_terminal.new" || true
        exit 1
    fi
    echo "传后校验通过（md5 一致），开始替换并重启 ddcj-hmi"
    $SSH_PASS ssh $SSH_OPTS "root@$TARGET_HOST" \
        "systemctl stop ddcj-hmi && \
         mv -f /root/qt-app/ddcj_terminal.new /root/qt-app/ddcj_terminal && \
         chmod +x /root/qt-app/ddcj_terminal && \
         systemctl start ddcj-hmi && sleep 1 && systemctl is-active ddcj-hmi"
    # ★ 2026-12-15：出厂渲染后端已从 VNC debug 切到 eglfs（见
    #   bsp/rootfs-payload/.../zzz-eglfs.conf）——界面直接出在 7 寸物理屏上，
    #   板上**没有** VNC 服务端了，别再让人去连 5900。
    #   临时要远程看界面（排障/截图）时，在板上挂一个反覆盖 drop-in 再重启：
    #     printf '[Service]\nEnvironment=QT_QPA_PLATFORM=vnc:size=600x1024\nEnvironment=QT_QUICK_BACKEND=software\n' \
    #       > /etc/systemd/system/ddcj-hmi.service.d/zzz-vnc-debug.conf
    #     systemctl daemon-reload && systemctl restart ddcj-hmi
    #   看完删掉该文件再重启，恢复 eglfs（否则下次重启仍停在 VNC、物理屏黑）。
    echo "=== 已部署到 $TARGET_HOST 并重启 ddcj-hmi（界面在物理屏；远程查看见上方注释） ==="

    # ★ 2026-12-09 / 审计 G-114：部署后最小冒烟 —— is-active 只证明进程在，不证明能跑。
    #   做法：临时挂 runtime drop-in 打开 DDCJ_AI_SELFTEST（不动板上常驻配置），重启后
    #   等 10s，要求日志里出现「[AI自检]」行且服务仍 active，随后无条件撤 drop-in 并重启
    #   回常驻配置。找不到自检入口（如板上二进制未带该钩子）时退化为检查启动成功关键行
    #   「[启动] ================ 新进程」。冒烟失败时二进制已替换（不回滚），脚本以
    #   非零退出提示人工介入 —— 这正是把宏组合/链接类回归暴露在部署当刻的目的。
    echo "=== 部署冒烟：AI 自检（DDCJ_AI_SELFTEST=1，约 10s）==="
    $SSH_PASS ssh $SSH_OPTS "root@$TARGET_HOST" 'bash -s' <<'DDCJ_SMOKE'
set -u
DROPIN=/etc/systemd/system/ddcj-hmi.service.d
LOG=/root/qt-app/run.log
cleanup() {
    rm -f "$DROPIN/zz-smoke.conf"
    systemctl daemon-reload || true
    systemctl restart ddcj-hmi || true
}
trap cleanup EXIT
mkdir -p "$DROPIN"
printf '[Service]\nEnvironment=DDCJ_AI_SELFTEST=1\n' > "$DROPIN/zz-smoke.conf"
systemctl daemon-reload
systemctl restart ddcj-hmi
sleep 10
active=$(systemctl is-active ddcj-hmi 2>/dev/null || true)
if [ "$active" != "active" ]; then
    echo "冒烟失败: ddcj-hmi 状态=$active（自检模式下进程没起来或已崩）" >&2
    journalctl -u ddcj-hmi -n 40 --no-pager >&2 || true
    exit 1
fi
if command -v journalctl >/dev/null 2>&1; then
    lines=$(journalctl -u ddcj-hmi --no-pager -n 200 -o cat 2>/dev/null || true)
else
    lines=""
fi
[ -n "$lines" ] || lines=$(tail -n 300 "$LOG" 2>/dev/null || true)
if printf '%s\n' "$lines" | grep -q '\[AI自检\]'; then
    printf '%s\n' "$lines" | grep '\[AI自检\]' | tail -n 1
    echo "冒烟通过: 自检行已出现"
    exit 0
fi
if printf '%s\n' "$lines" | grep -q '\[启动\].*新进程'; then
    echo "冒烟失败: 只有启动关键行，未捕获 [AI自检]（自检未运行，不能判通过）" >&2
    printf '%s\n' "$lines" | tail -n 20 >&2
    exit 1
fi
echo "冒烟失败: 日志里既无 [AI自检] 也无启动关键行" >&2
printf '%s\n' "$lines" | tail -n 20 >&2
exit 1
DDCJ_SMOKE
fi