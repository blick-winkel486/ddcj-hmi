#!/bin/sh
# 等自动发现把 /run/ddcj-ipc.env 落盘（最多 20 秒）。
# 发现守护无论有没有相机都会写这个文件（没有相机就写空），所以正常几秒内就返回；
# 拿不到也照常启动，不能因为相机没上电就卡住 HMI。
i=0
while [ $i -lt 200 ]; do
    [ -f /run/ddcj-ipc.env ] && exit 0
    i=$((i + 1))
    sleep 0.1
done
exit 0
