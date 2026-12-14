# -*- coding: utf-8 -*-
"""抓 EDA 窗口截图（纯 ctypes + GDI，不依赖 PIL / Add-Type）

用法： python _shot.py [输出路径] [窗口标题关键字]
原理： EnumWindows 找标题匹配的窗口 → GetWindowRect → BitBlt 到内存 DC
      → GetDIBits 取 BGRA → 手写 PNG（zlib）保存
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time
import zlib

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32

SRCCOPY = 0x00CC0020
DIB_RGB_COLORS = 0

# SetProcessDPIAware，避免高分屏下拿到缩放后的尺寸
try:
    ctypes.windll.shcore.SetProcessDpiAwareness(1)
except Exception:
    user32.SetProcessDPIAware()


def find_window(keyword):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        n = user32.GetWindowTextLengthW(hwnd)
        if n == 0:
            return True
        buf = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(hwnd, buf, n + 1)
        title = buf.value
        if keyword.lower() in title.lower():
            found.append((hwnd, title))
        return True

    user32.EnumWindows(cb, 0)
    return found


SW_RESTORE = 9
SW_SHOW = 5
SW_MINIMIZE = 6


def ensure_visible(hwnd):
    """最小化状态下 GetWindowRect 会给 (-32000,-32000) 和极小尺寸，必须先恢复；
    另外单纯 SetForegroundWindow 常被系统拒绝，用 最小化→还原 逼它到前台。"""
    if user32.IsIconic(hwnd):
        user32.ShowWindow(hwnd, SW_RESTORE)
        time.sleep(0.9)
    else:
        # 先最小化再还原：这是把窗口顶到最前最可靠的方式
        user32.ShowWindow(hwnd, SW_MINIMIZE)
        time.sleep(0.4)
        user32.ShowWindow(hwnd, SW_RESTORE)
        time.sleep(0.7)

    if user32.GetForegroundWindow() != hwnd:
        # AttachThreadInput 提升前台权限
        fg = user32.GetForegroundWindow()
        t_fg = user32.GetWindowThreadProcessId(fg, None)
        t_me = ctypes.windll.kernel32.GetCurrentThreadId()
        user32.AttachThreadInput(t_me, t_fg, True)
        user32.SetForegroundWindow(hwnd)
        user32.BringWindowToTop(hwnd)
        user32.AttachThreadInput(t_me, t_fg, False)
        time.sleep(0.6)

    r = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    return r.left, r.top, r.right - r.left, r.bottom - r.top


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
        ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
        ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
        ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD),
    ]


def grab(hwnd, w, h):
    hdc_screen = user32.GetDC(0)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_screen)
    hbmp = gdi32.CreateCompatibleBitmap(hdc_screen, w, h)
    gdi32.SelectObject(hdc_mem, hbmp)

    # 优先 PrintWindow：能抓被遮挡/最小化的窗口内容
    # PW_RENDERFULLCONTENT = 2，Electron/Chromium 必须带这个标志，否则拿到白图
    pw = user32.PrintWindow(hwnd, hdc_mem, 2)
    ok = pw == 1
    if not ok:
        ok = gdi32.BitBlt(hdc_mem, 0, 0, w, h, hdc_screen, 0, 0, SRCCOPY) != 0

    bi = BITMAPINFOHEADER()
    bi.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.biWidth = w
    bi.biHeight = -h          # 负数 = 自上而下
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0

    buf_len = w * h * 4
    buf = ctypes.create_string_buffer(buf_len)
    lines = gdi32.GetDIBits(hdc_mem, hbmp, 0, h, buf, ctypes.byref(bi), DIB_RGB_COLORS)

    gdi32.DeleteObject(hbmp)
    gdi32.DeleteDC(hdc_mem)
    user32.ReleaseDC(0, hdc_screen)
    if not ok or lines == 0:
        raise RuntimeError("PrintWindow/BitBlt/GetDIBits failed")

    raw = buf.raw
    # 判断是否白/黑图：统计非零字节比例
    sample = raw[:min(len(raw), 400000)]
    nz = sum(1 for b in sample[::16] if b)
    ratio = nz / max(1, len(sample[::16]))
    return raw, ratio


def write_png(path, raw, w, h):
    """raw 是 BGRA 自上而下"""
    rows = bytearray()
    stride = w * 4
    for y in range(h):
        rows.append(0)  # filter type 0
        line = raw[y * stride:(y + 1) * stride]
        # BGRA -> RGB
        rgb = bytearray(w * 3)
        rgb[0::3] = line[2::4]
        rgb[1::3] = line[1::4]
        rgb[2::3] = line[0::4]
        rows += rgb

    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xffffffff)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)  # 8bit, truecolor
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + \
          chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b"")
    open(path, "wb").write(png)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "_shot.png"
    kw = sys.argv[2] if len(sys.argv) > 2 else "嘉立创EDA"
    wins = find_window(kw)
    if not wins:
        print("no window matched:", kw)
        sys.exit(1)
    hwnd, title = wins[0]
    print("window:", title)
    left, top, w, h = ensure_visible(hwnd)
    if w < 200 or h < 200:
        print("window still not usable:", (left, top, w, h))
        sys.exit(2)
    print("rect:", (left, top, w, h))
    raw, ratio = grab(hwnd, w, h)
    write_png(out, raw, w, h)
    print("saved", out, w, "x", h, "nonZeroRatio=%.3f" % ratio)
