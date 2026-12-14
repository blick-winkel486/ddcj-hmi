#!/bin/bash
# ============================================================
# 把 bsp/ 里的板级改动部署到 RK SDK
#
# 用法：
#   bash bsp/scripts/apply.sh /home/<user>/proj/rk356x-linux
#
# 做的事：把三份文件覆盖到 SDK 对应位置（覆盖前自动备份 .bak_apply）
# 不做的事：不改 RK 公共 dtsi；不编译（编译自己跑 build.sh）
# ============================================================
set -e

SDK="${1:?用法: bash apply.sh <SDK 根目录>，例如 /home/user/proj/rk356x-linux}"
BSP="$(cd "$(dirname "$0")/.." && pwd)"

DST_DTS="$SDK/kernel/arch/arm64/boot/dts/rockchip/ztl-YM568-linux.dts"
DST_DEFCONFIG="$SDK/kernel/arch/arm64/configs/ztl_YM568_linux_defconfig"
DST_MKROOTFS="$SDK/device/rockchip/common/scripts/mk-rootfs.sh"

for f in "$SDK/kernel" "$SDK/device"; do
    [ -d "$f" ] || { echo "!! $f 不存在，$SDK 看起来不是 SDK 根目录"; exit 1; }
done

bak() {
    if [ -f "$1" ]; then
        cp -f "$1" "$1.bak_apply"
        echo "   备份 -> $(basename "$1").bak_apply"
    fi
}

echo "== 部署板级设备树 =="
bak "$DST_DTS"
cp -f "$BSP/dts/ztl-YM568-linux.dts" "$DST_DTS"
echo "   -> $DST_DTS"

echo "== 部署内核配置 =="
bak "$DST_DEFCONFIG"
cp -f "$BSP/configs/ztl_YM568_linux_defconfig" "$DST_DEFCONFIG"
echo "   -> $DST_DEFCONFIG"

echo "== 部署 mk-rootfs.sh（环境适配） =="
bak "$DST_MKROOTFS"
cp -f "$BSP/scripts/mk-rootfs.sh" "$DST_MKROOTFS"
echo "   -> $DST_MKROOTFS"

echo
echo "完成。接下来："
echo "  cd $SDK && ./build.sh kernel     # 只重编内核（约 1 分钟）"
echo "  cd $SDK && ./build.sh            # 完整打包（出 update.img）"
