# 电卫士 · 文档入口

> **本页是唯一入口。** 新人（人或 AI）从这一页出发，按任务逐层展开，不需要通读全部文档。
> 组织方法见 [`explanation/文档体系说明.md`](explanation/%E6%96%87%E6%A1%A3%E4%BD%93%E7%B3%BB%E8%AF%B4%E6%98%8E.md)（Diátaxis + ADR + 单一状态源）。

---

## 〇、先读这 4 篇（约 10 分钟）

| # | 文档 | 回答什么 |
|---|---|---|
| 1 | [`AGENTS.md`](../AGENTS.md) | 规则 + 指针：三条易错点、文档规矩、接线铁律（§2 / §3 / §5 必读；事实正文在 `reference/关键事实与口径.md`） |
| 2 | [`status/项目现状.md`](status/%E9%A1%B9%E7%9B%AE%E7%8E%B0%E7%8A%B6.md) | **现在到哪了**：三条工作线、真板/开发板分开记、卡点、下一步——**状态的唯一权威** |
| 3 | [`explanation/三块板区分.md`](explanation/%E4%B8%89%E5%9D%97%E6%9D%BF%E5%8C%BA%E5%88%86.md) | 主板 / 开发板 / 真板分别是谁。**引用任何实测数字之前必读** |
| 4 | [`reference/环境地图.md`](reference/%E7%8E%AF%E5%A2%83%E5%9C%B0%E5%9B%BE.md) | 东西在哪、怎么连板、SDK/镜像位置 |

> 做软件再加读 [`guides/Qt应用索引.md`](guides/Qt%E5%BA%94%E7%94%A8%E7%B4%A2%E5%BC%95.md) → `qt-app/README.md`。

---

## 一、目录 = Diátaxis 四分法 + 两个补充

| 目录 | 类型 | 什么时候读 |
|---|---|---|
| [`reference/`](reference/) | **参考**：精确事实，无叙述 | 查规格、引脚、需求、位号、路径、环境 |
| [`how-to/`](how-to/) | **操作指南**：完成任务 | 做 PCB 交接、打镜像、导出封装 |
| [`guides/`](guides/) | **导航**：按主题的阅读入口 | 找 Qt 应用文档 |
| [`explanation/`](explanation/) | **解释**：背景与设计理由 | 搞懂"为什么这样设计" |
| [`status/`](status/) | **现状**：唯一当前状态 | 想知道"现在到哪了"——只读这一处 |
| [`decisions/`](decisions/) | **决策记录（ADR 化）** | 查某条结论为什么定/否，含 superseded 链 |
| [`history/`](history/) | **历史**：排查过程、旧版产物、审计、快照 | 追历史，不用来回答"现在是什么" |
| [`tools/`](tools/) | 生成脚本与数据 | 维护文档时用 |

> **规矩：现状只在 `status/`；决策只在 `decisions/`；历史只在 `history/`。** 别在别处再抄一遍。

---

## 二、按任务路由

| 你要做什么 | 去哪 |
|---|---|
| 现在到哪 / 下一步 | [`status/项目现状.md`](status/%E9%A1%B9%E7%9B%AE%E7%8E%B0%E7%8A%B6.md) |
| 硬事实（接口/供电/核心板/调试参数） | [`reference/关键事实与口径.md`](reference/%E5%85%B3%E9%94%AE%E4%BA%8B%E5%AE%9E%E4%B8%8E%E5%8F%A3%E5%BE%84.md) —— **AGENTS.md 事实正文搬到这里** |
| 某条结论为何被否 / 双向链接 | [`decisions/被推翻结论对照.md`](decisions/%E8%A2%AB%E6%8E%A8%E7%BF%BB%E7%BB%93%E8%AE%BA%E5%AF%B9%E7%85%A7.md) |
| 改原理图、位号、引脚、dts | [`reference/模块设计索引.md`](reference/%E6%A8%A1%E5%9D%97%E8%AE%BE%E8%AE%A1%E7%B4%A2%E5%BC%95.md) → [`decisions/结论台账.md`](decisions/%E7%BB%93%E8%AE%BA%E5%8F%B0%E8%B4%A6.md)（唯一决策源）→ [`reference/引脚分配与设备树对照.md`](reference/%E5%BC%95%E8%84%9A%E5%88%86%E9%85%8D%E4%B8%8E%E8%AE%BE%E5%A4%87%E6%A0%91%E5%AF%B9%E7%85%A7.md)（v2 现行） |
| PCB / 结构 | [`how-to/PCB设计交接.md`](how-to/PCB%E8%AE%BE%E8%AE%A1%E4%BA%A4%E6%8E%A5.md)（唯一交接依据） |
| 最高需求（老板原话 + 梳理） | [`reference/最高需求_原话与梳理.md`](reference/%E6%9C%80%E9%AB%98%E9%9C%80%E6%B1%82_%E5%8E%9F%E8%AF%9D%E4%B8%8E%E6%A2%B3%E7%90%86.md) —— **与需求确认文档冲突时以它为准** |
| 需求争议 | [`reference/需求确认文档.md`](reference/%E9%9C%80%E6%B1%82%E7%A1%AE%E8%AE%A4%E6%96%87%E6%A1%A3.md)——**没写的就是不做** |
| Qt 界面 / 后端 | [`guides/Qt应用索引.md`](guides/Qt%E5%BA%94%E7%94%A8%E7%B4%A2%E5%BC%95.md) |
| 连板调试 / 两根 USB 线 / 交叉编译部署 | [`how-to/开发调试连接.md`](how-to/%E5%BC%80%E5%8F%91%E8%B0%83%E8%AF%95%E8%BF%9E%E6%8E%A5.md) |
| 避坑 / 为什么这么判断（AI 工作记忆萃取） | [`explanation/经验/`](explanation/%E7%BB%8F%E9%AA%8C/)：[调试](explanation/%E7%BB%8F%E9%AA%8C/%E8%B0%83%E8%AF%95%E7%BB%8F%E9%AA%8C%E9%9B%86.md) · [环境工具链](explanation/%E7%BB%8F%E9%AA%8C/%E7%8E%AF%E5%A2%83%E4%B8%8E%E5%B7%A5%E5%85%B7%E9%93%BE%E7%BB%8F%E9%AA%8C.md) · [认知纪律](explanation/%E7%BB%8F%E9%AA%8C/%E8%AE%A4%E7%9F%A5%E4%B8%8E%E7%BA%AA%E5%BE%8B.md) |
| 柜内异常识别：接下来怎么走 / 有哪些坑 | [`explanation/柜内异常识别_路线图与注意点.md`](explanation/%E6%9F%9C%E5%86%85%E5%BC%82%E5%B8%B8%E8%AF%86%E5%88%AB_%E8%B7%AF%E7%BA%BF%E5%9B%BE%E4%B8%8E%E6%B3%A8%E6%84%8F%E7%82%B9.md)（P2/P3 规划、样本与验收、五类注意点）；现行口径在 [`reference/板端环境与外设接入基线.md`](reference/%E6%9D%BF%E7%AB%AF%E7%8E%AF%E5%A2%83%E4%B8%8E%E5%A4%96%E8%AE%BE%E6%8E%A5%E5%85%A5%E5%9F%BA%E7%BA%BF.md) §15 |
| 真板调试 | [`reference/板端环境与外设接入基线.md`](reference/%E6%9D%BF%E7%AB%AF%E7%8E%AF%E5%A2%83%E4%B8%8E%E5%A4%96%E8%AE%BE%E6%8E%A5%E5%85%A5%E5%9F%BA%E7%BA%BF.md) + [`how-to/镜像制作.md`](how-to/%E9%95%9C%E5%83%8F%E5%88%B6%E4%BD%9C.md)；具体排查过程在 [`history/真板/`](history/真板/) |
| 审计修复状态 | [`history/审计/第二轮/00_审计总报告.md`](history/%E5%AE%A1%E8%AE%A1/%E7%AC%AC%E4%BA%8C%E8%BD%AE/00_%E5%AE%A1%E8%AE%A1%E6%80%BB%E6%8A%A5%E5%91%8A.md) 开头「当前统计」；**正文为冻结基线，注意文末更正注** |
| 引用实测数字 | 先读 [`explanation/三块板区分.md`](explanation/%E4%B8%89%E5%9D%97%E6%9D%BF%E5%8C%BA%E5%88%86.md)，标明载体 |

---

## 三、写文档规矩

统一在 [`AGENTS.md`](../AGENTS.md) §3 维护（一篇一件事 / 按类型归位 / 不堆积变更注 / 单一状态源 / 索引跟着改 / 写完核链接），本页不复述。
三条可机械执行的检查挂在 `.github/workflows/docs-check.yml`：`check_links.py`（链接 0 失效）、
`check_agent_docs.py`（入口不复述硬约束）、`check_doc_index.py`（本页篇数与磁盘一致）。

---

## 四、完整清单

按目录浏览即可： [`reference/`](reference/) · [`how-to/`](how-to/) · [`guides/`](guides/) · [`explanation/`](explanation/) · [`status/`](status/) · [`decisions/`](decisions/) · [`history/`](history/) · [`tools/`](tools/)。

> 共 **78 篇**（原 53 篇项目文档 + 16 篇审计文档 + 文档体系说明 + 4 篇经验/连板文档 + 关键事实与口径 + 被推翻结论对照 + 柜内异常识别路线图 + 最高需求原话与梳理），全部纳入本结构；篇数以磁盘为准。
> **AGENTS.md 只留规则 + 指针**，事实正文在 `reference/关键事实与口径.md`，状态在 `status/项目现状.md`。
> `explanation/经验/` 三篇是从两个 AI 工作记忆（`.workbuddy/memory/`）萃取的调试/环境工具链/认知纪律经验，是 docs 里原本缺失的隐性知识。
