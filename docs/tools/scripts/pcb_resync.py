# -*- coding: utf-8 -*-
"""原理图改网络名之后，把 PCB 侧的网络同步过来。

背景：`sch_Document.importChanges()` 只同步"器件增删"，不会更新已存在焊盘的网络名
（实测：FPC7/FPC8 的 MIPI 网络仍是老的 LCD_*，尽管原理图已改成 LCD2_*）。
`pcb_Net` 也没有 rename 接口。所以只能清掉器件与铜、重新导入，让网表整体重建。

顺序：清铜 -> 删器件 -> importChanges -> 回读校验网络名
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_exec import run

HERE = os.path.dirname(os.path.abspath(__file__))
PCB_DOC = "cf72e013a8ea75eb"

MIPI_OLD = ["LCD_CLK_P", "LCD_CLK_N", "LCD_D0_P", "LCD_D0_N", "LCD_D1_P", "LCD_D1_N",
            "LCD_D2_P", "LCD_D2_N", "LCD_D3_P", "LCD_D3_N"]


def step(name, code, timeout=90):
    r = run(code, timeout=timeout)
    ok = isinstance(r, dict) and "result" in r
    print("%-24s %s" % (name, json.dumps(r.get("result"), ensure_ascii=False)[:160] if ok else str(r)[:160]))
    return r


def main():
    step("打开 PCB 文档",
         'await eda.dmt_EditorControl.openDocument("%s"); return {ok:true};' % PCB_DOC)

    # 1) 清铜（线条含板框、过孔、覆铜）
    step("清铜", """
var n1=(await eda.pcb_PrimitiveLine.getAllPrimitiveId()).length;
await eda.pcb_PrimitiveLine.delete(await eda.pcb_PrimitiveLine.getAllPrimitiveId());
var n2=(await eda.pcb_PrimitiveVia.getAllPrimitiveId()).length;
await eda.pcb_PrimitiveVia.delete(await eda.pcb_PrimitiveVia.getAllPrimitiveId());
var n3=(await eda.pcb_PrimitivePour.getAllPrimitiveId()).length;
if(n3) await eda.pcb_PrimitivePour.delete(await eda.pcb_PrimitivePour.getAllPrimitiveId());
return {lines:n1, vias:n2, pours:n3};
""")

    # 2) 删器件
    step("删器件", """
var ids = await eda.pcb_PrimitiveComponent.getAllPrimitiveId();
var n = ids.length;
if (n) await eda.pcb_PrimitiveComponent.delete(ids);
return {deleted:n, left:(await eda.pcb_PrimitiveComponent.getAllPrimitiveId()).length};
""")

    # 3) 重新导入
    step("importChanges", 'return {imported: await eda.sch_Document.importChanges()};', timeout=120)

    # 4) 校验
    step("回读器件与网络", """
var ids = await eda.pcb_PrimitiveComponent.getAllPrimitiveId();
var out = {n: ids.length, mipi: {}};
for (var i=0;i<ids.length;i++){
  var c = await eda.pcb_PrimitiveComponent.get(ids[i]);
  var pins = await eda.pcb_PrimitiveComponent.getAllPinsByPrimitiveId(ids[i]);
  var ns = {};
  for (var j=0;j<pins.length;j++){ if (pins[j].net) ns[pins[j].net]=1; }
  out.mipi[c.designator] = Object.keys(ns).filter(function(k){ return /D[0-3]_|CLK_/.test(k); }).sort();
}
return out;
""")


if __name__ == "__main__":
    main()
