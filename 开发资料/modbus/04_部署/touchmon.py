#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
touchmon —— 网页版触摸监视器（电卫士调试用）

为什么有这个东西：板子上 HMI 跑的是 QT_QPA_PLATFORM=vnc，VNC 插件不加载
evdev 触摸后端，所以「界面会不会动」根本说明不了触摸屏有没有反应。
这个脚本绕开 Qt，直接盯 /dev/input/eventN，把事件用网页吐出来，
只要浏览器能开页面就能判断按下有没有反应。

用法：
    python3 touchmon.py [设备] [端口]
    python3 touchmon.py /dev/input/event3 8080
环境变量：TP_DEV / TP_PORT / TP_MAXX / TP_MAXY

浏览器打开：http://<板子IP>:8080
"""
import os
import sys
import json
import time
import struct
import subprocess
import threading
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEV = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("TP_DEV", "/dev/input/event3")
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else int(os.environ.get("TP_PORT", "8080"))
MAXX = int(os.environ.get("TP_MAXX", "600"))
MAXY = int(os.environ.get("TP_MAXY", "1024"))

FMT = "llHHi"                      # timeval(2*long) + type(u16) + code(u16) + value(i32)
SZ = struct.calcsize(FMT)          # 64 位平台 = 24 字节

CODE = {53: "X", 54: "Y", 57: "ID", 48: "MAJ", 50: "WID"}

st = {"x": 0, "y": 0, "down": False, "press": 0, "ev": 0, "t": 0.0, "ok": False,
      "irq": 0, "int": "?", "buf": -1}
errmsg = ""
logs = deque(maxlen=12)
lk = threading.Lock()


def reader():
    global errmsg
    try:
        fd = os.open(DEV, os.O_RDONLY)
    except OSError as e:
        with lk:
            errmsg = "%s 打不开：%s" % (DEV, e)
            logs.append(errmsg)
            logs.append("先确认：cat /proc/bus/input/devices | grep -a -A4 goodix")
        return
    with lk:
        st["ok"] = True
        logs.append("已打开 %s，等你按屏幕" % DEV)

    last_log = 0.0
    while True:
        try:
            buf = os.read(fd, SZ * 64)
        except OSError as e:
            with lk:
                logs.append("读失败：%s" % e)
            time.sleep(0.5)
            continue
        for i in range(len(buf) // SZ):
            _, _, tp, cd, vl = struct.unpack(FMT, buf[i * SZ:(i + 1) * SZ])
            now = time.time()
            with lk:
                st["ev"] += 1
                st["t"] = now
                if tp == 3 and cd == 53:
                    st["x"] = vl
                elif tp == 3 and cd == 54:
                    st["y"] = vl
                elif tp == 1 and cd == 330:
                    st["down"] = bool(vl)
                    if vl:
                        st["press"] += 1
                    logs.append("%s  BTN_TOUCH %s" % (time.strftime("%H:%M:%S"), "按下" if vl else "抬起"))
                    last_log = now
                # 坐标日志限流，免得刷屏（每 120ms 最多一条）
                if tp == 3 and cd == 53 and now - last_log > 0.12:
                    logs.append("%s  坐标 X=%d Y≈%d" % (time.strftime("%H:%M:%S"), st["x"], st["y"]))
                    last_log = now


PAGE = r"""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>触摸监视 · 电卫士</title>
<style>
*{box-sizing:border-box}
body{margin:0;font-family:-apple-system,"Segoe UI","Microsoft YaHei",sans-serif;background:#f5f6f8;color:#1f2328}
.wrap{max-width:780px;margin:0 auto;padding:20px 20px 32px}
h1{font-size:16px;font-weight:500;margin:0 0 14px}
.bar{border-radius:10px;padding:14px 16px;font-size:15px;font-weight:500;margin-bottom:16px;border:1px solid;line-height:1.5}
.idle{background:#f1f2f4;border-color:#dcdee3;color:#5a6068}
.live{background:#e7f6ec;border-color:#a8ddb8;color:#1a6e33}
.dead{background:#fdeceb;border-color:#f3b6b2;color:#a32d2d}
.row{display:flex;gap:20px;flex-wrap:wrap}
.padwrap{background:#fff;border:1px solid #e3e5e9;border-radius:10px;padding:12px}
.pad{position:relative;width:150px;height:256px;background:#fafbfc;border:1px dashed #ccd0d6;border-radius:6px;overflow:hidden}
.dot{position:absolute;width:18px;height:18px;margin:-9px 0 0 -9px;border-radius:50%;background:#d94b3f;opacity:0;transition:opacity .08s}
.dot.on{opacity:1}
.info{flex:1;min-width:250px;display:grid;grid-template-columns:1fr 1fr;gap:10px;align-content:start}
.card{background:#fff;border:1px solid #e3e5e9;border-radius:10px;padding:12px 14px}
.card .k{font-size:12px;color:#7a8189}
.card .v{font-size:20px;font-weight:500;margin-top:4px;font-variant-numeric:tabular-nums}
pre{background:#fff;border:1px solid #e3e5e9;border-radius:10px;padding:12px;font-size:12px;line-height:1.7;color:#4a5058;margin:16px 0 0;white-space:pre-wrap;min-height:112px;font-family:ui-monospace,Consolas,monospace}
.tip{font-size:12px;color:#7a8189;margin-top:14px;line-height:1.75}
</style>
</head>
<body>
<div class="wrap">
<h1>触摸监视器 · 内核层事件</h1>
<div class="bar idle" id="bar">连接中…</div>
<div class="row">
  <div class="padwrap"><div class="pad"><div class="dot" id="dot"></div></div></div>
  <div class="info">
    <div class="card"><div class="k">按下次数</div><div class="v" id="press">0</div></div>
    <div class="card"><div class="k">事件总数</div><div class="v" id="ev">0</div></div>
    <div class="card"><div class="k">X 原始报点</div><div class="v" id="x">-</div></div>
    <div class="card"><div class="k">Y 原始报点</div><div class="v" id="y">-</div></div>
    <div class="card"><div class="k">中断计数</div><div class="v" id="irq">0</div></div>
    <div class="card"><div class="k">INT 脚电平</div><div class="v" id="intl">-</div></div>
    <div class="card"><div class="k">芯片缓冲 0x814E</div><div class="v" id="buf">-</div></div>
    <div class="card"><div class="k">芯片报的触点数</div><div class="v" id="pts">-</div></div>
  </div>
</div>
<pre id="log">连接中…</pre>
<div class="tip" id="tip"></div>
</div>
<script>
var MAXX=__MAXX__, MAXY=__MAXY__, lastLog="";
function $(id){return document.getElementById(id);}
async function tick(){
  try{
    var r = await fetch("/s", {cache:"no-store"});
    var d = await r.json();
    $("press").textContent = d.press;
    $("ev").textContent = d.ev;
    $("x").textContent = d.ev ? d.x : "-";
    $("y").textContent = d.ev ? d.y : "-";
    $("irq").textContent = d.irq;
    $("intl").textContent = d["int"] === "lo" ? "lo 低" : (d["int"] === "hi" ? "hi 高" : "-");
    if(d.buf >= 0){
      $("buf").textContent = "0x" + ("0" + d.buf.toString(16)).slice(-2);
      $("pts").textContent = (d.buf & 0x0f) + ((d.buf & 0x80) ? "（有新数据）" : "");
    } else {
      $("buf").textContent = "读失败";
      $("pts").textContent = "-";
    }
    var bar = $("bar"), dot = $("dot");
    if(!d.ok){
      bar.className = "bar dead";
      bar.textContent = d.err || "设备没打开";
      dot.className = "dot";
    } else if(d.ev === 0){
      bar.className = "bar dead";
      if(d.irq > 0){
        bar.textContent = "中断来了 " + d.irq + " 次，但 input 事件 0 条 —— 驱动读过之后没认出触点";
      } else if(d.buf >= 0 && (d.buf & 0x0f) === 0){
        bar.textContent = "按住屏幕时盯这两格：芯片 0x814E 不变、中断计数不涨 —— 信号没到芯片（或芯片在休眠）";
      } else {
        bar.textContent = "0 事件 · 中断 " + d.irq + " · INT " + d["int"] + " —— 按住屏幕，看数字会不会变";
      }
      dot.className = "dot";
    } else if(d.age < 2){
      bar.className = "bar live";
      bar.textContent = (d.down ? "正在触摸（按住中）" : "有反应 ✓") + "　已收到 " + d.ev + " 条事件";
      var pad = document.querySelector(".pad");
      dot.style.left = (d.x/MAXX*pad.clientWidth) + "px";
      dot.style.top  = (d.y/MAXY*pad.clientHeight) + "px";
      dot.className = "dot on";
    } else {
      bar.className = "bar idle";
      bar.textContent = "有反应 · 现在空闲　累计 " + d.press + " 次按下 / " + d.ev + " 条事件";
      dot.className = "dot";
    }
    var t = d.log.join("\n");
    if(t !== lastLog){ $("log").textContent = t || "（暂无）"; lastLog = t; }
  }catch(e){
    $("bar").className = "bar dead";
    $("bar").textContent = "连不上板子…（服务停了？）";
  }
  setTimeout(tick, 120);
}
$("tip").textContent = "这里看的是内核 input 层，证明的是 INT 中断 + I2C + 驱动这条链路通没通。"
  + " 它不经过 Qt，所以 HMI 界面不会动是正常的 —— HMI 现在跑在 vnc 平台插件上，本来就不接触摸。"
  + " 原始报点量程 " + MAXX + "×" + MAXY + "（竖屏口径），实际屏 1024×600，接进 Qt 时要 swap X/Y。";
tick();
</script>
</body>
</html>"""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path.startswith("/s"):
            with lk:
                d = dict(st)
                d["log"] = list(logs)
                d["err"] = errmsg
                # 相对时间由服务端算：板子时钟和 PC 时钟不同步（实测差 1 小时），
                # 拿浏览器时间戳直接减会永远判定成"空闲"。
                d["age"] = (time.time() - st["t"]) if st["t"] else 999
            body = json.dumps(d, ensure_ascii=False).encode("utf-8")
            ctype = "application/json; charset=utf-8"
        else:
            body = PAGE.replace("__MAXX__", str(MAXX)).replace("__MAXY__", str(MAXY)).encode("utf-8")
            ctype = "text/html; charset=utf-8"
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def i2c_read(reg, n=1):
    """直接问 GT911 要寄存器。0x814E 是缓冲状态：bit7=有数据，低 4 位=触点数。

    走 i2ctransfer 而不是 /dev/i2c 的 write+read：GT911 的 16 位寄存器地址
    必须用组合消息（重复起始），分开写再读会失败。
    """
    try:
        out = subprocess.run(
            ["i2ctransfer", "-y", "-f", "1", "w2@0x5d",
             "0x%02x" % (reg >> 8), "0x%02x" % (reg & 0xFF), "r%d" % n],
            capture_output=True, text=True, timeout=2)
        vals = out.stdout.split()
        if len(vals) != n:
            return None
        return bytes(int(v, 16) for v in vals)
    except Exception:
        return None


def sys_reader():
    """每 500ms 采一次中断计数、INT 脚电平和芯片缓冲状态 —— 判断断在哪一层用。

    中断恒 0 且 INT 恒低 = 边沿永远等不到（芯片在休眠或一直拉着低）；
    中断有数但 0 事件 = 驱动没把中断转成 input 事件；
    0x814E 一直是 0x00 = 触摸面板根本没检测到触摸。
    """
    while True:
        try:
            with open("/proc/interrupts") as f:
                for line in f:
                    if "gt9xx" in line:
                        st["irq"] = int(line.split()[1])
                        break
        except (OSError, ValueError, IndexError):
            pass
        try:
            with open("/sys/kernel/debug/gpio") as f:
                for line in f:
                    if "gpio-13 " in line and "|" in line:
                        if " in  lo" in line:
                            st["int"] = "lo"
                        elif " in  hi" in line:
                            st["int"] = "hi"
                        else:
                            st["int"] = "?"
                        break
        except OSError:
            pass
        try:
            b = i2c_read(0x814e)
            st["buf"] = b[0] if b else -1
        except Exception:
            st["buf"] = -1
        time.sleep(0.5)


def main():
    threading.Thread(target=reader, daemon=True).start()
    threading.Thread(target=sys_reader, daemon=True).start()
    srv = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    print("touchmon: %s -> http://0.0.0.0:%d" % (DEV, PORT), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
