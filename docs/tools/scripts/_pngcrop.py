#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""纯标准库 PNG 裁剪 + 最近邻放大（无 PIL 时的替代品）。
用法: python _pngcrop.py <in.png> <out.png> <x> <y> <w> <h> <scale>
"""
import sys, zlib, struct


def read_png(path):
    data = open(path, 'rb').read()
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    pos = 8
    idat = b''
    w = h = bd = ct = None
    while pos < len(data):
        ln = struct.unpack('>I', data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b'IHDR':
            w, h, bd, ct, comp, filt, inter = struct.unpack('>IIBBBBB', body)
            assert bd == 8 and inter == 0, (bd, inter)
        elif typ == b'IDAT':
            idat += body
        elif typ == b'IEND':
            break
    raw = zlib.decompress(idat)
    nch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    stride = w * nch
    out = bytearray(h * stride)
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        ft = raw[p]; p += 1
        line = bytearray(raw[p:p + stride]); p += stride
        if ft == 0:
            pass
        elif ft == 1:
            for i in range(nch, stride):
                line[i] = (line[i] + line[i - nch]) & 0xFF
        elif ft == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ft == 3:
            for i in range(stride):
                a = line[i - nch] if i >= nch else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif ft == 4:
            for i in range(stride):
                a = line[i - nch] if i >= nch else 0
                b = prev[i]
                c = prev[i - nch] if i >= nch else 0
                pp = a + b - c
                pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        else:
            raise ValueError('filter %d' % ft)
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return w, h, nch, out


def write_png(path, w, h, nch, buf):
    ct = {1: 0, 2: 4, 3: 2, 4: 6}[nch]
    raw = bytearray()
    stride = w * nch
    for y in range(h):
        raw.append(0)
        raw += buf[y * stride:(y + 1) * stride]

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)

    ihdr = struct.pack('>IIBBBBB', w, h, 8, ct, 0, 0, 0)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b'')
    open(path, 'wb').write(png)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    x0, y0, cw, ch, sc = map(int, sys.argv[3:8])
    w, h, nch, buf = read_png(src)
    x1, y1 = min(x0 + cw, w), min(y0 + ch, h)
    ow, oh = (x1 - x0) * sc, (y1 - y0) * sc
    out = bytearray(ow * oh * nch)
    ostride = ow * nch
    sstride = w * nch
    for yy in range(oh):
        sy = y0 + yy // sc
        for xx in range(ow):
            sx = x0 + xx // sc
            si = sy * sstride + sx * nch
            di = yy * ostride + xx * nch
            out[di:di + nch] = buf[si:si + nch]
    write_png(dst, ow, oh, nch, out)
    print('ok %dx%d -> %dx%d' % (x1 - x0, y1 - y0, ow, oh))


if __name__ == '__main__':
    main()
