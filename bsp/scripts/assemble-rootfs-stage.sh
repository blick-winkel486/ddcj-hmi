#!/usr/bin/env bash
# ============================================================
# assemble-rootfs-stage.sh
#   白名单组装 rootfs staging —— 只从 bsp/rootfs-payload/ 取料
#
#   为什么这么写：
#     以前是从板子上 rsync 整个 /root，结果把 src.old 源码树、
#     moc_*.cpp 中间件、run.log、aiprobe 调试工具、录像/人脸库
#     一起塞进了出厂镜像（847 个文件，其中真正需要的只有 11 个单件
#     + 一套 Qt 库）。
#     现在改成白名单：源料集中放在 bsp/rootfs-payload/，脚本只认这份，
#     缺任何一个就报错退出，不做静默跳过；组装完再审计一遍，
#     出现日志/中间件/运行数据就直接失败。
#
#   用法：
#     bash bsp/scripts/assemble-rootfs-stage.sh [输出目录]
#     默认输出 /tmp/rootfs-stage
#
#   上游（谁产生 payload）：
#     - ddcj_terminal : bash qt-app/交叉编译.sh 后拷 aarch64 产物进来
#     - *.rknn        : AI 模型，随项目走
#     - service/nmconnection/localtime/timezone/layout json : 手工维护
#     - usr/lib/...   : Debian 官方 arm64 deb 包解出来的 Qt 运行时
# ============================================================
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PAYLOAD="$(cd "$HERE/../rootfs-payload" && pwd)"
OUT="${1:-/tmp/rootfs-stage}"

# ---------- 白名单：单件（逐个校验存在）----------
SINGLES=(
  "etc/localtime"
  "etc/timezone"
  "etc/rc.local"
  "etc/systemd/system/ddcj-hmi.service"
  "etc/systemd/system/ddcj-hmi.service.d/zzz-ai.conf"
  # ★ 2026-12-15：出厂渲染后端从 VNC debug 切回 eglfs（真板 12-04 已验证）
  "etc/systemd/system/ddcj-hmi.service.d/zzz-eglfs.conf"
  # ★ 2026-12-14：柜内 IPC 自动发现（热插拔即插即显）
  "etc/systemd/system/ddcj-ipc-discover.service"
  "etc/systemd/system/ddcj-hmi.service.d/zzz-ipc-auto.conf"
  "usr/local/bin/ddcj-ipc-discover.py"
  "usr/local/bin/wait-ipc-env.sh"
  "etc/systemd/system/usb-mount-all.service"
  "etc/systemd/system/usb-mount@.service"
  "etc/systemd/system/usb-umount@.service"
  "etc/udev/rules.d/99-usb-automount.rules"
  "etc/NetworkManager/system-connections/eth1.nmconnection"
  # ★ 2026-12-14：真板 eth0 固定 192.168.1.10/24（相机段无 DHCP）
  "etc/NetworkManager/system-connections/eth0-cameras.nmconnection"
  "root/qt-app/ddcj_terminal"
  "root/qt-app/data/event_layout.json"
  "root/qt-app/data/op_layout.json"
  "usr/local/sbin/ddcj-usbgadget.sh"
  "usr/local/bin/usb-mount.sh"
  "etc/systemd/system/ddcj-usbgadget.service"
  "root/models/yunet.rknn"
  "root/models/sface.rknn"
  "root/models/helmet.rknn"
  # ★ 2026-12-11：GC2053 原 IQ 把 colorAsGrey=1、ccm_calib.enable=0（输出灰）；
  #   修正版关闭灰度、开启 CCM 后才出彩色，必须随镜像覆盖到 /etc/iqfiles。
  "etc/iqfiles/gc2053_default_JX8006.json"
)

# ---------- 白名单：目录（整目录递归）----------
DIRS=(
  "usr/lib/aarch64-linux-gnu"
)

# ---------- 目标侧要建的空运行目录（数据一个字节都不进来）----------
RUNTIME_DIRS=(
  "root/qt-app/data/record"
  "root/qt-app/data/face"
  "root/qt-app/data/audit"
  "root/qt-app/data/preview"
  "root/qt-app/data/export"
)

# ---------- 审计黑名单：出现这些说明有人又往 payload 里塞了东西 ----------
BAD_PATTERNS=(
  -name "*.log" -o -name "*.log.*" -o
  -name "*.o" -o -name "moc_*" -o -name "qrc_*.cpp" -o
  -name "*.bak" -o -name "*.orig" -o -name "*.tmp" -o
  -name "src.old" -o -name "aiprobe*" -o -name "*.cpp" -o -name "*.pro" -o -name "*.qrc"
)

die() { printf '\n❌ %s\n' "$*" >&2; exit 1; }
ok()  { printf '  ✅ %s\n' "$*"; }

echo "============================================================"
echo " 白名单组装 rootfs staging"
echo "   payload : $PAYLOAD"
echo "   out     : $OUT"
echo "============================================================"

# ---------- 1 校验源料 ----------
echo
echo "[1/6] 校验白名单源料"
[ -d "$PAYLOAD" ] || die "payload 目录不存在：$PAYLOAD"

missing=0
for f in "${SINGLES[@]}"; do
  if [ -f "$PAYLOAD/$f" ]; then
    ok "$f"
  else
    printf '  ✗ 缺少 %s\n' "$f"
    missing=1
  fi
done
for d in "${DIRS[@]}"; do
  if [ -d "$PAYLOAD/$d" ]; then
    ok "$d/  ($(find "$PAYLOAD/$d" -type f | wc -l) 个文件)"
  else
    printf '  ✗ 缺少目录 %s\n' "$d"
    missing=1
  fi
done
[ "$missing" -eq 0 ] || die "白名单源料不全，拒绝组装（这里不做静默跳过）"

# ---------- 2 重建输出目录 ----------
echo
echo "[2/6] 清空并重建输出目录"
rm -rf "$OUT"
mkdir -p "$OUT"
ok "$OUT"

# ---------- 3 拷单件 ----------
echo
echo "[3/6] 拷白名单单件（${#SINGLES[@]} 个）"
for f in "${SINGLES[@]}"; do
  mkdir -p "$OUT/$(dirname "$f")"
  cp -a "$PAYLOAD/$f" "$OUT/$f"
done
ok "全部拷入"

# ---------- 4 拷目录 ----------
echo
echo "[4/6] 拷白名单目录"
for d in "${DIRS[@]}"; do
  mkdir -p "$OUT/$d"
  cp -a "$PAYLOAD/$d/." "$OUT/$d/"
done
ok "${DIRS[*]}"

# ---------- 5 空运行目录 + 符号链接 ----------
echo
echo "[5/6] 建空运行目录与 systemd 链接"
for d in "${RUNTIME_DIRS[@]}"; do
  mkdir -p "$OUT/$d"
done
ok "运行目录 5 个（空）"

WANTS="$OUT/etc/systemd/system/multi-user.target.wants"
mkdir -p "$WANTS"
ln -sfn "/etc/systemd/system/ddcj-hmi.service" "$WANTS/ddcj-hmi.service"
ln -sfn "/etc/systemd/system/usb-mount-all.service" "$WANTS/usb-mount-all.service"
# ★ 2026-12-14：IPC 自动发现守护开机自启（Before=ddcj-hmi，先发现再起应用）
ln -sfn "/etc/systemd/system/ddcj-ipc-discover.service" "$WANTS/ddcj-ipc-discover.service"
# ★ 2026-12-09 不启用 ddcj-usbgadget.service（RNDIS 网卡）：
#   它同样往 fcc00000.dwc3 绑 gadget，与 adbd 抢同一个 UDC ——
#   Type-C 固定是 UFP（烧录 + ADB），RNDIS 一起上会让 ADB 枚举掉线。
#   服务文件与脚本仍留在 payload 里（要用时手动 systemctl start），只是不进 wants。
ok "multi-user.target.wants: ddcj-hmi.service + usb-mount-all.service（不启用 usbgadget，避免抢 UDC 让 ADB 掉线）"

# ---------- 6 审计 ----------
echo
echo "[6/6] 审计：检查是否有不该进镜像的东西"
BAD="$(find "$OUT" \( "${BAD_PATTERNS[@]}" \) -print 2>/dev/null || true)"
if [ -n "$BAD" ]; then
  printf '  发现以下文件不该出现在 staging 里：\n'
  printf '%s\n' "$BAD" | sed 's/^/    /'
  die "审计未通过。请从 bsp/rootfs-payload/ 里删掉它们，或确认确实是必需的再加进白名单"
fi
ok "无日志 / 无 .o / 无 moc_ / 无备份 / 无源码 / 无调试工具"

# 运行数据必须是 0 字节（只允许空目录）
DATA_FILES="$(find "$OUT/root/qt-app/data" -type f ! -name "event_layout.json" ! -name "op_layout.json" | wc -l)"
[ "$DATA_FILES" -eq 0 ] || die "data/ 下多出 $DATA_FILES 个运行数据文件（只允许两个 layout json）"
ok "运行数据 0 个文件"

# ---------- 汇总 ----------
echo
echo "============================================================"
echo " 完成"
echo "   文件数 : $(find "$OUT" -type f | wc -l)"
echo "   大小   : $(du -sh "$OUT" | cut -f1)"
echo "   顶层   : $(ls -1 "$OUT" | tr '\n' ' ')"
echo
echo " 下一步："
echo "   python3 bsp/scripts/make-custom-rootfs.py <rootfs.img> $OUT"
echo "   e2fsck -f -y <rootfs.img>"
echo "============================================================"
