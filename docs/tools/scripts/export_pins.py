# -*- coding: utf-8 -*-
"""导出全器件引脚底账 linux_pins.json（分批，避开 30s 超时）"""
import json, os, sys, time, urllib.request

URL = "http://127.0.0.1:49620/execute"
HERE = os.path.dirname(os.path.abspath(__file__))
BATCH = 12


def run(code, timeout=45):
    body = json.dumps({"code": code}).encode("utf-8")
    req = urllib.request.Request(URL, data=body, headers={"Content-Type": "application/json"})
    try:
        return json.loads(urllib.request.urlopen(req, timeout=timeout).read().decode("utf-8"))
    except Exception as e:
        return {"EXC": str(e)[:200]}


r = run("""
const c = await eda.sch_PrimitiveComponent.getAll();
return c.map(x => ({des: x.designator, id: x.getState_PrimitiveId(), x: x.x, y: x.y}));
""")
if not r.get("success"):
    print("read failed", r); sys.exit(1)
comps = r["result"]
print("components:", len(comps))

ledger = []
for i in range(0, len(comps), BATCH):
    chunk = comps[i:i + BATCH]
    code = """
const LIST = %s;
const out = [];
for (const it of LIST) {
  try {
    const pins = await eda.sch_PrimitiveComponent.getAllPinsByPrimitiveId(it.id);
    out.push({...it, pins: (pins || []).map(p => ({num: p.pinNumber, name: p.pinName, x: p.x, y: p.y, type: p.pinType}))});
  } catch(e) { out.push({...it, pins: [], err: String(e).slice(0,80)}); }
}
return out;
""" % json.dumps(chunk)
    t0 = time.time()
    res = run(code)
    if not res.get("success"):
        print("BATCH FAIL", i, res); sys.exit(1)
    ledger.extend(res["result"])
    print("batch %d: %d comps, %.1fs" % (i, len(res["result"]), time.time() - t0))
    time.sleep(0.3)

json.dump(ledger, open(os.path.join(HERE, "linux_pins.json"), "w", encoding="utf-8"),
          ensure_ascii=False, indent=1)

tot = sum(len(x["pins"]) for x in ledger)
zero = [x["des"] for x in ledger if not x["pins"]]
print("total pins:", tot, " comps with 0 pins:", zero)
for x in ledger:
    print("%-6s %2d pins" % (x["des"], len(x["pins"])))
