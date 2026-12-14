# -*- coding: utf-8 -*-
"""把原理图与 PCB 的源文件落盘到 _backup/，作为改动的回退点。"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_exec import run

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "_backup")

DOCS = [
    ("sch_P1", "6c598a16db57ea0a"),   # Board1 / Schematic1 / P1
    ("pcb1", "cf72e013a8ea75eb"),     # Board1 / PCB1
]


def main():
    os.makedirs(OUT, exist_ok=True)
    stamp = time.strftime("%Y%m%d_%H%M%S")
    for tag, uuid in DOCS:
        # getDocumentSource() 忽略入参、只读"当前活动文档"，所以必须先切页签
        code = ('await eda.dmt_EditorControl.openDocument("%s");'
                'var s = await eda.sys_FileManager.getDocumentSource("%s"); return s;' % (uuid, uuid))
        r = run(code, timeout=60)
        src = r.get("result") if isinstance(r, dict) else None
        if not isinstance(src, str) or len(src) < 1000:
            print("%-8s 读取失败: %s" % (tag, str(r)[:200]))
            continue
        path = os.path.join(OUT, "%s_%s.txt" % (tag, stamp))
        with open(path, "w", encoding="utf-8") as f:
            f.write(src)
        print("%-8s %8d 字符 -> %s" % (tag, len(src), os.path.basename(path)))


if __name__ == "__main__":
    main()
