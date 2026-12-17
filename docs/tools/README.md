# 工具脚本目录（原 `99_构建脚本`，2026-12-13 迁至 `docs/tools/scripts/`） · 这里放什么

> 2026-10-29 整理：本目录原 546 个文件 / 13 MB，其中大部分是画原理图时的一次性探针（`drc3.js`、`probe9.py` 之类）。
> 现在留 **97 个 / 1.44 MB**（**2026-12-15 复核**；12-09 为 93 个 / 1.43 MB，11-06 为 86 个 / 1.6 MB），分四类。11-06 又清掉 1150+ 个过期探针与临时文件，见 §四。

## 一、在用的生成脚本

| 脚本 | 作用 |
|---|---|
| `gen_linux_sch.py`（v12 / v13） | 生成 Linux 底板原理图（`.sch`） |
| `wire_linux.py` / `wire_adapter.py` / `wire_stm32.py` | 按模块拉线 |
| `pcb_plan.py` → `pcb_place? / pcb_route.py / pcb_pour.py / pcb_outline.py / pcb_silk.py / pcb_silk_check.py / pcb_si.py / pcb_check.py / pcb_resync.py / pcb_emit.py / pcb_backup.py` | 转接板 PCB 全流程（布局 → 走线 → 灌铜 → 板框 → 丝印 → 自检）。⚠ **2026-11-11 起 PCB 已委托外部承接，这组脚本不再使用**，保留作历史（对应的转接板文档与 HTML 已于 11-12 删除） |
| `check_sch.py` | 原理图自检（悬空网络 / 单端点 / 器件重复） |
| `md2html.py` | 通用 Markdown → HTML 渲染器 |
| `check_layout.py` / `check_b2_layout.py` | 版图/布局自检 |
| `build_req.py` / `build_m485_v*.py` | 早期需求文档 / Modbus 章节的排版生成（历史，留作参考） |

### docs 文档自检（CI：`.github/workflows/docs-check.yml`，2026-12-15 加）

| 脚本 | 作用 |
|---|---|
| `check_links.py` | docs/ + 根入口的 markdown 链接有效性（0 失效才算过） |
| `check_agent_docs.py` | 工具入口（CLAUDE/Cursor/Cline/Copilot）只做指针，禁止复述硬约束数值（10 条指纹） |
| `check_doc_index.py` | `docs/README.md` 声称篇数与磁盘实际一致 |
| `check_changelog.py` | 棘轮：现行目录禁新增「变更记录」章节（存量豁免 M2 CAM_MCLK 踩坑注）；删除线更正注只统计不阻断 |
| `check_stale_facts.py` | 扫描现行四目录的「已失效结论」（规则源 `docs/tools/stale_facts.json`；命中和「复述历史的合法引用」无关即阻断，history/ 天然豁免） |

本地一次跑五个：`python docs/tools/scripts/check_{links,agent_docs,doc_index,changelog,stale_facts}.py`（需 `PYTHONUTF8=1`）。

## 二、被脚本引用的数据（删了脚本就跑不了）

`_pcb_geo_live.json`、`_pcb_comps.json`、`_pcb_pads_actual.json`、`_pcb_place.json`、`_pcb_routes.json`、
`_pins_full.json`、`_pins.json`、`linux_pins.json`、`linux_place.json`、`layout.json`、`symsize.json`、
`adapter_board_map.json`、`b2_pins.json`、`b2_place.json`、`conns_expected2.json` 等。

> 判断方法：删之前 `grep -r "<文件名>" .`，有引用就别删。

## 三、资料读取工具

`parse_schdoc.py`（读 Altium `.SchDoc`）、`extract_sch*.py`、`pdf_text.py`、`xlsxdump.py`、`export_pins.py`、`bridge_exec.py`。

## 四、清理历史

一次性探针（`drc*.js` / `probe*.js` / `_*.json` 快照 / 旧工程快照 / 分区 dump 等）已在 10-29、11-06、11-07、11-27 多批删除。
**删除编年史不写正文，见 git log**（`git log --follow -- docs/tools/`）。
找旧文件：`git show <提交>:docs/99_构建脚本`（旧路径）；判断能否删：`grep -r "<文件名>" .`，有引用就留。
多数为 git 未跟踪的一次性产物，删后不保留备份——这是既定约定（§五）。

## 五、规矩（写进 AGENTS.md）

以后新写的一次性探针**不要长期留在这里**：用完就删，需要留证据就写成一段说明放进对应 md 文档。
本目录只放「在用的脚本 / 被引用的数据 / 资料读取工具」三类。
