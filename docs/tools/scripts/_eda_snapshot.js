// EDA 页面源码快照（通过桥接 /execute 执行）
// 用法：node .tmp_exec_win.js _eda_snapshot.js <windowId>
// ⚠ 2026-11-07：历史快照目录已清空（backups/eda/ 已删）。运行前先手工新建该目录。
// 产物：backups/eda/P1_<stamp>.src.txt（整页源码，可用 _eda_restore.js 恢复）
//      backups/eda/P1_<stamp>.json（元数据：器件/导线/文本数）
var stamp = (function(){ var d=new Date(); function p(n){return (n<10?'0':'')+n;}
  return d.getFullYear()+p(d.getMonth()+1)+p(d.getDate())+'_'+p(d.getHours())+p(d.getMinutes())+p(d.getSeconds()); })();
var proj = await eda.dmt_Project.getCurrentProjectInfo();
var src = String(await eda.sys_FileManager.getDocumentSource('84a95df23e81d45d'));
var cs = await eda.sch_PrimitiveComponent.getAll();
var ws = await eda.sch_PrimitiveWire.getAll();
var ts = await eda.sch_PrimitiveText.getAll();
var meta = {time: stamp, project: proj && proj.name, comps: cs.length, wires: ws.length, texts: ts.length, bytes: src.length};
var dir = 'D:/it/实习/电卫士/backups/eda/P1_' + stamp;
var s1 = await eda.sys_FileSystem.saveFileToFileSystem(dir + '.src.txt', new Blob([src], {type:'text/plain'}), undefined, true);
var s2 = await eda.sys_FileSystem.saveFileToFileSystem(dir + '.json', new Blob([JSON.stringify(meta, null, 1)], {type:'application/json'}), undefined, true);
return JSON.stringify({meta: meta, saved: s1 && s2, path: dir});
