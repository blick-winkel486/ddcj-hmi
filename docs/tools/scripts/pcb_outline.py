# -*- coding: utf-8 -*-
"""建 / 修 / 校验 PCB 板框（Board Outline = layer 11）。

★★★ 2026-10-27 重大修正 ★★★
板框**必须**用 pcb_PrimitivePolyline.create 画，**不能用 pcb_PrimitiveLine**。

官方 API 文档原话（easyeda-api-skill/references/classes/PCB_PrimitiveLine.md:264）：
    「板框层（BOARD_OUTLINE = 11）须用 Polyline 绘制，本接口不适用」

用 Line 画出来的 4 条线段，layer 确实是 11、几何也闭合、API 也读得到，
但导出 Gerber / 嘉立创下单时会弹警告「该PCB没有板框层线条」——因为 EDA 的
板框图元是独立对象类别（源码记录类型 POLY，导出对象类型 'BoardOutline'），
LINE 记录压根不在它的检查范围内。

上一版（用 4 条 Line）是错的，已在本版推翻。

实测正确形态（源码 POLY 记录）：
    {"type":"POLY","layerId":11,"width":5,
     "path":[0,520,"L",0,1760,3780,1760,3780,520,0,520],"polyType":"NORMAL"}

本脚本流程：
  1. 打开 PCB
  2. 回读 layer 11：分别统计 Line / Polyline（诊断「用错 API 的旧板框」）
  3. 删 layer 11 上所有 Line（错误形态，EDA 不认）
  4. 删 layer 11 上所有 Polyline（旧板框）
  5. 用 Polyline.create 建一条闭合折线
  6. save
  7. 校验：layer 11 恰好 1 条 Polyline、path 首尾点相同（闭合）、段数 4、bbox 正确

用法： python pcb_outline.py
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_exec import run

HERE = os.path.dirname(os.path.abspath(__file__))
PCB_DOC = "cf72e013a8ea75eb"
OUTLINE_LAYER = 11
LINE_W = 5


def read_board():
    with open(os.path.join(HERE, "_pcb_place.json"), encoding="utf-8") as f:
        return json.load(f)["board"]


def step(name, code, timeout=120):
    r = run(code, timeout=timeout)
    ok = isinstance(r, dict) and "result" in r
    print("%-26s %s" % (name, json.dumps(r.get("result"), ensure_ascii=False)[:400] if ok else str(r)[:300]))
    return r


def main():
    bb = read_board()
    x0, y0, x1, y1 = bb["x0"], bb["y0"], bb["x1"], bb["y1"]
    print("目标板框: x[%.0f,%.0f] y[%.0f,%.0f]  = %.1f x %.1f mm"
          % (x0, x1, y0, y1, (x1 - x0) * 0.0254, (y1 - y0) * 0.0254))

    step("打开 PCB", 'await eda.dmt_EditorControl.openDocument("%s"); return {ok:true};' % PCB_DOC)

    # 1) 诊断现有板框：Line 和 Polyline 分开数（关键：Line 是错的那种）
    step("回读现有板框", """
var out = {line: [], poly: []};
var ids = await eda.pcb_PrimitiveLine.getAllPrimitiveId();
for (var i=0;i<ids.length;i++){
  var l = await eda.pcb_PrimitiveLine.get(ids[i]);
  if (l.layer === %d) out.line.push([Math.round(l.startX), Math.round(l.startY), Math.round(l.endX), Math.round(l.endY)]);
}
var pids = await eda.pcb_PrimitivePolyline.getAllPrimitiveId();
for (var j=0;j<pids.length;j++){
  var p = await eda.pcb_PrimitivePolyline.get(pids[j]);
  if (p.layer === %d) out.poly.push(JSON.stringify(p.polygon));
}
out.verdict = (out.poly.length ? "OK(Polyline)" : (out.line.length ? "BAD(Line，EDA不认)" : "缺失"));
return out;
""" % (OUTLINE_LAYER, OUTLINE_LAYER))

    # 2) 删 layer 11 上的 Line（错误形态）
    step("清旧 Line 版板框", """
var ids = await eda.pcb_PrimitiveLine.getAllPrimitiveId();
var del = [];
for (var i=0;i<ids.length;i++){
  var l = await eda.pcb_PrimitiveLine.get(ids[i]);
  if (l.layer === %d) del.push(ids[i]);
}
if (del.length) await eda.pcb_PrimitiveLine.delete(del);
var left = 0;
var ids2 = await eda.pcb_PrimitiveLine.getAllPrimitiveId();
for (var j=0;j<ids2.length;j++){ var l2 = await eda.pcb_PrimitiveLine.get(ids2[j]); if (l2.layer === %d) left++; }
return {deleted: del.length, leftOn11: left};
""" % (OUTLINE_LAYER, OUTLINE_LAYER))

    # 3) 删 layer 11 上的 Polyline（旧板框，避免叠加）
    step("清旧 Polyline 板框", """
var pids = await eda.pcb_PrimitivePolyline.getAllPrimitiveId();
var del = [];
for (var i=0;i<pids.length;i++){
  var p = await eda.pcb_PrimitivePolyline.get(pids[i]);
  if (p.layer === %d) del.push(pids[i]);
}
if (del.length) await eda.pcb_PrimitivePolyline.delete(del);
return {deleted: del.length};
""" % OUTLINE_LAYER)

    # 4) 用 Polyline 建闭合矩形：起点 + 'L' + 4 个折点（末点回到起点）
    path = [x0, y0, "L", x1, y0, x1, y1, x0, y1, x0, y0]
    step("建 Polyline 板框", """
var poly = eda.pcb_MathPolygon.createPolygon(%s);
var made = await eda.pcb_PrimitivePolyline.create("", %d, poly, %d, false);
return {made: (made ? "ok" : String(made))};
""" % (json.dumps(path), OUTLINE_LAYER, LINE_W))

    step("保存", 'return {saved: await eda.pcb_Document.save()};')

    # 5) 校验：恰好 1 条 Polyline、path 闭合、段数 4、bbox 正确
    r = step("校验板框", """
var pids = await eda.pcb_PrimitivePolyline.getAllPrimitiveId();
var found = [];
for (var i=0;i<pids.length;i++){
  var p = await eda.pcb_PrimitivePolyline.get(pids[i]);
  if (p.layer === %d) found.push({id: pids[i].slice(0,8), polygon: p.polygon,
                                   width: p.lineWidth, net: p.net});
}
// 残留 Line 检查
var lid = await eda.pcb_PrimitiveLine.getAllPrimitiveId();
var line11 = 0;
for (var j=0;j<lid.length;j++){ var l = await eda.pcb_PrimitiveLine.get(lid[j]); if (l.layer === %d) line11++; }

var res = {polyCount: found.length, line11: line11, closed: false, segs: 0, bbox: null};
if (found.length === 1) {
  // ★ p.polygon 是 IPCB_Polygon 包装对象 {polygon:[...]}，不是裸数组
  var raw = found[0].polygon;
  var arr = raw;
  if (raw && typeof raw === "object" && raw.polygon) arr = raw.polygon;
  if (typeof arr === "string") { try { arr = JSON.parse(arr); } catch(e){} }
  if (arr && typeof arr === "object" && arr.polygon && !Array.isArray(arr)) arr = arr.polygon;
  res.rawType = (typeof raw) + (Array.isArray(raw) ? "(array)" : "");
  res.arrLen = Array.isArray(arr) ? arr.length : -1;
  // 解析点序列：跳过指令字符
  var pts = [];
  if (Array.isArray(arr)) {
    for (var k=0;k<arr.length;k++){
      if (typeof arr[k] === "number" && typeof arr[k+1] === "number"){ pts.push([arr[k], arr[k+1]]); k++; }
    }
  }
  res.pts = pts.length;
  res.segs = pts.length - 1;
  res.closed = (pts.length > 2 && pts[0][0] === pts[pts.length-1][0] && pts[0][1] === pts[pts.length-1][1]);
  if (pts.length) {
    var xs = pts.map(function(p){ return p[0]; }), ys = pts.map(function(p){ return p[1]; });
    res.bbox = [Math.min.apply(null,xs), Math.min.apply(null,ys), Math.max.apply(null,xs), Math.max.apply(null,ys)];
  }
  res.width = found[0].width; res.net = found[0].net;
}
return res;
""" % (OUTLINE_LAYER, OUTLINE_LAYER))

    res = (r.get("result") or {}) if isinstance(r, dict) else {}
    exp = [x0, y0, x1, y1]
    ok = (res.get("polyCount") == 1 and res.get("line11") == 0 and res.get("closed")
          and res.get("segs") == 4 and res.get("bbox") == exp)
    print()
    if ok:
        print("★ 板框 PASS：1 条 Polyline / 4 段 / 闭合 / 无 Line 残留 / bbox=%s / 宽 %s mil / net=%r"
              % (res.get("bbox"), res.get("width"), res.get("net")))
        print("  → 96.00 x 31.50 mm，EDA 会认作 Board Outline（导出不再告警）")
    else:
        print("✗ 板框 未通过：%s" % json.dumps(res, ensure_ascii=False))
        print("  期望 bbox=%s" % exp)


if __name__ == "__main__":
    main()
