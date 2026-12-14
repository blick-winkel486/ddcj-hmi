await eda.dmt_EditorControl.openDocument("3525b3e9ac4081bd");
var W = eda.sch_PrimitiveWire;
var out = {total: 0, rows: []};
var ids = await W.getAllPrimitiveId();
out.total = ids.length;
for (var i=0;i<ids.length;i++){
  var w = null;
  try { w = await W.get(ids[i]); } catch(e){ w = null; }
  if (w === null) { out.rows.push(ids[i] + ' | NULL'); continue; }
  var L = w.line || [];
  var segs = [];
  for (var j=0;j+3<L.length;j+=4) segs.push(Math.round(L[j])+','+Math.round(L[j+1])+'~'+Math.round(L[j+2])+','+Math.round(L[j+3]));
  out.rows.push(ids[i] + ' | ' + String(w.net||'') + ' | ' + segs.join(' ; '));
}
return JSON.stringify(out);
