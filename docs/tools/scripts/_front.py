# -*- coding: utf-8 -*-
"""临把挡住 EDA 的窗口最小化 / 恢复（Electron 被遮挡时不重绘，抓图会拿到旧帧）

用法：
  python _front.py            # 最小化与 EDA 窗口相交的可见窗口，记录到 _minimized.json
  python _front.py --restore  # 按记录恢复
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import sys
import time

user32 = ctypes.windll.user32
try:
    ctypes.windll.shcore.SetProcessDpiAwareness(1)
except Exception:
    user32.SetProcessDPIAware()

SW_MINIMIZE = 6
SW_RESTORE = 9
HERE = os.path.dirname(os.path.abspath(__file__))
REC = os.path.join(HERE, "_minimized.json")

SKIP_CLASSES = {
    "Progman", "WorkerW", "Shell_TrayWnd", "Shell_SecondaryTrayWnd",
    "Windows.UI.Core.CoreWindow", "ApplicationFrameWindow",
}


def windows():
    out = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        if not user32.IsWindowVisible(hwnd) or user32.IsIconic(hwnd):
            return True
        n = user32.GetWindowTextLengthW(hwnd)
        if n == 0:
            return True
        buf = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(hwnd, buf, n + 1)
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, cls, 256)
        if cls.value in SKIP_CLASSES:
            return True
        r = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(r))
        w, h = r.right - r.left, r.bottom - r.top
        if w < 150 or h < 150:
            return True
        out.append({"hwnd": hwnd, "title": buf.value[:70], "cls": cls.value,
                    "rect": [r.left, r.top, w, h]})
        return True

    user32.EnumWindows(cb, 0)
    return out


def overlap(a, b):
    ax, ay, aw, ah = a
    bx, by, bw, bh = b
    x = max(0, min(ax + aw, bx + bw) - max(ax, bx))
    y = max(0, min(ay + ah, by + bh) - max(ay, by))
    return x * y


def main():
    args = sys.argv[1:]
    if "--restore" in args:
        if not os.path.exists(REC):
            print("no record")
            return
        data = json.load(open(REC, encoding="utf-8"))
        for h in data:
            try:
                user32.ShowWindow(h, SW_RESTORE)
            except Exception:
                pass
        os.remove(REC)
        print("restored", len(data))
        return

    wins = windows()
    eda = [w for w in wins if "ddcj_linux" in w["title"] or "嘉立创" in w["title"]]
    if not eda:
        print("EDA window not found")
        return
    er = eda[0]["rect"]
    others = [w for w in wins if w["hwnd"] != eda[0]["hwnd"]]
    others.sort(key=lambda w: -overlap(w["rect"], er))

    done = []
    for w in others:
        ov = overlap(w["rect"], er)
        if ov < 200 * 200:
            continue
        user32.ShowWindow(w["hwnd"], SW_MINIMIZE)
        done.append(w["hwnd"])
        print("minimized:", w["title"], w["rect"], "overlap", ov)
        if len(done) >= 6:
            break
        time.sleep(0.2)

    json.dump(done, open(REC, "w", encoding="utf-8"))
    user32.ShowWindow(eda[0]["hwnd"], SW_RESTORE)
    time.sleep(1.2)
    print("eda raised:", eda[0]["title"])


if __name__ == "__main__":
    main()
