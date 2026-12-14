# 工具脚本目录（原 `99_构建脚本`，2026-12-13 迁至 `docs/tools/scripts/`） · 这里放什么

> 2026-10-29 整理：本目录原 546 个文件 / 13 MB，其中大部分是画原理图时的一次性探针（`drc3.js`、`probe9.py` 之类）。
> 现在只留 **93 个 / 1.43 MB**（**2026-12-09 复核**；11-06 时为 86 个 / 1.6 MB），分四类。11-06 又清掉 1150+ 个过期探针与临时文件，见 §四。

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

## 二、被脚本引用的数据（删了脚本就跑不了）

`_pcb_geo_live.json`、`_pcb_comps.json`、`_pcb_pads_actual.json`、`_pcb_place.json`、`_pcb_routes.json`、
`_pins_full.json`、`_pins.json`、`linux_pins.json`、`linux_place.json`、`layout.json`、`symsize.json`、
`adapter_board_map.json`、`b2_pins.json`、`b2_place.json`、`conns_expected2.json` 等。

> 判断方法：删之前 `grep -r "<文件名>" .`，有引用就别删。

## 三、资料读取工具

`parse_schdoc.py`（读 Altium `.SchDoc`）、`extract_sch*.py`、`pdf_text.py`、`xlsxdump.py`、`export_pins.py`、`bridge_exec.py`。

## 四、已删除的一次性探针（2026-10-29：468 个｜2026-11-06：1150+ 个｜2026-12-09：`build_html.py`）

> **2026-12-09 清理**：删 `build_html.py` —— 它把 `docs/01_开发板阶段/需求与界面/` 下的 v1/v2/v3 方案渲染成 HTML，
> 但该目录已随文档迁移变空（运行必报 `FileNotFoundError`）；HTML 现由 `md2html.py` 的 `render/page` 按需生成，
> 产物在 `docs/history/Qt/html/`。`__pycache__/` 与 `.devlist.txt`（临时清单）一并删除。

删掉的是画板过程中的临时命令：`drc*.js`、`probe*.js/py`、`diag*.py`、`fix*.py`、`place_*.py`、
`*_b2.py`、`_eda_*.png`、`b2_*.png` 截图、`_src*.txt` 大 dump、`_backup/` 快照、`.bak_*`、`.log` 等。
**它们都在 git 历史里**，需要回看某次调试做了什么：

```bash
# 列出整理前的全部文件名
git show 9b4d3d0:docs/99_构建脚本 2>/dev/null || git ls-tree --name-only -r HEAD~1 docs/99_构建脚本

# 找回某一个
git show <本次提交的父提交>:docs/99_构建脚本/probe9.py

# 或者整目录恢复到临时位置
git checkout <父提交> -- docs/99_构建脚本 && mv docs/99_构建脚本 /tmp/old_scripts
```

> **2026-11-06 23:5x 第二批清理（1150+ 个 / 约 25 MB）**：11-05~11-06 两轮 EDA 逐脚核验又堆了
> **780 个下划线产物**（`_*.js` 探针 / `_*.json` 快照 / `.png` 截图）＋ 根目录 **370 个 `.tmp_*`**，
> 另清 `.tmp_docs/`（22 个）/ `__pycache__/` / `_backup/` / `_renum_archive/`。
> ⚠ **这批多数 git 未跟踪**，上面的 `git show` 找回方式**对它们不适用** ——
> 本来就是一次性产物，按 §五「用完就删」**直接删除、不做备份**（用户明确：不需要无意义的备份）。
> 判断能否删的方法：`grep -r "<文件名>" .`，**有引用就留**。
> 本轮因此保留了 **19 个在用依赖**（`_gen_ledger.js`、`_place.js`、`_full.js`、7 个 `.json` 等），
> 在用 `.py` 生成脚本与 `README.md` 全在；`_backup/` 由 `pcb_backup.py` 的 `os.makedirs(OUT, exist_ok=True)` 自动重建，删了不影响。
> 清理后本目录 **86 个文件 / 1.6 MB**，根目录 `.tmp_*` 归零。

> **2026-11-07 09:1x 第三批清理（116 个 / 约 45 MB）**：用户确认后**直接删除、不做备份** ——
> **`backups/`**（45 个 11-03~11-04 的旧工程快照：`.epro2` / `P1_*.src.txt` / `P1_*.json`，42 MB）＋
> **`.workbuddy/extract/`**（71 个手册 PDF 抽取文本与图片，2.7 MB；本机目录，不上传 GitHub）。
> ⚠ 两者 **git 未跟踪，删除后取不回来**；原始 PDF 手册仍在 `硬件资料/`，需引用原文时重新抽取。
> 当前 EDA 工程在嘉立创内，根目录无 `.epro2`，删除不影响实时图。
> `_eda_snapshot.js` / `_eda_restore.js` 保留（低频工具），但**运行前需先手工新建 `backups/eda/`**；
> 历史快照已清空，当前电路以实时网表为准。

> **2026-11-07 09:2x 第四批清理（23 个 / 512 MB）**：用户确认后**直接删除、不做备份** ——
> **`_backup_20261102/`**（11-02 烧录试验的 `boot_fit_*.img` / `boot_new.img` / `p1~p4.img` 分区 dump /
> `d0~d8.dtb` 等 12 个旧 dtb / `resource*.img`）。
> 判据：这些 dtb 是 11-02 从 `resource.img` 抠出来**手工 patch** 的旧设备树，
> **11-06 设备树已整份重写**（`bsp/dts/ztl-YM568-linux.dts` + panel dtsi，尚未编译 P18）；
> 11-04 已走通 **SDK 整包 `update.img` + 定制 rootfs（烧完即用）**，手改 boot 分区的中间态不再可用。
> git 未跟踪，无脚本引用（只有 11-02 日志正文提到，append-only 不动）。
> ⚠ `p1~p4.img` 原是**出厂分区灾备**，删后仓库无出厂快照；要恢复出厂固件需回 SDK / 定昌重拿
> （详见本机 `.workbuddy/memory/topics/03-烧录与救砖.md`，该目录不上传 GitHub）。
> ~~另 `_backup_20261104/`（109 MB）本轮保留、待用户决定~~ → **2026-11-27 已删**（用户要求清临时文件）。
> 整包镜像仍在 `D:\rk-firmware\firmware-custom-20261104-1036.img`（4.4 GB），boot 分区可从它还原。

## 五、规矩（写进 AGENTS.md）

以后新写的一次性探针**不要长期留在这里**：用完就删，需要留证据就写成一段说明放进对应 md 文档。
本目录只放「在用的脚本 / 被引用的数据 / 资料读取工具」三类。
