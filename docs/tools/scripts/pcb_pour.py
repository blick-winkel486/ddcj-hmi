# -*- coding: utf-8 -*-
"""在 4 层板的内层铺 GND 平面（L2 / L3）。

为什么要它：MIPI 差分走 L1 微带线，100Ω 的前提是 L1 正下方有**连续地平面**。
没有平面的话线宽算得再准，阻抗也没有定义。

路线 B 的坑（都踩过）：
  * `createPolygon` 收的是**源码数组** `['R', x, y, w, h, 0, 0]`，不是 `[[x,y],...]`
    —— 后者会让 Pour / Fill / Polyline / Region 全部报「参数不正确」。
  * `pourFillMethod` 是**字符串枚举** `'solid' | '90grid' | '45grid'`，传数字无效。
  * 建完必须调实例方法 `pour.rebuildCopperRegion()` 才会算填充；
    路线 B 没有 `pcb.rebuildPour`，`pcb_PrimitivePoured.create()` 是空函数（只读）。
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_exec import run

HERE = os.path.dirname(os.path.abspath(__file__))
PCB_DOC = "cf72e013a8ea75eb"

# 4 层板: 1=Top, 15=Inner1, 16=Inner2, 2=Bottom
# 注意：元组的第 2 项是覆铜对象的「名称(pourName)」(纯显示用)，不是网络！
#       两块内层平面的【网络(net)】都是 "GND"(create 的第 1 个参数)，
#       所以 GND 过孔穿过它们时直接熔合、无隔离圈。名称写成 GND_Plane_Lx
#       是想让人一眼看出「这是 GND 网络在第 x 内层上的整面铜」，别误当成独立网络。
PLANES = [(15, "GND_Plane_L2"), (16, "GND_Plane_L3")]
INSET = 20.0          # 铜到板边; 实测 12mil 内缩被铺铜边缘吃掉 2.5mil(只剩 9.5mil<10mil), 取 20mil 留余量


def board():
    with open(os.path.join(HERE, "_pcb_place.json"), encoding="utf-8") as f:
        bb = json.load(f)["board"]
    return bb


def step(name, code, timeout=90):
    r = run(code, timeout=timeout)
    ok = isinstance(r, dict) and "result" in r
    print("%-22s %s" % (name, json.dumps(r.get("result"), ensure_ascii=False)[:200] if ok else str(r)[:200]))
    return r


def main():
    bb = board()
    x0 = bb["x0"] + INSET
    w = (bb["x1"] - bb["x0"]) - 2 * INSET
    h = (bb["y1"] - bb["y0"]) - 2 * INSET
    # ⚠ createPolygon 的 'R' 参数是 [R, x左, y上, w, h]：y 取**顶边**、向下延伸 h。
    #   实测传 y0(底边 532) 会把整片铜画到板框下方(覆盖 y[-684,532])。
    y_top = bb["y1"] - INSET
    print("板框 %.0f x %.0f mil, 覆铜区 x[%.0f..%.0f] y[%.0f..%.0f]"
          % (bb["x1"] - bb["x0"], bb["y1"] - bb["y0"], x0, x0 + w, y_top - h, y_top))

    step("打开 PCB", 'await eda.dmt_EditorControl.openDocument("%s"); return {ok:true};' % PCB_DOC)

    # 清掉旧的覆铜，保证可重复构建
    step("清旧覆铜", """
var ids = await eda.pcb_PrimitivePour.getAllPrimitiveId();
if (ids.length) await eda.pcb_PrimitivePour.delete(ids);
return {left:(await eda.pcb_PrimitivePour.getAllPrimitiveId()).length};
""")

    # 建两块平面
    for layer, name in PLANES:
        code = """
var pg = eda.pcb_MathPolygon.createPolygon(['R', %s, %s, %s, %s, 0, 0]);
await eda.pcb_PrimitivePour.create("GND", %d, pg, "solid", false, "%s", 1, 8, false);
return {n:(await eda.pcb_PrimitivePour.getAllPrimitiveId()).length};
""" % (x0, y_top, w, h, layer, name)
        step("建 %s (layer %d)" % (name, layer), code)

    # 重建填充
    step("rebuildCopperRegion", """
var ids = await eda.pcb_PrimitivePour.getAllPrimitiveId();
var ok = 0, err = [];
for (var i=0;i<ids.length;i++){
  var P = await eda.pcb_PrimitivePour.get(ids[i]);
  try { await P.rebuildCopperRegion(); ok++; } catch(e){ err.push(String(e).slice(0,60)); }
}
return {ok: ok, err: err, poured:(await eda.pcb_PrimitivePoured.getAllPrimitiveId()).length};
""", timeout=120)

    step("保存", 'return {saved: await eda.pcb_Document.save()};')

    # 验证：源码里有没有 POURED 记录
    step("源码校验", """
var src = await eda.sys_FileManager.getDocumentSource("%s");
var cnt = {};
var re = /\\{"type":"([A-Z_]+)","ticket"/g, m;
while ((m = re.exec(src)) !== null) cnt[m[1]] = (cnt[m[1]]||0)+1;
return {pour: cnt.POUR||0, poured: cnt.POURED||0, len: src.length};
""" % PCB_DOC)


if __name__ == "__main__":
    main()
