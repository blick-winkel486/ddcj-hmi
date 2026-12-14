# -*- coding: utf-8 -*-
"""下发闭环三态验证：接受 / 拒写 / 断连。

判据不看截图颜色（软件渲染抓图有延迟），只认两处硬证据：
  ① 板子 run.log 里的 [回执] 行（C++ 侧出口）
  ② run.log 里的 qml: [提示条] 行（QML 侧真的收到了）
截图只作辅助留档。

用法: python verify_write_loop.py
"""
import os, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable
FAULT = os.path.join(HERE, "..", "01_模拟从站", "_fault.txt")
BTN_RESET = (300, 858)      # 一次图页「装置复归」（未经认证，直接下发）


def sh(args):
    r = subprocess.run(args, capture_output=True, text=True, cwd=HERE)
    return (r.stdout + r.stderr).strip()


def board(cmd):
    return sh([PY, "ssh_run.py", cmd])


def set_fault(mode):
    with open(FAULT, "w", encoding="utf-8") as f:
        f.write(mode + "\n")
    time.sleep(1.5)          # 从站 watcher 300ms 轮询，留余量


def mark():
    """给 run.log 打个分隔标记，只看本次段落。"""
    board("echo '===== CASE %d =====' >> /root/qt-app/run.log" % int(time.time()))


def log_since(tag):
    return board("sed -n '/%s/,$p' /root/qt-app/run.log | grep -E '\\[回执\\]|\\[提示条\\]|\\[下发\\]|\\[FAULT\\]|拒写|链路' "
                 "| tail -8" % tag)


def click(wait_ms, shot):
    sh([PY, "vnc_probe.py", "click", str(BTN_RESET[0]), str(BTN_RESET[1]),
        "--wait", str(wait_ms), "--shot", shot])
    time.sleep(0.3)


def main():
    print("== 等链路稳定 ==")
    set_fault("none")
    time.sleep(3)
    board("tail -2 /root/qt-app/run.log")

    cases = [
        ("A 接受", "none", 700, "v_ok.png", "下发应成功、绿条",
         "%1 已下发"),
        ("B 拒写", "w_exc03", 800, "v_reject.png", "从站回异常码 0x03，红条应写'主板拒写'",
         "%1 下发失败：主板拒写：非法数据值"),
        ("C 断连", "w_close", 1200, "v_down.png", "写帧到时从站断链，红条应写'链路'",
         "%1 下发失败：链路"),
    ]

    ok_all = True
    for name, mode, wait, shot, expect_desc, expect in cases:
        tag = "CASE" + name.split()[0]
        board("echo '===== %s =====' >> /root/qt-app/run.log" % tag)
        set_fault(mode)
        click(wait, shot)
        seg = board("sed -n '/===== %s =====/,$p' /root/qt-app/run.log "
                    "| grep -E '回执|提示条'" % tag)
        hit = expect.replace("%1", "装置复归") in seg
        ok_all &= hit
        print("\n---- %s (%s) ----" % (name, expect_desc))
        print("  期望: " + expect.replace("%1", "装置复归"))
        print("  实际日志:")
        for line in (seg or "    (无回执行)").splitlines():
            print("    " + line.strip())
        print("  判定: " + ("PASS" if hit else "FAIL"))

    set_fault("none")
    print("\n===== 汇总: " + ("全部通过" if ok_all else "有失败项") + " =====")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
