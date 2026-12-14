#!/bin/bash
# 板上重编 HMI（无 paramiko 环境下的替代路径，只需 sshpass + scp）
#
# 为什么有这个脚本：04_部署/deploy_qt_app.py 用 paramiko，而 WSL 里没装。
# 完整流程是两步（源码推上去之后跑这个）：
#   1) 本地：cd qt-app && tar czf /tmp/src.tgz src qt-app.pro qml.qrc
#            sshpass -e scp /tmp/src.tgz root@192.168.137.209:/root/src.tgz < /dev/null
#            ★ 必须从 **WSL 内** 打包：Git Bash 的 /tmp 与 WSL 的 /tmp 不是同一个目录，
#              在 Git Bash 里 tar 出来再让 WSL scp 会 "No such file or directory"。
#   2) 板上：tar xzf /root/src.tgz -C /root/qt-app && bash bd_build_hmi.sh
#            （板上解压前可先 mv src src.old 留一份）
#
# 用法：sshpass -e ssh root@192.168.137.209 "bash -s" < bd_build_hmi.sh
# 注意：ssh 一次连接即可；连太密会被 sshd 限流（kex_exchange_identification: Connection reset）

cd /root/qt-app || { echo NO_DIR; exit 1; }
echo "=== qmake ==="
qmake qt-app.pro > /tmp/qmake.log 2>&1 || { echo QMAKE_FAIL; tail -20 /tmp/qmake.log; exit 1; }
echo "=== make -j3 ==="
date "+%T 开始"
make -j3 > /tmp/make.log 2>&1
rc=$?
date "+%T 结束 rc=$rc"
grep -Ei "error:|Error 1" /tmp/make.log | head -20
tail -3 /tmp/make.log
ls -la ddcj_terminal
