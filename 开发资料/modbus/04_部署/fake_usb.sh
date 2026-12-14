#!/bin/sh
# ============================================================
# 模拟 U 盘 —— 手上没有 U 盘硬件时，用来验「导出到 U 盘」这条接口
# ------------------------------------------------------------
# 干什么：
#   在 PC 上造一个 ext4 镜像文件（= 一个"U 盘"），推到板子 loop 挂到
#   /media/USB_SIM，并给 HMI 设 DDCJ_FAKE_USB_DIR 指向它。
#   导出的文件真的会写进这个镜像里；把镜像拉回 PC 就能读到 ——
#   等于完整走了一遍"插盘 → 导出 → 拔盘 → 插到电脑上读"。
#
# 为什么要模拟（2026-10-28 实测）：
#   · 板子上没有 U 盘，lsblk 只有 mmcblk0；
#   · loop 设备的 /sys/class/block/loopN/removable 是**只读属性**，写不进 1；
#   · 板子没有 gadget 模块、没有 dummy_hcd、/sys/class/udc 为空 →
#     也造不出"真 USB 设备"（dummy_hcd + g_mass_storage）。
#   所以只能走"显式的模拟开关"，而不是把检测逻辑放宽 ——
#   放宽了就再也分不出"真盘"和"一个能写的目录"，那正是 2026-10-28 那个 bug。
#
# 用法（**在 WSL 里跑**，需要 sshpass）：
#   sh fake_usb.sh up        # 建镜像 + 推板 + 挂载 + 设 DDCJ_FAKE_USB_DIR + 重启服务
#   sh fake_usb.sh down      # 卸载 + 撤环境变量 + 重启服务 + 删板上的镜像
#   sh fake_usb.sh verify    # 把镜像拉回 PC，列出盘里有什么（证明数据真在盘里）
#   sh fake_usb.sh status    # 看当前挂没挂、env 在不在
#
# ★ 交付前必须 down。留着它，界面会把文件导进 eMMC 上的一个目录，
#   虽然提示写着"模拟U盘"，但演示时没人会看那行字。
# ============================================================
set -e

HOST=192.168.137.209
USER=root
PASS=123456
IMG=/tmp/fakeusb.img            # PC(WSL) 侧镜像
IMG_SIZE_MB=64
MNT=/media/USB_SIM              # 板子上的挂载点
DROPIN=/etc/systemd/system/ddcj-hmi.service.d/zz-fakeusb.conf
UNIT=ddcj-hmi

export SSHPASS=$PASS

# 板子 SSH 不稳（频繁 Connection reset by peer），所有远程动作统一重试
rsh() {
    for i in 1 2 3 4 5; do
        timeout 90 sshpass -e ssh -n -o StrictHostKeyChecking=no "$USER@$HOST" "$1" && return 0
        echo "  [ssh 重试 $i]" >&2; sleep 3
    done
    return 1
}
rput() {
    for i in 1 2 3 4 5; do
        timeout 120 sshpass -e scp -o StrictHostKeyChecking=no "$1" "$USER@$HOST:$2" && return 0
        echo "  [scp 重试 $i]" >&2; sleep 3
    done
    return 1
}
rget() {
    for i in 1 2 3 4 5; do
        timeout 120 sshpass -e scp -o StrictHostKeyChecking=no "$USER@$HOST:$1" "$2" && return 0
        echo "  [scp 重试 $i]" >&2; sleep 3
    done
    return 1
}

make_img() {
    [ -f "$IMG" ] && return 0
    echo "== 造 $IMG_SIZE_MB MB ext4 镜像（这就是"U 盘"）=="
    dd if=/dev/zero of="$IMG" bs=1M count=$IMG_SIZE_MB status=none
    mkfs.ext4 -q -F -L FAKEUSB "$IMG"
    # 先塞一个 PC 侧写的文件：导完之后它还在，就说明这块盘没被程序当成自己家的目录
    printf 'PC 侧创建，用来证明这个"U 盘"确实是 PC 造的。\n' > /tmp/_fakeusb_mark.txt
    debugfs -w -R "write /tmp/_fakeusb_mark.txt /来自PC的说明.txt" "$IMG" >/dev/null 2>&1 || true
}

do_up() {
    make_img
    echo "== 推镜像到板子 =="
    rput "$IMG" /root/fake_usb.img
    echo "== 挂载到 $MNT =="
    rsh "mkdir -p $MNT; umount $MNT 2>/dev/null; mount -o loop /root/fake_usb.img $MNT && df -h $MNT | tail -1"
    echo "== 给 $UNIT 设 DDCJ_FAKE_USB_DIR =="
    rsh "mkdir -p $(dirname $DROPIN); printf '[Service]\nEnvironment=DDCJ_FAKE_USB_DIR=$MNT\n' > $DROPIN; systemctl daemon-reload; systemctl restart $UNIT; sleep 5; systemctl is-active $UNIT"
    echo
    echo "已就绪。界面提示会写「已导出到【模拟U盘】（测试模式）」，日志带「不是真盘」。"
    echo "验完记得： sh fake_usb.sh down"
}

do_down() {
    echo "== 卸载 + 撤 env =="
    # 顺带把空挂载点目录删掉：留着它就是一个"能写的普通目录"，
    # 正是 /media/ztl 那个 bug 的形状，别再种一个回去。
    rsh "sync; umount $MNT 2>/dev/null; rm -f $DROPIN; systemctl daemon-reload; systemctl restart $UNIT; sleep 5; systemctl is-active $UNIT; rm -f /root/fake_usb.img; rmdir $MNT 2>/dev/null; ls -d $MNT 2>/dev/null || echo '挂载点目录已删除'"
    echo "已恢复。"
}

do_verify() {
    # 先 sync：镜像还挂在板子上，内核里的脏页没落盘的话，拉回来会读到旧内容
    rsh "sync"
    echo "== 拉回镜像（模拟"拔盘插到电脑上"）=="
    rget /root/fake_usb.img /tmp/fakeusb_back.img
    echo "== 盘里的内容 =="
    # debugfs 的 ls 会把中文显示成 \xe4\xba... 转义；交给 python 解码，
    # 顺便自动挑出 csv 抽出来看内容 —— 手工认那一串转义太容易看错。
    python3 - /tmp/fakeusb_back.img <<'PY'
import sys, subprocess, codecs
img = sys.argv[1]
out = subprocess.run(["debugfs", "-R", "ls -l /", img],
                     capture_output=True, text=True).stdout
rows = []
for line in out.splitlines():
    f = line.split()
    # 格式: inode mode (links) uid gid size 日期 时间 名字
    if len(f) < 9 or f[0] == "debugfs":
        continue
    raw = " ".join(f[8:])
    name = codecs.escape_decode(raw.encode())[0].decode("utf-8", "replace")
    if name in (".", "..", "lost+found"):
        continue
    rows.append((name, int(f[5])))
for name, size in rows:
    print("  %8d 字节  %s" % (size, name))
csv = [n for n, _ in rows if n.lower().endswith(".csv")]
if not csv:
    print("  （盘里没有 csv，可能是别的类型；上面列的就是全部）")
    sys.exit(0)
name = csv[0]
dst = "/tmp/_from_usb.csv"
subprocess.run(["debugfs", "-R", "dump /%s %s" % (name, dst), img],
               capture_output=True, text=True)
import os
print("\n== 抽出 %s（%d 字节），前 3 行：==" % (dst, os.path.getsize(dst)))
with open(dst, encoding="utf-8-sig", errors="replace") as f:
    for i, line in enumerate(f):
        if i >= 3:
            break
        print("  " + line.rstrip())
PY
}

do_status() {
    echo "== 板子 =="
    rsh "mount | grep -q $MNT && echo '挂载: 是' || echo '挂载: 否'; echo -n 'env: '; systemctl show -p Environment $UNIT --value 2>/dev/null || true; ls -la $MNT 2>/dev/null | head -5"
}

case "$1" in
    up)     do_up ;;
    down)   do_down ;;
    verify) do_verify ;;
    status) do_status ;;
    *)      sed -n '2,30p' "$0"; exit 1 ;;
esac
