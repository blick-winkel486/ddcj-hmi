#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
VNC 截图 + 点按，并修正 Qt VNC 插件的 R/B 通道对调

为什么需要它
------------
Qt 的 vnc 平台插件（`QT_QPA_PLATFORM=vnc`）发出的 framebuffer 是 BGR 顺序，
而 vncdotool 按 RGB 解析 —— 抓下来的图**红蓝互换**，肉眼看不出来"错"，
只表现为"配色不对"，于是很容易得出错误结论：
  · 代码里 #0b3d91 深蓝的顶栏，截出来是棕色 (121,78,31)；
  · 本该是红 #d93636 的故障圆图标，截出来是蓝紫 (54,54,217)。

我这个项目就因为这张图误判过：以为 QML 的 color 绑定没生效，
把 levelColor() 改了三版、还硬编码过 #ff0000，全都"没变化"。
实际是截图错了，代码一直是对的。
判据：**截图上取样一个已知颜色的区域，交换 R/B 后与源码里的颜色对上**。

本脚本做的事：抓图 → 交换 R/B → 存盘 → 打印几个取样点（自证已修正）。
点按序列复用 vncdotool 语法：`capture` 换成 `shot` 即可，其余参数原样。

用法
----
  python3 vnc_shot.py 127.0.0.1::5900 out.png
  python3 vnc_shot.py 127.0.0.1::5900 out.png --click 530,30 --click 430,380 --pause 2
  python3 vnc_shot.py 127.0.0.1::5900 out.png --probe 300,28      # 只打印该点交换前后

依赖：vncdotool（命令行）、PIL。两者本机 WSL 都有；板上没有也不需要（在 PC 侧跑）。
"""

import argparse
import os
import subprocess
import sys
import tempfile

try:
    from PIL import Image
except ImportError:
    sys.exit("需要 PIL：sudo apt-get install python3-pil")


def capture(server, actions, timeout):
    """用 vncdotool 抓一张原始（未校正）图到临时文件，返回路径。"""
    fd, raw = tempfile.mkstemp(suffix=".png", prefix="vncraw_")
    os.close(fd)
    cmd = [sys.executable, "-m", "vncdotool.command", "-t", str(timeout), "-s", server]
    for a in actions:
        cmd += a
    cmd += ["capture", raw]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(raw):
        sys.stderr.write(r.stderr or r.stdout)
        sys.exit("vncdotool 抓图失败（VNC 端口不通？服务没起？）")
    return raw


def fix_bgr(raw, out):
    """交换 R/B。Qt vnc 插件给的是 BGR。"""
    im = Image.open(raw).convert("RGB")
    b, g, r = im.split()
    Image.merge("RGB", (r, g, b)).save(out)
    return im.size


def probe(out, points):
    im = Image.open(out).convert("RGB")
    print("== 取样（已校正）==")
    for p in points:
        try:
            x, y = (int(v) for v in p.split(","))
        except ValueError:
            print("  跳过非法坐标:", p)
            continue
        rgb = im.getpixel((x, y))
        print("  (%3d,%3d) = rgb%-18s #%02x%02x%02x" % (x, y, str(rgb), rgb[0], rgb[1], rgb[2]))


def main():
    ap = argparse.ArgumentParser(description="VNC 截图并修正 R/B 通道对调")
    ap.add_argument("server", help="host::port，如 127.0.0.1::5900")
    ap.add_argument("out", help="输出 PNG")
    ap.add_argument("--click", action="append", default=[], metavar="X,Y",
                    help="先点一下（可多次，按命令行顺序）")
    ap.add_argument("--pause", type=float, default=1.2, help="每次点击后停顿秒数")
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--probe", action="append", default=[], metavar="X,Y",
                    help="打印该点校正后的颜色（自证）")
    ap.add_argument("--type", action="append", default=[], metavar="TEXT",
                    help="点击后输入文本（可多次；调用方负责先用 --click 聚焦到输入框）")
    ap.add_argument("--key", action="append", default=[], metavar="KEY",
                    help="点击后按键，如 enter / tab / esc（可多次）")
    args = ap.parse_args()

    # ★ 必须**严格按命令行顺序**执行 click / type / key：
    #   "--click 输入框 --type 张三 --click 保存" 这种是正常用法，
    #   如果把所有 click 先跑完再统一打字，文字就打到了"保存之后"的空处
    #   （2026-10-30 实测踩到：录入弹窗里名字没输进去，按钮一直是灰的）。
    order = []
    argv = sys.argv[1:]
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ("--click", "--type", "--key") and i + 1 < len(argv):
            order.append((a[2:], argv[i + 1]))
            i += 2
        else:
            i += 1

    acts = []
    for kind, val in order:
        if kind == "click":
            try:
                x, y = (int(v) for v in val.split(","))
            except ValueError:
                sys.exit("--click 要写成 X,Y：%s" % val)
            acts += [["move", str(x), str(y)], ["click", "1"], ["pause", str(args.pause)]]
        elif kind == "type":
            acts += [["type", val], ["pause", "0.4"]]
        else:
            acts += [["key", val], ["pause", "0.4"]]

    raw = capture(args.server, acts, args.timeout)
    try:
        size = fix_bgr(raw, args.out)
    finally:
        os.unlink(raw)
    print("已存 %s  %dx%d（R/B 已校正）" % (args.out, size[0], size[1]))
    if args.probe:
        probe(args.out, args.probe)
    return 0


if __name__ == "__main__":
    sys.exit(main())
