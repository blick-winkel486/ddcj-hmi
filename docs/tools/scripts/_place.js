var out = {};
var PER = '912c774883804152a0c2db2de531466e';
var DEV = '5656a267d6a14f98a73e887bde32ef4a';
try {
  var c = await eda.sch_PrimitiveComponent.create({ libraryType: '3', libraryUuid: PER, uuid: DEV }, 0, 0, undefined, 0, false, true, true);
  out.made = c ? 'ok' : 'null';
  if (c) { out.des = c.getState_Designator ? c.getState_Designator() : '?'; }
} catch(e){ out.e = String(e).slice(0,250); }
await new Promise(function(x){ setTimeout(x, 800); });
try { var all = await eda.sch_PrimitiveComponent.getAll() || []; out.comps = all.length; } catch(e){ out.gE = String(e).slice(0,100); }
try { await eda.sch_Document.save(); out.saved = true; } catch(e){}
return JSON.stringify(out).slice(0,500);
