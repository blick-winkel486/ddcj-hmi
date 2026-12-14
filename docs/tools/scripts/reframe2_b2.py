# -*- coding: utf-8 -*-
"""
Board2 排版修正：注释从「框底」移到「标题正下方」。

原因（用户看截图指出"文本杂乱"）：注释贴在框底部时，会与下一个模块框的标题
挤在同一条水平带里（实测两个框之间只差 14 单位），读图时会把上一模块的注释
误当成下一模块的说明。改成"标题 → 注释"两行集中在框顶部，框之间只剩框线。

顺带把框的下边距从 +40 收到 +25（底部本来就是纯空白）。
"""
import json, os, sys, time
sys.path.insert(0, "D:/it/实习/电卫士/docs/99_构建脚本")
from bridge_exec import run
from reframe_b2 import text_w
from retext_b2 import MODULES

HERE = os.path.dirname(os.path.abspath(__file__))


def count_src(kind):
    r = run("return await eda.sys_FileManager.getDocumentSource();", 90)
    return (r.get("result") or "").count('"%s"' % kind)


def main():
    pins = {x['des']: x for x in json.load(open(os.path.join(HERE, 'b2_pins.json'), encoding='utf-8'))}
    PAD = 18
    body = {}
    for des, c in pins.items():
        xs = [p['x'] for p in c['pins']] + [c['x']]
        ys = [p['y'] for p in c['pins']] + [c['y']]
        body[des] = (min(xs) - PAD, min(ys) - PAD, max(xs) + PAD, max(ys) + PAD)

    # ---- 1) 循环清空矩形与文本（getAll 不可信，按源码计数判） ----
    for kind, api in (("RECT", "sch_PrimitiveRectangle"), ("TEXT", "sch_PrimitiveText")):
        for rnd in range(6):
            n = count_src(kind)
            if n == 0:
                break
            run("""
const t = await eda.%s.getAll();
const ids = t.map(x => x.getState_PrimitiveId());
for (let i = 0; i < ids.length; i += 5) {
  try { await eda.%s.delete(ids.slice(i, i+5)); } catch(e) {}
}
await eda.sch_Document.save();
return t.length;
""" % (api, api), timeout=120)
            time.sleep(1.0)
        print("%s left: %d" % (kind, count_src(kind)))
        if count_src(kind):
            print("!! %s 清不干净" % kind); return 1

    # ---- 2) 新坐标：标题 + 注释集中在框顶部 ----
    # ★ 坐标方向（2026-10-23 实测纠正）：EDA 画布 **y 越大越靠上**。
    #   矩形源码 dotY1=-348 / dotY2=-87 ← 传 create(x, y+h, w, h) 覆盖公开 y∈[y, y+h]，
    #   其中 y 是**视觉下端**、y+h 是**视觉上端**。之前把"top"当上端 → 文字全落在框底，
    #   正好压住器件 Name（HEADER20X2_… / 1X4P）与网名标签。
    frames, texts = [], []
    highs = []
    for mod, devs, title, note in MODULES:
        x1 = min(body[d][0] for d in devs); y1 = min(body[d][1] for d in devs)
        x2 = max(body[d][2] for d in devs); y2 = max(body[d][3] for d in devs)
        w = max((x2 + 45) - (x1 - 45), text_w(title, 24) + 70, text_w(note, 11) + 24)
        low = y1 - 20            # 视觉下端（y 小）
        high = y2 + 60           # 视觉上端（y 大）；60 是"标题+注释"的最小安全值
        frames.append([x1 - 45, low, round(w), round(high - low)])
        texts.append([x1 - 37, high - 28, title, 24, True, '#12315E'])
        texts.append([x1 - 37, high - 50, note, 11, False, '#5A6472'])
        highs.append(high)
    # 总标题放到整图最上方（y 最大端）
    texts.append([100, max(highs) + 45, 'Board2 · STM32F103C8T6 最小系统板', 28, True, '#0F2E52'])

    r = run("""
const F = %s;
const out = [];
for (const [x, y, w, h] of F) {
  try { out.push(!!(await eda.sch_PrimitiveRectangle.create(x, y + h, w, h, 0, 0, '#B9C2CE', null, 1, 1))); }
  catch (e) { out.push('ERR'); }
}
return out;
""" % json.dumps(frames))
    print("frames:", json.dumps(r.get("result"), ensure_ascii=False)[:120])

    os.system('python "%s"' % os.path.join(HERE, '_front.py'))
    time.sleep(1.0)
    ok = 0
    for i in range(0, len(texts), 3):
        chunk = texts[i:i + 3]
        r = run("""
const T = %s;
let ok = 0; const bad = [];
for (const [x, y, s, fs, bold, color] of T) {
  let t = null;
  for (let a = 0; a < 4 && !t; a++) {
    try { t = await eda.sch_PrimitiveText.create(x, y, s); } catch (e) { t = null; }
    if (!t) await new Promise(r => setTimeout(r, 200));
  }
  if (!t) { bad.push(s.slice(0, 14)); continue; }
  try { t.setState_FontSize(fs); t.setState_Bold(!!bold); t.setState_TextColor(color); await t.done(); } catch (e) {}
  ok++;
}
return {ok, bad};
""" % json.dumps(chunk))
        res = r.get("result") or {}
        ok += res.get("ok", 0)
        if res.get("bad"):
            print("  BAD", res["bad"])
        time.sleep(1.0)
    print("texts created:", ok, "/", len(texts))
    run("await eda.sch_Document.save(); return 1;")
    time.sleep(1.2)
    print("source RECT:", count_src("RECT"), " TEXT:", count_src("TEXT"))
    return 0


if __name__ == '__main__':
    sys.exit(main())
