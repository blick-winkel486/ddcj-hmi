await eda.dmt_EditorControl.openDocument('3525b3e9ac4081bd');
var cs = await eda.sch_PrimitiveComponent.getAll();
var out = [];
for (var i = 0; i < cs.length; i++) {
  var c = cs[i];
  var comp = null; try { comp = c.getState_Component(); } catch(e) {}
  var nm = comp ? String(comp.name || '') : '';
  if (nm === 'Ground-GND') continue;
  var pins = await eda.sch_PrimitiveComponent.getAllPinsByPrimitiveId(c.primitiveId);
  var pl = [];
  for (var j = 0; j < pins.length; j++) pl.push(Math.round(pins[j].x) + ',' + Math.round(pins[j].y));
  out.push(String(c.getState_Designator() || '') + '|' + String(c.primitiveId) + '|' + nm + '|' + Math.round(c.getState_X()) + ',' + Math.round(c.getState_Y()) + '|r' + c.getState_Rotation() + '|' + pl.join(' '));
}
return JSON.stringify(out);
