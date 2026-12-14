// audit_netlabels.js —— 纯几何断言，替代「截图看网络名有没有压引脚」
//
// 用法：python D:/AI-agent/AI_skill/tools/easyeda-cli/invoke.py run <本文件>
// 返回：{ok, bbox, perSide:{n,minGap,worst}, overlap:[], viol:[], noLabel:[]}
//   ok=true 表示：① 每根带名桩都判出了边；② 文字与桩有正余量；③ 相邻文字不重叠
//
// 判据（画布 10mil/单位，+X 右、+Y 上）：
//   热点在符号 bbox 边上；桩从热点向外延伸 30 单位；文字必须整体在桩外端之外。
//   字宽按 0.75×fontSize 保守估算（实际更窄），余量因此偏乐观——只要它非负就安全。

var DES = 'U1';           // 目标器件位号
var STUB = 30;            // 桩长
var FS = 6.75;            // 默认字号（attribute.fontSize 缺省时）
var CW = 0.75;            // 保守字宽系数（英文/数字）

var cs = await eda.sch_PrimitiveComponent.getAll();
var u1 = null;
for (var i = 0; i < cs.length; i++) { if ((cs[i].designator || '') === DES) { u1 = cs[i]; break; } }
if (!u1) return { ok: false, err: DES + ' not found' };

var pins = await eda.sch_PrimitiveComponent.getAllPinsByPrimitiveId(u1.primitiveId);
var mn = 1e9, mx = -1e9, my = 1e9, mxy = -1e9;
pins.forEach(function (p) {
  if (p.x < mn) mn = p.x; if (p.x > mx) mx = p.x;
  if (p.y < my) my = p.y; if (p.y > mxy) mxy = p.y;
});

var ws = await eda.sch_PrimitiveWire.getAll();
var at = await eda.sch_PrimitiveAttribute.getAll();
var byPid = {};
at.forEach(function (a) { if (a.key === 'Name') byPid[a.parentPrimitiveId] = a; });

var perSide = { L: { n: 0, minGap: 1e9, worst: '' }, R: { n: 0, minGap: 1e9, worst: '' },
                B: { n: 0, minGap: 1e9, worst: '' }, T: { n: 0, minGap: 1e9, worst: '' } };
var boxes = [];   // 用于重叠检测
var viol = [], noLabel = [], noSide = [];

for (var i = 0; i < ws.length; i++) {
  var w = ws[i];
  if (!w.net) continue;
  var pts = [];
  for (var q = 0; q < w.line.length; q += 2) pts.push([w.line[q], w.line[q + 1]]);

  // 找落在符号 bbox 边上的点 = 电气热点（不能取"离中心最远的点"，外端反而更远）
  var hi = -1, side = '';
  for (var t = 0; t < pts.length; t++) {
    var px = pts[t][0], py = pts[t][1];
    if (Math.abs(px - mn) < 2) { hi = t; side = 'L'; break; }
    if (Math.abs(px - mx) < 2) { hi = t; side = 'R'; break; }
    if (Math.abs(py - my) < 2) { hi = t; side = 'B'; break; }
    if (Math.abs(py - mxy) < 2) { hi = t; side = 'T'; break; }
  }
  if (hi < 0) { noSide.push(w.net); continue; }   // 不属于本器件（M1 等其它电路）

  var outer = pts[hi === 0 ? 1 : 0];
  var lab = byPid[w.primitiveId];
  if (!lab) { noLabel.push(w.net); continue; }

  var W = String(w.net).length * FS * CW;
  var H = FS;
  var x0, x1, y0, y1, gap;

  if (side === 'L') {
    x0 = lab.x; x1 = lab.x + W; y0 = lab.y - H / 2; y1 = lab.y + H / 2;
    gap = outer[0] - x1;                       // 文字右端 vs 桩外端（外端更小）
  } else if (side === 'R') {
    x0 = lab.x; x1 = lab.x + W; y0 = lab.y - H / 2; y1 = lab.y + H / 2;
    gap = lab.x - outer[0];                    // 文字左端 vs 桩外端（外端更大）
  } else if (side === 'B') {
    // rot=90：竖直文字。厚度只占一个字高，长度沿 y。生长方向两种可能都按最坏情况取。
    x0 = lab.x - H / 2; x1 = lab.x + H / 2; y0 = lab.y - W; y1 = lab.y + W;
    gap = outer[1] - lab.y - W;                // 桩外端更小；最坏是文字向上长到 lab.y+W
  } else {
    x0 = lab.x - H / 2; x1 = lab.x + H / 2; y0 = lab.y - W; y1 = lab.y + W;
    gap = lab.y - W - outer[1];                // 桩外端更大；最坏是文字向下长到 lab.y-W
  }

  var a = perSide[side];
  a.n++;
  if (gap < a.minGap) {
    a.minGap = +gap.toFixed(1);
    a.worst = w.net + '|lab=' + lab.x.toFixed(0) + ',' + lab.y.toFixed(0) +
              '|outer=' + outer[0].toFixed(0) + ',' + outer[1].toFixed(0) + '|W=' + W.toFixed(1);
  }
  if (gap < 0) viol.push(side + '|' + w.net + '|gap=' + gap.toFixed(1));
  boxes.push({ side: side, net: w.net, x0: x0, x1: x1, y0: y0, y1: y1 });
}

['L', 'R', 'B', 'T'].forEach(function (k) { if (perSide[k].minGap === 1e9) perSide[k].minGap = null; });

// 相邻文字重叠检测（同边两两相交）
var overlap = [];
for (var i2 = 0; i2 < boxes.length; i2++) {
  for (var j2 = i2 + 1; j2 < boxes.length; j2++) {
    var A = boxes[i2], B = boxes[j2];
    if (A.side !== B.side) continue;
    if (A.x0 < B.x1 && B.x0 < A.x1 && A.y0 < B.y1 && B.y0 < A.y1) {
      overlap.push(A.side + '|' + A.net + '×' + B.net);
    }
  }
}

return {
  ok: (viol.length === 0 && overlap.length === 0 && noLabel.length === 0),
  designator: DES,
  bbox: [mn, mx, my, mxy],
  perSide: perSide,
  overlap: overlap.slice(0, 20),
  viol: viol.slice(0, 20),
  noLabel: noLabel.slice(0, 20),
  otherNets: noSide.length
};
