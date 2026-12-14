# -*- coding: utf-8 -*-
"""抓窗口指定区域并放大。必须先 PrintWindow 全窗（Electron 窗口靠 GetWindowDC 只能拿黑图），
再从内存 DC StretchBlt 放大目标区域。
用法： python _zoom.py out.png x y w h scale [窗口标题关键字]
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
HALFTONE = 4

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
        if keyword.lower() in buf.value.lower():
            found.append((hwnd, buf.value))
        return True

    user32.EnumWindows(cb, 0)
    return found


class BMIH(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
                ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]


def read_bits(hdc, hbmp, W, H):
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = W
    bi.biHeight = -H
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0
    buf = ctypes.create_string_buffer(W * H * 4)
    n = gdi32.GetDIBits(hdc, hbmp, 0, H, buf, ctypes.byref(bi), 0)
    return buf.raw, n


def write_png(path, raw, w, h):
    rows = bytearray()
    stride = w * 4
    for y in range(h):
        rows.append(0)
        line = raw[y * stride:(y + 1) * stride]
        rgb = bytearray(w * 3)
        rgb[0::3] = line[2::4]
        rgb[1::3] = line[1::4]
        rgb[2::3] = line[0::4]
        rows += rgb

    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xffffffff)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + \
          chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b"")
    open(path, "wb").write(png)


def main():
    out = sys.argv[1]
    x, y, w, h, scale = (int(v) for v in sys.argv[2:7])
    kw = sys.argv[7] if len(sys.argv) > 7 else "嘉立创EDA"
    wins = find_window(kw)
    if not wins:
        print("no window matched:", kw)
        return 1
    hwnd, title = wins[0]
    print("window:", title)

    r = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    FW, FH = r.right - r.left, r.bottom - r.top

    hdc_screen = user32.GetDC(0)
    full_dc = gdi32.CreateCompatibleDC(hdc_screen)
    full_bmp = gdi32.CreateCompatibleBitmap(hdc_screen, FW, FH)
    gdi32.SelectObject(full_dc, full_bmp)
    pw = user32.PrintWindow(hwnd, full_dc, 2)
    print("printwindow:", pw)
    if pw != 1:
        gdi32.BitBlt(full_dc, 0, 0, FW, FH, hdc_screen, r.left, r.top, SRCCOPY)
    time.sleep(0.2)

    ZW, ZH = w * scale, h * scale
    zoom_dc = gdi32.CreateCompatibleDC(full_dc)
    zoom_bmp = gdi32.CreateCompatibleBitmap(full_dc, ZW, ZH)
    gdi32.SelectObject(zoom_dc, zoom_bmp)
    gdi32.SetStretchBltMode(zoom_dc, HALFTONE)
    ok = gdi32.StretchBlt(zoom_dc, 0, 0, ZW, ZH, full_dc, x, y, w, h, SRCCOPY)
    print("stretchblt:", ok)

    raw, n = read_bits(zoom_dc, zoom_bmp, ZW, ZH)
    print("getdibits:", n)
    write_png(out, raw, ZW, ZH)
    print("saved", out, ZW, "x", ZH)

    gdi32.DeleteObject(zoom_bmp)
    gdi32.DeleteDC(zoom_dc)
    gdi32.DeleteObject(full_bmp)
    gdi32.DeleteDC(full_dc)
    user32.ReleaseDC(0, hdc_screen)
    return 0


if __name__ == "__main__":
    sys.exit(main())
