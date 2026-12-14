# -*- coding: utf-8 -*-
"""VNC 抓屏 / 点击 / 点序列，用于验证界面交互是否真的响应。

用法:
    python vnc_probe.py shot out.png
    python vnc_probe.py click 300 822 [--wait 1200] [--shot out.png]
    python vnc_probe.py seq "291,772;300,900" [--wait 800] [--shot out.png]

要点（踩过的坑）:
  · 命令名是全小写 mousedown / mouseup，不是 mouseDown/mouseUp；只发 mouseDown 会报
    "unknown cmd"，退出码却照常，看起来像"点了没反应"。
  · 一次调用里可以链式给多条命令（move X Y click 1 pause 1.2 capture f.png），
    比反复建连接快且不会漏事件。
"""
import sys, subprocess

HOST_PORT = "192.168.137.209::5900"


def vnc(*args):
    cmd = [sys.executable, "-m", "vncdotool.command", "-t", "90", "-s", HOST_PORT] + list(args)
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    txt = (r.stderr or r.stdout or "").strip()
    if r.returncode != 0 or "unknown cmd" in txt or "err" in txt.lower()[:40]:
        print("[vnc]", txt[:600])
    return r.returncode


def main():
    a = sys.argv
    if len(a) < 2:
        print(__doc__)
        return
    op = a[1]
    wait = float(a[a.index("--wait") + 1]) / 1000.0 if "--wait" in a else 1.0
    shotf = a[a.index("--shot") + 1] if "--shot" in a else None

    if op == "shot":
        vnc("capture", a[2])
        print("saved", a[2])
        return

    if op == "click":
        pts = ["%s,%s" % (a[2], a[3])]
    elif op == "seq":
        pts = a[2].split(";")
    else:
        print(__doc__)
        return

    for i, p in enumerate(pts):
        x, y = p.split(",")
        args = ["move", x, y, "click", "1", "pause", "%.2f" % wait]
        if shotf and i == len(pts) - 1:
            args += ["capture", shotf]
        rc = vnc(*args)
        print("click(%s,%s) rc=%d" % (x, y, rc))
        if shotf and i == len(pts) - 1:
            print("saved", shotf)


if __name__ == "__main__":
    main()
