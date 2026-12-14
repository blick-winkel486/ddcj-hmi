#!/bin/bash
# ============================================================================
# ddcj-usbgadget.sh —— 把 Type-C（USB3_OTG0 / dwc3）做成 USB 网卡（RNDIS）
#
# 为什么需要它：
#   真板（自研底板）**没有 RJ45**，唯一网口是 U7 那对 MDI 直连主板交换机。
#   单板调试时插不上网线 → ssh / scp / VNC 全都没有。
#   串口（ttyFIQ0 / UART2_M0）只能顶文本：能登 shell、看 dmesg，但没有 scp、
#   走不了 VNC —— 而这就是一套 VNC 上屏的应用。
#   所以用烧录兼调试的那根 Type-C 线兼职网线：
#
#        PC ──Type-C── 真板 OTG0（CC 5.1k ⇒ UFP）
#        PC 侧：RNDIS 网卡，IP 192.168.42.2/24（Windows 10/11 免驱）
#        板侧：usb0，IP 192.168.42.1/24
#        ssh root@192.168.42.1 / VNC 192.168.42.1:5900
#
#   与烧录不冲突：烧录时 SoC 在 MASKROM/rockusb，根本不跑 Linux；
#   正常开机后由本脚本接管同一个 UDC。
#
# 依赖（已进 defconfig）：CONFIG_USB_CONFIGFS + CONFIG_USB_CONFIGFS_RNDIS
# ============================================================================
set -u

GADGET=/sys/kernel/config/usb_gadget/ddcj
BOARD_IP=192.168.42.1

log() { echo "[usbgadget] $*"; }

# configfs 没挂就先挂上（systemd 通常已挂，这里兜底）
if ! mountpoint -q /sys/kernel/config 2>/dev/null; then
    mount -t configfs none /sys/kernel/config 2>/dev/null || true
fi

if [ ! -d /sys/kernel/config/usb_gadget ]; then
    log "内核没有 configfs gadget 支持，跳过（检查 CONFIG_USB_CONFIGFS）"
    exit 0
fi

# RNDIS 功能没编进内核时直接退出，别把开机拖红
if [ ! -e /sys/kernel/config/usb_gadget/. ]; then
    exit 0
fi

UDC="$(ls /sys/class/udc 2>/dev/null | head -1)"
if [ -z "$UDC" ]; then
    log "没有可用 UDC（Type-C 未接主机 / dwc3 未 probe），等下次开机再试"
    exit 0
fi

if [ -d "$GADGET" ]; then
    log "gadget 已存在，直接确保网口起来"
else
    log "创建 RNDIS gadget（UDC=$UDC）"
    mkdir -p "$GADGET" || { log "创建 $GADGET 失败"; exit 0; }

    echo 0x2207 > "$GADGET/idVendor"          # Rockchip VID
    echo 0x0011 > "$GADGET/idProduct"
    echo 0x0100 > "$GADGET/bcdDevice"

    mkdir -p "$GADGET/strings/0x409"
    printf 'DDCJ'                 > "$GADGET/strings/0x409/manufacturer"
    printf 'DDCJ Debug NIC'       > "$GADGET/strings/0x409/product"
    printf '%s' "$(cat /etc/machine-id 2>/dev/null | head -c 16 || echo 0123456789abcdef)" \
                                  > "$GADGET/strings/0x409/serialnumber"

    mkdir -p "$GADGET/configs/c.1/strings/0x409"
    printf 'rndis'                > "$GADGET/configs/c.1/strings/0x409/configuration"
    echo 250                      > "$GADGET/configs/c.1/MaxPower"

    mkdir -p "$GADGET/functions/rndis.usb0"
    # Windows 认这个；不写也能用，写了省得每次提示"未知设备"
    printf 'RNDIS'                > "$GADGET/functions/rndis.usb0/os_desc/interface.rndis/compatible_id" 2>/dev/null || true
    printf '5162001'              > "$GADGET/functions/rndis.usb0/os_desc/interface.rndis/sub_compatible_id" 2>/dev/null || true

    ln -sfn "$GADGET/functions/rndis.usb0" "$GADGET/configs/c.1/" 2>/dev/null || true

    echo "$UDC" > "$GADGET/UDC" || { log "绑定 UDC 失败"; exit 0; }
fi

# 等 usb0 出现（最长 5 秒）
for _ in 1 2 3 4 5 6 7 8 9 10; do
    [ -e /sys/class/net/usb0 ] && break
    sleep 0.5
done

if [ -e /sys/class/net/usb0 ]; then
    ip addr add "$BOARD_IP/24" dev usb0 2>/dev/null || true
    ip link set usb0 up 2>/dev/null || true
    log "usb0 就绪：板侧 $BOARD_IP/24 → PC 侧请配 192.168.42.2/24"
else
    log "usb0 未出现（可能线没插），gadget 已就绪，插线即生效"
fi

exit 0
