# -*- coding: utf-8 -*-
"""原理图自检：位号唯一 / pin 存在 / 无悬空器件 / XML 合法"""
import sys, os, glob, collections, xml.etree.ElementTree as ET

D = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                  "..", "03_Linux显控模块", "源文件"))
files = sys.argv[1:] or sorted(glob.glob(os.path.join(D, "DDCJ-LINUX_V100_*.sch")))
bad_all = 0
for p in files:
    try:
        r = ET.parse(p).getroot()
    except Exception as e:
        print("[XML 错误]", os.path.basename(p), e); bad_all += 1; continue
    plist = [e.get("name") for e in r.iter("part")]
    pm = {e.get("name"): e.get("deviceset") for e in r.iter("part")}
    sm = {d.get("name"): [c.get("pin") for c in d.iter("connect")] for d in r.iter("deviceset")}
    dup = [k for k, v in collections.Counter(plist).items() if v > 1]
    miss = []
    used = set()
    for net in r.iter("net"):
        for pr in net.iter("pinref"):
            part, pin = pr.get("part"), pr.get("pin")
            used.add(part)
            if part not in pm:
                miss.append(("缺器件", net.get("name"), part, pin))
            elif pin not in sm.get(pm[part], []):
                miss.append(("缺引脚", net.get("name"), part, pin))
    orphan = sorted(set(pm) - used)
    st = "OK" if not (dup or miss or orphan) else "问题"
    print("%-32s %s  器件%3d 网络%3d 重复%s 缺脚%d 悬空%d"
          % (os.path.basename(p), st, len(pm),
             len({n.get("name") for n in r.iter("net")}), dup or "-", len(miss), len(orphan)))
    for m in miss[:6]:
        print("      ", m)
    if orphan:
        print("       悬空:", orphan[:8])
    bad_all += len(dup) + len(miss) + len(orphan)
print("---- 总问题数:", bad_all)
