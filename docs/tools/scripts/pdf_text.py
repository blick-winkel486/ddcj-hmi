#!/usr/bin/env python3
# 最小 PDF 文本抽取（纯标准库）：解压所有 stream，抓文本算子
import sys, zlib, re

F = sys.argv[1] if len(sys.argv) > 1 else r"D:\it\实习\电卫士\原始资料\SCH_DDCJ-CPU_V102(飞线后的图)_2026-10-20.pdf"
data = open(F, "rb").read()

def decode_literal(b):
    out = []
    i = 0
    while i < len(b):
        c = b[i]
        if c == 0x5c:  # backslash
            nxt = b[i+1] if i+1 < len(b) else 0
            if nxt in (0x6e,0x72,0x74,0x62,0x66):  # n r t b f
                out.append({0x6e:10,0x72:13,0x74:9,0x62:8,0x66:12}[nxt])
                i += 2
            elif nxt == 0x28 or nxt == 0x29 or nxt == 0x5c:
                out.append(nxt); i += 2
            elif 0x30 <= nxt <= 0x37:  # octal
                octv = chr(nxt); j = i+2; cnt=1
                while j < len(b) and cnt < 3 and 0x30 <= b[j] <= 0x37:
                    octv += chr(b[j]); j += 1; cnt += 1
                out.append(int(octv,8)); i = j
            else:
                out.append(nxt); i += 2
        else:
            out.append(c); i += 1
    return bytes(out)

def decode_hex(b):
    try:
        return bytes.fromhex(b.decode("ascii").replace("\n","").replace(" ","").replace("\r",""))
    except Exception:
        return b""

# 切分所有 stream / endstream
texts = []
for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", data, re.S):
    raw = m.group(1)
    dec = None
    for off in (0,):
        try:
            dec = zlib.decompress(raw)
            break
        except Exception:
            # 试着找 stream 内可能的偏移
            pass
    if dec is None:
        dec = raw
    # 抓 (..) 与 <..>
    for tm in re.finditer(rb"\((.*?)\)", dec, re.S):
        d = decode_literal(tm.group(1))
        try:
            s = d.decode("utf-8", "ignore")
        except:
            s = d.decode("latin-1", "ignore")
        texts.append(s)
    for tm in re.finditer(rb"<([0-9A-Fa-f\s]+)>", dec):
        d = decode_hex(tm.group(1))
        try:
            s = d.decode("utf-16-be", "ignore")
        except:
            s = d.decode("latin-1", "ignore")
        if s.strip():
            texts.append(s)

# 过滤：只保留以可打印 ASCII 为主的字符串（真正的原理图标注）
def ascii_ratio(b):
    if not b:
        return 0
    ok = sum(1 for c in b if 0x20 <= c <= 0x7e)
    return ok / len(b)

seen = []
for t in texts:
    tb = t.encode("latin-1", "ignore") if isinstance(t, str) else t
    if len(tb) >= 2 and ascii_ratio(tb) >= 0.85 and re.search(r"[A-Za-z0-9]", t):
        seen.append(t.strip())

print("=== 可读 ASCII 文本（去重）:", len(set(seen)))
for i, t in enumerate(sorted(set(seen))):
    print(f"  {i:3d}: {t!r}")
    if i >= 299:
        break

# 元件位号候选
desigs = sorted({t for t in seen if re.match(r"^(U|R|C|L|D|Q|J|P|Y|X|TP|CN|K|SW|T|LED|MCU|IC|CON|H|FB|BT|F|VR|M|O|E|W|B)\d", t)})
nets = sorted({t for t in seen if re.match(r"^(Net|N\d|GND|VCC|VDD|VSS|3V3|5V|12V|24V|TX|RX|RS|LCD|USART|UART|PA|PB|PC|PD|PE|PF|PG|SCL|SDA|MOSI|MISO|CLK|CS|PWM|INT|RST|EN|BOOT|SWD|TCK|TMS|TDI|TDO|VBAT|ADC|DAC|AVDD|DVDD)", t)})
print("\n=== 元件位号候选 ===")
for d in desigs:
    print("  ", d)
print("\n=== 网络/信号名候选（前 150）===")
for n in nets[:150]:
    print("  ", n)
