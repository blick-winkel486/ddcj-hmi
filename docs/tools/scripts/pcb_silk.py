# -*- coding: utf-8 -*-
"""给转接板加丝印（顶层丝印层 = layer 3）。

设计口径（用户）：简洁、好判断、能识别就行。

★ 第一原则：**丝印不能被焊上去的元器件盖住**
------------------------------------------------
上一版把功能名贴在座子上/下方 20~80 mil 处，看着"紧挨着很好认"，其实是错的 ——
元器件本体不会只占焊盘那一圈：

    下排座 焊盘并集 y 610.4~775.8（最后一排是两个大固定焊盘）
    上排座 焊盘并集 y 1504.2~1669.6

塑壳一定比最外那排焊盘还要往外探出几十 mil，所以"刚好挨着焊盘"的丝印，
焊接完就被座子压住，等于白印。

本版规则：**本体外框 = 焊盘并集向外扩 40 mil**，丝印到本体外框还要**再留 ≥25 mil**，
并且一律往板中央的走线通道退 —— 那里物理上不可能有任何东西压住。

竖向可用空间（实测，mil）：
    板边             520 / 1760
    GND 主干 + 地过孔  553~578（下排） / 1702~1718（上排）
    下排座本体（估）    570~816
    上排座本体（估）   1464~1710
    → 唯一"离座子够远 + 没有过孔"的安全带，只剩 y ≈ 850~1420 这条走线通道

各排落位（都在安全带内）：
    下排   pin1「1」y=870      功能名 y=960
    上排   功能名 y=1360       pin1「1」y=1400
    板名与排侧说明放在正中央 y=1160 / 1215（该区间全板无过孔）

⚠ 桥接缺陷：`pcb_PrimitiveString.create` 建出来的文本**必须保存并关闭重开文档才会渲染**，
   建完立刻截图是看不到的（对象和源码记录都在，只是不画）。所以本脚本分 build / verify 两步。
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_exec import run

HERE = os.path.dirname(os.path.abspath(__file__))
PCB_DOC = "cf72e013a8ea75eb"
SILK = 3                      # Top Silkscreen Layer
FONT = "Microsoft YaHei"      # 实测中文可正常显示

# 各座焊盘并集（实测）：
#   下排 FPC3 x[  64.6,  375.5]  FPC2 x[ 395.8, 1376.1]  FPC7 x[1398.9, 2379.2]
#        FPC9 x[2398.6, 2709.4]  FPC6 x[2731.8, 3712.2]
#   上排 FPC4 x[  64.6,  375.5]  FPC5 x[ 395.8, 1376.1]  FPC8 x[1398.9, 2379.2]
#        FPC1 x[2889.3, 3554.7]
# pin1 端来自实测 pad1 坐标，不是猜的：下排 rot=180 → pin1 在**右端**；上排 rot=0 → **左端**。

# (内容, x, y, 字号, 线宽)
TEXTS = [
    # ---- 下排：全部接主板 ----
    ("主板", 220, 960, 40, 8),
    ("主板", 886, 960, 40, 8),
    ("主板", 1889, 960, 40, 8),
    ("背光", 2554, 960, 40, 8),
    ("主板", 3222, 960, 40, 8),
    # ---- 上排：接外设 ----
    ("触屏", 220, 1360, 40, 8),
    ("屏1", 886, 1360, 40, 8),
    ("屏2", 1889, 1360, 40, 8),
    ("摄像", 3222, 1360, 40, 8),
    # ---- pin1「1」：下排右端（union.x2 + 18）----
    ("1", 393.5, 870, 34, 7),
    ("1", 1394.1, 870, 34, 7),
    ("1", 2397.2, 870, 34, 7),
    ("1", 2727.4, 870, 34, 7),
    ("1", 3730.2, 870, 34, 7),
    # ---- pin1「1」：上排左端（union.x1 - 18）----
    ("1", 46.6, 1400, 34, 7),
    ("1", 377.8, 1400, 34, 7),
    ("1", 1380.9, 1400, 34, 7),
    ("1", 2871.3, 1400, 34, 7),
    # ---- 板名 + 排侧说明（板正中，无器件、无过孔）----
    ("电卫士 FPC转接 V1.0", 1890, 1160, 32, 6),
    ("下排=主板  上排=外设", 1890, 1215, 28, 6),
]


def step(name, code, timeout=180):
    print("· %s" % name, end="", flush=True)
    r = run(code, timeout=timeout)
    ok = isinstance(r, dict) and "result" in r
    print(" %s" % (json.dumps(r.get("result"), ensure_ascii=False)[:200] if ok else str(r)[:200]))
    return r


def build():
    step("打开 PCB", 'await eda.dmt_EditorControl.openDocument("%s"); return {ok:true};' % PCB_DOC)
    step("清旧丝印文本", """
var ids = await eda.pcb_PrimitiveString.getAllPrimitiveId();
if (ids.length) await eda.pcb_PrimitiveString.delete(ids);
return {left:(await eda.pcb_PrimitiveString.getAllPrimitiveId()).length};
""")
    # 分批建，避免单次 RPC 太久
    batch, n = [], 0
    for (text, x, y, fs, lw) in TEXTS:
        batch.append(
            'await eda.pcb_PrimitiveString.create(%d, %s, %s, %s, %s, %s, %s, 5, 0, false, 0, false, false);'
            % (SILK, x, y, json.dumps(text, ensure_ascii=False), json.dumps(FONT), fs, lw))
        if len(batch) == 5:
            n += 1
            step("建丝印 第%d批" % n, "\n".join(batch) + "\nreturn {n:(await eda.pcb_PrimitiveString.getAllPrimitiveId()).length};")
            batch = []
    if batch:
        n += 1
        step("建丝印 第%d批" % n, "\n".join(batch) + "\nreturn {n:(await eda.pcb_PrimitiveString.getAllPrimitiveId()).length};")

    step("保存", 'await eda.pcb_Document.save(); return {saved:true};')
    step("关闭重开（触发渲染）", """
await eda.dmt_EditorControl.closeDocument("%s");
return {closed:true};
""" % PCB_DOC)
    step("重新打开", """
var r = await eda.dmt_EditorControl.openDocument("%s");
return {opened: String(r)};
""" % PCB_DOC, timeout=60)
    step("回读", 'return {n:(await eda.pcb_PrimitiveString.getAllPrimitiveId()).length};')


if __name__ == "__main__":
    build()
