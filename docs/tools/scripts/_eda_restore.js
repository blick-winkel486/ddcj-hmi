// EDA 页面源码恢复（通过桥接 /execute 执行）
// 用法：把下面 PATH 改成要恢复的快照，然后 node .tmp_exec_win.js _eda_restore.js <windowId>
// 注意：恢复后必须 closeDocument → openDocument 复核
// ⚠ 2026-11-07：历史快照已清空，当前无可用 .src.txt；需要时先跑 _eda_snapshot.js 生成。
var PATH = 'D:/it/实习/电卫士/backups/eda/P1_YYYYMMDD_HHMMSS.src.txt';
var f = await eda.sys_FileSystem.readFileFromFileSystem(PATH);
if (!f) return JSON.stringify({ok:false, reason:'read null: ' + PATH});
var text = await f.text();
var ok = false;
try { ok = await eda.sys_FileManager.setDocumentSource(text); } catch(e) { ok = String(e).slice(0,80); }
var save = false; try { save = await eda.sch_Document.save(); } catch(e) {}
return JSON.stringify({ok: ok, save: save, bytes: text.length});
