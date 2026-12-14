#!/usr/bin/env python3
# 最小 OLE2 复合文档解析 + Altium SchDoc 文本抽取（纯标准库，离线可用）
import sys, struct, zlib, re

F = sys.argv[1] if len(sys.argv) > 1 else r"D:\it\实习\电卫士\原始资料\DDCJ-CPU_V102(飞线后的图).SchDoc"
data = open(F, "rb").read()
print("file size:", len(data))

# ---- OLE2 头（标准偏移）----
assert data[:8] == b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", "not OLE2"
minor = struct.unpack_from("<H", data, 24)[0]
major = struct.unpack_from("<H", data, 26)[0]
sector_shift = struct.unpack_from("<H", data, 30)[0]
sector_size = 1 << sector_shift          # 512 or 4096
mini_shift = struct.unpack_from("<H", data, 32)[0]
mini_size = 1 << mini_shift              # 64
num_dir_sec = struct.unpack_from("<I", data, 44)[0]
num_FAT = struct.unpack_from("<I", data, 48)[0]
first_dir = struct.unpack_from("<I", data, 52)[0]
mini_cutoff = struct.unpack_from("<I", data, 60)[0]
first_minifat = struct.unpack_from("<I", data, 64)[0]
num_minifat = struct.unpack_from("<I", data, 68)[0]
first_difat = struct.unpack_from("<I", data, 72)[0]
num_difat = struct.unpack_from("<I", data, 76)[0]
print(f"major={major} sector_size={sector_size} mini_size={mini_size} num_FAT={num_FAT} first_dir={first_dir} first_difat={first_difat} first_minifat={first_minifat}")

FREE, ENDOFCHAIN, FATSECT, DIFSECT = 0, 0xFFFFFFFE, 0xFFFFFFFD, 0xFFFFFFFC
MAXREG = 0xFFFFFFFA  # regular sector threshold

def sector_offset(sid):
    return (sid + 1) * sector_size

# ---- 读 FAT（标准 DIFAT 算法）----
N = sector_size // 4
header_difat = list(struct.unpack_from("<%dI" % 109, data, 80))
fat_sectors = [e for e in header_difat if FREE < e < MAXREG]
# 跟随 DIFAT 扇区链
s = first_difat
while s != ENDOFCHAIN and FREE < s < MAXREG:
    blk = struct.unpack_from("<%dI" % N, data, sector_offset(s))
    for i in range(N - 1):               # 末项是下个 DIFAT 扇区
        e = blk[i]
        if FREE < e < MAXREG and e not in fat_sectors:
            fat_sectors.append(e)
    s = blk[N - 1]
fat_sectors = sorted(set(fat_sectors))[:max(num_FAT, len(fat_sectors))]

FAT = [FREE] * (len(fat_sectors) * N)
for k, s in enumerate(fat_sectors):
    entries = struct.unpack_from("<%dI" % N, data, sector_offset(s))
    for j, e in enumerate(entries):
        FAT[k * N + j] = e

def chain(start):
    out = []
    s = start
    guard = 0
    while s != ENDOFCHAIN and s != FREE and 0 < s < len(FAT) and guard < 100000:
        out.append(s)
        nxt = FAT[s]
        if nxt >= len(FAT):
            break
        s = nxt
        guard += 1
    return out

def read_chain(start, size=0):
    out = b""
    for s in chain(start):
        out += data[sector_offset(s): sector_offset(s) + sector_size]
    if size:
        out = out[:size]
    return out

# ---- 读目录 ----
dir_stream = read_chain(first_dir)
entries = []
for i in range(0, len(dir_stream), 128):
    blk = dir_stream[i:i+128]
    if len(blk) < 128:
        break
    name = blk[:64].split(b"\x00\x00")[0].decode("utf-16-le", "ignore")
    obj_type = blk[66]
    start = struct.unpack_from("<I", blk, 116)[0]
    size = struct.unpack_from("<Q", blk, 120)[0]
    entries.append((name, obj_type, start, size))

print("\n=== 内部数据流/存储名 ===")
for nm, t, st, sz in entries:
    kind = {1:"Storage",2:"Stream",5:"Root"}.get(t, str(t))
    if nm:
        print(f"  [{kind}] {nm!r}  start={st} size={sz}")

# ---- mini FAT & mini stream（容错）----
try:
    mini_fat = []
    if first_minifat < MAXREG and first_minifat < len(FAT):
        for s in chain(first_minifat):
            mini_fat.extend(struct.unpack_from("<%dI" % (sector_size // 4), data, sector_offset(s)))
    root = entries[0] if entries else (None,5,0,0)
    mini_stream = read_chain(root[2])
except Exception as e:
    print("mini-FAT 读取跳过:", e)
    mini_fat = []
    mini_stream = b""
def mini_chain(start):
    out = []
    s = start
    guard = 0
    while s != ENDOFCHAIN and s != FREE and guard < 100000:
        out.append(s)
        s = mini_fat[s]
        guard += 1
    return out
def read_mini(start, size):
    out = b""
    for s in mini_chain(start):
        out += mini_stream[s*mini_size:(s+1)*mini_size]
    return out[:size]

def read_stream(entry):
    name, t, start, size = entry
    if size < mini_cutoff:
        return read_mini(start, size)
    return read_chain(start, size)

print("\n=== 内部数据流列表 ===")
big_streams = []
for e in entries:
    nm, t, st, sz = e
    kind = {1: "Storage", 2: "Stream", 5: "Root"}[t] if t in (1,2,5) else str(t)
    if nm:
        print(f"  [{kind}] {nm!r}  size={sz}")
        if t == 2 and sz > 1000:
            big_streams.append(e)

# ---- 抽取可读字符串 ----
def strings_from(b):
    res = []
    # ASCII
    for m in re.finditer(rb"[\x20-\x7e]{4,}", b):
        res.append(m.group().decode("ascii", "ignore"))
    # UTF-16LE
    for m in re.finditer(rb"(?:[\x20-\x7e]\x00){4,}", b):
        try:
            res.append(m.group().decode("utf-16-le"))
        except: pass
    return res

all_text = []
for e in big_streams:
    nm, t, st, sz = e
    raw = read_stream(e)
    # try zlib
    dec = None
    for off in (0, 4, 8):
        try:
            dec = zlib.decompress(raw[off:])
            break
        except Exception:
            pass
    src = dec if dec else raw
    strs = strings_from(src)
    all_text.extend(strs)
    if dec:
        print(f"\n--- 解压流 {nm!r} (raw {sz}B -> {len(dec)}B) 抽取 {len(strs)} 字符串 ---")

# 也抽取整文件原始字符串（元数据/明文区）
raw_all = strings_from(data)
print(f"\n=== 文件级明文串（前 120 条，去重）===")
seen = set()
cnt = 0
for s in raw_all:
    if s not in seen:
        seen.add(s)
        print("  ", s)
        cnt += 1
        if cnt >= 120:
            break

# 关键元件/网络识别
print("\n=== 元件位号 / 网络名 候选（解码流）===")
keys = [s for s in all_text if re.match(r"^(U\d|R\d|C\d|L\d|D\d|Q\d|J\d|P\d|Y\d|X\d|TP\d|CN\d|K\d|SW\d|T\d)\b", s)]
for s in sorted(set(keys))[:200]:
    print("  ", s)
