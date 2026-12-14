# -*- coding: utf-8 -*-
"""审计落盘四态验证：正常应答 / 防连点 / 拒写 / 断连。

用「装置复归」当探针，因为它是唯一**不需要人脸认证**的下发按钮——
① 无认证 → 脚本能直达槽位；② 线圈 7 无回读位 → 走 Ack 分支；③ 不改变一次设备状态，反复点也安全。

判据不靠截图（软件渲染有时序），只认板上 run.log 的 `[审计]` 行。
"""
import subprocess
import sys
import time

FAULT = r"D:\it\实习\电卫士\开发资料\modbus\01_模拟从站\_fault.txt"
VNC = [sys.executable, "-m", "vncdotool.command", "-t", "90",
       "-s", "192.168.137.209::5900"]
BTN = (440, 840)          # 装置复归按钮中心


def fault(mode, wait=0.7):
    with open(FAULT, "w") as f:
        f.write(mode + "\n")
    time.sleep(wait)                       # 从站 300ms 轮询一次 _fault.txt


def click(pause=0.3, shot=None):
    seq = ["move", str(BTN[0]), str(BTN[1]), "click", "1", "pause", str(pause)]
    if shot:
        seq += ["capture", shot]
    subprocess.run(VNC + seq, capture_output=True)


def double_click(gap=0.5, after=3.0):
    """同一个 VNC 会话里连点两次。
    两个坑（都踩过）：
      ① 必须共用一次连接——分成两次 subprocess 调用的话，vncdotool 的启动开销
         就能把间隔拖到 1.5s 超时之后，防连点还没机会生效；
      ② 间隔必须 > 双击判定阈值（约 0.4s）。0.12s 时第二次按下会被 Qt 当成
         MouseButtonDblClick，Button 不响应 onClicked，看着像"防连点没生效"，
         其实是第二次点击根本没到槽位。"""
    seq = ["move", str(BTN[0]), str(BTN[1])]
    for _ in range(2):
        seq += ["click", "1", "pause", str(gap)]
    seq += ["pause", str(after)]
    subprocess.run(VNC + seq, capture_output=True)


def main():
    print("== ① 正常应答（期望 ack）==")
    fault("none")
    click(2.0)
    time.sleep(0.3)

    print("== ② 防连点（w_timeout 下连点两次，期望 fail + blocked）==")
    fault("w_timeout")
    double_click(0.5, 3.0)
    time.sleep(0.3)

    print("== ③ 拒写（w_exc03，期望 reject）==")
    fault("w_exc03")
    click(2.2)
    time.sleep(0.3)

    print("== ④ 断连（w_close，期望 fail）==")
    fault("w_close")
    click(2.2)
    time.sleep(0.5)

    fault("none")
    print("\n完成，故障模式已复位为 none")


if __name__ == "__main__":
    main()
