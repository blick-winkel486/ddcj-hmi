// 位号总表数据源：把全图器件导成 JSON（供 gen_ledger.py 生成 MD）
// 关键：Name 常常是表达式（={Value} / ={Manufacturer Part}），必须查属性表解析，
//       封装是对象不是字符串 —— 直接用会写成 Python dict。
const cs = await eda.sch_PrimitiveComponent.getAll();
const attrs = await eda.sch_PrimitiveAttribute.getAll();

const byParent = {};
for (const a of attrs) {
  const p = a.getState_ParentPrimitiveId && a.getState_ParentPrimitiveId();
  const k = a.getState_Key && a.getState_Key();
  if (!p || !k) continue;
  if (!byParent[p]) byParent[p] = {};
  byParent[p][k] = a.getState_Value ? a.getState_Value() : '';
}

const s = (v) => (typeof v === 'string' ? v : '');

const rows = [];
for (const c of cs) {
  const d = c.getState_Designator && c.getState_Designator();
  if (!d || !String(d).trim()) continue; // 电源符号 / 短接符号不算器件
  const id = c.getState_PrimitiveId();
  const at = byParent[id] || {};

  let name = s(c.getState_Name && c.getState_Name());
  const expr = /^=\{([^}]+)\}$/.exec(name);
  if (expr) {
    const key = expr[1].trim();
    name = s(at[key]) || s(c.getState_ManufacturerId && c.getState_ManufacturerId()) || name;
  }

  const fp = c.getState_Footprint && c.getState_Footprint();
  const fpName = typeof fp === 'string' ? fp : (fp && fp.name) || '';

  rows.push({
    d: d,
    name: name,
    part: s(at['LCSC Part Name']),
    lcsc: s(c.getState_SupplierId && c.getState_SupplierId()),
    mfr: s(at['Manufacturer']),
    mpn: s(at['Manufacturer Part']) || s(c.getState_ManufacturerId && c.getState_ManufacturerId()),
    fp: fpName,
    cls: s(at['JLCPCB Part Class']),
    x: Math.round(c.getState_X()),
    y: Math.round(c.getState_Y()),
    rot: c.getState_Rotation(),
    bom: c.getState_AddIntoBom ? c.getState_AddIntoBom() : null
  });
}
return JSON.stringify({ total: rows.length, rows: rows });
