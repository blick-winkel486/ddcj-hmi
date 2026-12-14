# -*- coding: utf-8 -*-
"""裁剪 + 最近邻放大 PNG（不依赖 PIL）。
只支持 _shot.py 自己生成的格式：8bit truecolor(RGB)、每行 filter=0。
用法： python _crop.py in.png out.png x y w h [scale]
"""
import struct
import sys
import zlib


def read_png(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    w = h = None
    idat = bytearray()
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        if tag == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", body[:10])
            assert bd == 8 and ct == 2, "only 8bit RGB"
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
        pos += 12 + ln
    raw = zlib.decompress(bytes(idat))
    stride = w * 3
    rows = []
    p = 0
    for _ in range(h):
        f = raw[p]
        assert f == 0, "unsupported filter %d" % f
        rows.append(raw[p + 1:p + 1 + stride])
        p += 1 + stride
    return w, h, rows


def write_png(path, rows, w, h):
    out = bytearray()
    for r in rows:
        out.append(0)
        out += r

    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xffffffff)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + \
          chunk(b"IDAT", zlib.compress(bytes(out), 6)) + chunk(b"IEND", b"")
    open(path, "wb").write(png)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    x, y, w, h = (int(v) for v in sys.argv[3:7])
    s = int(sys.argv[7]) if len(sys.argv) > 7 else 1
    W, H, rows = read_png(src)
    x = max(0, min(x, W - 1))
    y = max(0, min(y, H - 1))
    w = min(w, W - x)
    h = min(h, H - y)
    out = []
    for row in rows[y:y + h]:
        seg = row[x * 3:(x + w) * 3]
        if s == 1:
            out.append(bytes(seg))
        else:
            line = bytearray()
            for i in range(w):
                px = seg[i * 3:i * 3 + 3]
                line += px * s
            for _ in range(s):
                out.append(bytes(line))
    write_png(dst, out, w * s, h * s)
    print("saved", dst, w * s, "x", h * s)


if __name__ == "__main__":
    main()
