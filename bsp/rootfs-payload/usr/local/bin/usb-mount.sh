#!/bin/sh
# U 盘分区自动挂载（udev 调用，不依赖 DBus/udisks）
#   DEV = /dev/sda1 之类；挂到 /media/root/<分区名>
#   应用侧 media_store 只扫 /media、/run/media 下“已是挂载点”的分区，
#   所以这里挂到 /media/root/ 下即可被识别。
DEV="$1"
[ -b "$DEV" ] || exit 0
NAME=$(basename "$DEV")
MNT="/media/root/$NAME"
mkdir -p "$MNT" 2>/dev/null || exit 0
# 已挂载就跳过
grep -qs " $MNT " /proc/mounts && exit 0
# vfat/ntfs/ext 都用 mount 自动探测；utf8 只对 vfat 有意义，失败再退一步
mount -o rw,nosuid,nodev,utf8 "$DEV" "$MNT" 2>/dev/null \
  || mount -o rw,nosuid,nodev "$DEV" "$MNT" 2>/dev/null \
  || rmdir "$MNT" 2>/dev/null
exit 0