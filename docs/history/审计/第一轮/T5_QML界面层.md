# T5 · QML 界面层全量审计报告

> 审计对象：`qt-app/src/qml/` 全部 49 个文件（main.qml + BottomNav + FaceAuthDialog + components 26 个 + pages 22 个，约 7360 行）。
> 审计方式：逐文件通读源码 + grep 交叉验证引用关系，只读不改。
> 日期：2026-12-09。载体口径：7 寸竖屏 1024×600 按 600×1024 竖用，eglfs 真屏 / software 后端 VNC 调试，Qt 5.15.13。
> 口径铁律遵守声明：屏上「测试画面 / 演示 / 未配置 / 示例」字样是如实标注，本报告**不将其列为 bug**；相反，标注体系的完整性作为达标项记录（见 §九）。

---

## 〇 总体评价

这一层 QML 的整体质量**高于常见工业 HMI 项目**：

- **架构纪律好**：QML 基本只做绑定与布局，业务全部收敛在 AppCore（C++）；颜色集中在 Theme（main.cpp 一张表）；滚动口径收敛在 PageBase；材质收敛在 Panel/MetalBand；按钮/输入/选择/开关 5 件套语义清晰。
- **踩坑经验已固化成注释**：大量"实测踩过"的注释（Popup 手写 x/y 几何不同步、ScrollView 不滚、visible 不阻止绑定求值、绑定环 → 段错误、font 整组赋值冲突等）既是文档也是防线，接手成本显著降低。
- **性能意识在线**：页面常驻 + visible 切换（实测 51~328ms → ~0）、Timer 全部挂 `running: page.visible`、软件渲染下克制使用动画、Canvas 按需 requestPaint、Repeater 只实例化筛选后条目。
- **无障碍与误操作防护有基本盘**：Btn 最小 52px（仰角伸手场景自定标准）、高风险操作统一走人脸/密码二次确认、清除/删除类全部 DialogCard danger 确认。

主要问题集中在：**安全路径的防护不对称（T5-01）**、**文案与功能入口矛盾（T5-02）**、**常驻模式下不可见页的绑定/Ticker 开销未隔离彻底（T5-05/T5-13）**、**主题色硬编码副本与三页复制粘贴趋势图（T5-10/T5-11）**、**死页面/死资源未清理（T5-06/T5-07）**。

**P0（交付阻断）：0 条。** P1 两条均为低成本可修的口径/安全问题。

---

## 一、架构维度

### T5-01 ｜架构/安全 ｜ P1
- **位置**：`FaceAuthDialog.qml:220-224`（密码确认按钮 onClicked）、`FaceAuthDialog.qml:97-100`（人脸路径 20 次上限对照）
- **问题**：密码授权路径无任何防暴力破解机制——`verifyPassword` 失败仅清空输入框让用户重试，无失败计数、无锁定窗口、无递增延时。而同一弹层的人脸路径有"20 次 / 12 秒"上限提示。操作密码为 4 位数字（1~9999，默认 1234，点表 0x0039），柜前可无限枚举，配合默认密码等于高危操作（挂牌/禁止合闸/验电自检）实际无门禁。两条认证路径防护强度严重不对称。
- **优化方向**：在 C++（AppCore）侧加失败计数 + 锁定窗口（如 5 次失败锁 60 秒，锁定期间密码与人脸路径都提示剩余时间）；QML 层复用人脸路径的提示模式显示剩余尝试次数。注意锁定状态要落盘防"重启绕过"。
- **预期收益**：堵住柜前背密码枚举通道；认证子系统两条路径防护对齐，审计留痕里也能体现"失败被计数"。

### T5-02 ｜功能/口径 ｜ P1
- **位置**：`FileManager.qml:87`（空态文案"录像由「视频」页手动触发或告警联动产生"）对照 `VideoPage.qml` 全文（只有"保存监控图片"saveSnapshot 与 recLen 设置，无手动录像按钮）；`README.md §一` 表格"双 IPC 预览 / 抓图 / 录像"
- **问题**：三处口径互相矛盾——FileManager 告诉用户去视频页手动触发录像，视频页却没有该按钮；VideoPage 文件头注释（第 9~11 行）又说"不做 7x24，事件触发短段（操作/告警联动）"。运维照文案找按钮找不到，违反本项目"没有的东西不能显示成有"的铁律（反向：有的入口文案说有、界面没有）。
- **优化方向**：先定产品口径——若手动录像属需求（README 写了"录像"），在 VideoPage 通道卡补"开始/停止录像"按钮（走已有 subsys 录像管线，后端能力具备）；若只做事件联动，改 FileManager 文案为"录像由告警/操作事件联动产生"并同步 README 表格。
- **预期收益**：消除入口级误导；文档、文案、界面三者对齐，验收不被追问。

### T5-03 ｜架构 ｜ P2
- **位置**：`ParamSettings.qml:32-63`（unlocked/orig/dirty/saved/commit/refillInputs/resetDraft/rollbackDraft 草稿事务状态机）、`main.qml:516-521`（宿主调用 resetDraft/rollbackDraft 钩子）
- **问题**：参数页的"草稿快照 → 逐项 commit → 未保存切走回滚"是一套完整的编辑器事务模型，写在 QML 页面里：orig 深拷贝（JSON.parse(JSON.stringify)）、dirty 字典、递归 children 树扫描回填（refillInputs）。逻辑链长（回滚经 C++ setSetting → settingsChanged 信号 → Select 回写 Connections 闭环）、无任何单测覆盖（82 项单测都在 C++ 侧）、且只覆盖带 fieldKey 的 Input，Select/Stepper/Toggle 的回显走另一条信号回环路径，两套机制并存。这是全 QML 层业务逻辑越界最深的一处。
- **优化方向**：把草稿事务挪进 C++（AppCore 提供 beginDraft/commitDraft/rollbackDraft，或独立 QObject），QML 只保留钩子调用；Input 回填改为值绑定 + C++ 通知（摆脱 fieldKey 递归扫描）。迁移后可补单测（快照/回滚/部分提交）。
- **预期收益**：约 40 行状态机进入可单测范围；"未保存切走回滚"这类关键行为从"注释自证"变成"测试自证"。

### T5-04 ｜功能 ｜ P2
- **位置**：`main.qml:450-538`（pageHost：18 个常驻 Loader，切换只改 visible）
- **问题**：页面常驻换来了切换 0 开销（好的权衡，注释有实测数据），但**属性绑定不随 visible 暂停**：C++ 每秒/每数秒发出的 deviceStatusChanged、envChanged、pdChanged、tempPointsChanged 等通知会驱动全部 18 页的 Text/派生属性重新求值（如 DeviceStatus 的 st.* 全卡、DataHome 的 sensor() 查找、TrendPage 图例等），不可见页的求值结果无人消费。Timer 已全部 visible 门控（做得好），但绑定这条通道没关门。2G RAM + software 渲染板上，稳态 CPU 有白白消耗；事件页三张卡这类"进页才刷新"的数据也已被 active 模式覆盖，说明思路存在、只是没铺开。
- **优化方向**：分级处理——低刷新数据（装置状态、外设位）由 C++ 侧聚合降频（本来就慢）；高刷新数据在页面侧用"进页拉取 + visible 期间跟随"模式（与 EventAuditCard 的 active 同构）包裹派生属性；对最重的两三页（DeviceStatus/EventLog/FileManager）评估是否值得，其余页保持现状（收益/成本比不高）。
- **预期收益**：稳态 CPU 占用下降，软件渲染帧预算留给视频页与键盘弹出时的整屏重绘。

### T5-05 ｜架构/代码质量 ｜ P2
- **位置**：`qml.qrc`（Infrared.qml 收录）对照 `main.qml:64-85`（sectionUrl 无"红外"）、`main.qml:473-483`（pageUrls 18 项无 Infrared）；grep 全仓 0 引用
- **问题**：`pages/Infrared.qml`（93 行）是不可达死页面：导航映射、页面宿主、main.cpp 均无引用，永不实例化。main.qml 头注释明确"红外测温页 点表无任何红外寄存器 → 已从菜单移除"，但文件仍编进 qrc 分发。它还携带一份独立的 25~55℃ 伪色映射函数与 1 秒重绘 Timer（若将来被误接入会成为隐患）。
- **优化方向**：删除文件并从 qrc 摘除（git 历史可取回，符合本仓归档惯例）；若保留作选配预留，文件头须注明"当前不可达、接入需登记 sectionUrl"，且伪色映射并入统一工具。
- **预期收益**：49 文件口径与实际 18+1 弹层对齐；二进制与维护面缩小；防止后续"考古式"误接入。

### T5-06 ｜架构/资源 ｜ P2
- **位置**：`qml.qrc`（`assets/tex/brushed_256x72.png` 收录）；grep 全 QML 0 引用
- **问题**：拉丝贴图资源已无任何引用（MetalBand 2026-11-27 改版后用纯渐变实现，见 `MetalBand.qml:21-27`），但仍随 qrc 编入二进制。同类先例（grain_64.png）已在删除时同步摘除 qrc（main.qml:540-542 注释），这张漏了。
- **优化方向**：从 qrc 移除（文件可留磁盘或一并删，git 可回溯）。
- **预期收益**：资源清单与实际引用一致，包体减小；避免"以为有拉丝贴图在用"的误判。

### T5-07 ｜架构 ｜ P3
- **位置**：`main.cpp:129-226`（Theme 以 QVariantMap + setContextProperty 暴露）
- **问题**：Theme 键名拼错（如 `Theme.okk`）只在运行时得到 undefined（颜色静默变黑或报 "Cannot assign undefined"），编译期与加载期均不可见；QVariantMap 属性访问每次走 context 查找 + 字符串转 color。当前规模（约 40 键、全站高频访问）可用，但治理上欠一层防线。
- **优化方向**：维持"一张表"理念不变，把载体从 contextProperty 换成 qmlRegisterSingletonType + QObject 的 Q_PROPERTY（color 类型直出）；或在 QML 侧建一个 `ThemeCheck.qml` 冒烟文件遍历断言键非空，进截图模式自动跑一次。
- **预期收益**：键名错误在构建/冒烟阶段暴露；绑定求值路径略短（对 software 后端是纯赚）。

### T5-08 ｜架构 ｜ P3
- **位置**：`DataHome.qml:22-26`、`EnvMonitor.qml:25-29`、`SmokeMonitor.qml:27-31`
- **问题**：`sensor(key)` 线性查找 envSensors 的同构函数复制三份（含 `val()/fmt()` 格式化也各有一份近似实现）。后端 envSensors 数据结构若调整（如改 map），要三处同改。
- **优化方向**：抽共享工具（单例 `EnvUtil` 或 `utils.js` 库 import）；或 C++ 直接暴露按 key 索引的 invokable。
- **预期收益**：传感器查找/格式化一处维护；三页行为永远同步。

### T5-09 ｜架构 ｜ P3
- **位置**：`main.qml` 全文件（718 行）
- **问题**：根文件承担了 8 类职责：导航路由、告警聚合（alarmList 绑定）、toast、息屏计时、键盘挂载与穿透吸收、overlay 旋转重挂、窗口尺寸策略，以及**纯验收工具的截图驱动**（shotDialog/eachFlickable/shotScroll/shotScrollReset，144-214 行约 70 行）。后者只被 main.cpp 的 DDCJ_SHOT_DIR 模式调用，与运行时逻辑混在同一作用域。
- **优化方向**：截图驱动抽成 `ShotDriver.qml`（条件实例化：环境变量存在才创建）或 js 库；toast 抽 `Toast.qml` 组件（show/hide 逻辑自持）。根文件回到"壳 + 导航"。
- **预期收益**：main.qml 降至 ~400 行；验收工具改动不再有误伤运行时风险。

### T5-10 ｜架构 ｜ P3
- **位置**：`PageBase.qml:44-49` 与 `PrimaryDiagram.qml:84-91`（grid_40.png 平铺两处实现）
- **问题**：深底细网格背景在 PageBase 与 PrimaryDiagram 各写一份（贴图路径字符串两份）。PrimaryDiagram 的例外有完整注释背书（不滚动、自控白卡），但贴图 source 字符串与平铺参数未共享，改贴图要两处改（PrimaryDiagram.qml:20 注释自己也承认）。
- **优化方向**：最低成本——把 `qrc:/assets/tex/grid_40.png` 提为共享常量（或 Theme 键）；进一步——抽 GridBg 组件供两处实例化。
- **预期收益**：换网格贴图/密度时不再漂移。

---

## 二、功能与交互完整性

### T5-11 ｜功能/误操作防护 ｜ P2
- **位置**：`FaceAuthDialog.qml:107-110`（acceptTimer 800ms → `dlg.accepted()`）→ `main.qml:636`（`executeAuth` 直接下发）
- **问题**：人脸识别通过后 0.8 秒**自动执行**高危操作（挂牌/摘牌、禁止合闸投退、验电自检），中间无人工确认步骤。柜前场景常有多人（一人操作、他人围观/路过），摄像头认出的若是围观者或路过者（1:N 误命中），高危指令会被无声下发。界面已有"已通过"绿实心按钮占位，但它是禁用态、不再是确认动作。
- **优化方向**：通过后停留"已通过 + 姓名 + 相似度"状态，把该位置按钮改为可点的"确认执行"（位置不动、语义改变），或保持 800ms 展示但把"取消"窗口留足（超时才执行则不解决误命中）。同时保留"认出即展示"的快反馈。
- **预期收益**：误识别不再直接变成母线侧指令；最后一步由人拍板，与"高风险操作需二次确认"的产品自述完全对齐。

### T5-12 ｜功能 ｜ P2
- **位置**：`main.qml:556-568`（熄屏遮罩 z:999）与 `main.qml:683-702`（键盘穿透吸收层 z:1999999、SoftKeyboard z:2000000、`visible: KeyPad.active`）
- **问题**：熄屏只置黑遮罩，未 detach 软键盘、未清输入焦点。停留在参数页/密码框输入状态时 idle 超时熄屏：黑屏上键盘面板与吸收层（z 远高于遮罩）仍然显示且键位可点，人体感应/触摸唤醒的语义被"幽灵键盘"破坏。遮罩注释自己强调"必须盖过顶栏，否则整屏并不熄灭"——键盘这条更高层漏了同样的逻辑。
- **优化方向**：`blanked` 置位时执行 `KeyPad.detach()` 并清活动焦点（或把遮罩 z 提到键盘之上并 enabled 拦截）；唤醒后需要用户重新点输入框唤起键盘，属可接受代价。
- **预期收益**：熄屏状态完整可信；夜里柜面上不再出现"黑屏配键盘"的怪异画面。

### T5-13 ｜功能/性能 ｜ P2
- **位置**：`EventBoardRecordsCard.qml:62-63`（Timer 12s `running: recCard.active` 轮询 recordBlockInfo×2）对照 `recCard.expanded`（27 行，默认收起）
- **问题**：主板原始记录卡默认收起（"工程信息默认收起"是正确的产品决策），但轮询不看 expanded——页面可见期间每 12 秒仍对主板发两块记录区的读请求并重建 blkA/blkO 对象，收起状态下这些数据永远无人看。active 门控（页面级）做了，卡片级（展开态）没做。
- **优化方向**：Timer 的 running 改为 `active && expanded`（展开才轮询）；展开瞬间立即 refresh 一次。
- **预期收益**：Modbus 轮询负载下降（记录区是较大的批量读）；"数据拉了没人看"的浪费归零。

### T5-14 ｜功能/UI ｜ P3
- **位置**：`main.qml:381-386`（commBanner"去检查"）、`main.qml:431-436`（alarmBanner"查看"）
- **问题**：两条横幅整条可点（MouseArea 已覆盖 40px 高），但提示词"去检查/查看"是纯 12px 文字、无图标无边框无按压反馈，可点性（affordance）弱——用户大概率不知道能点。顶栏注释强调"同一状态不在屏上写两遍"的信息纪律，但交互暗示缺席。
- **优化方向**：尾部加 chevron 图标（Icon 已有 "chevron"）或把提示词升级为小号 ghost 按钮样式；按压给变色反馈。
- **预期收益**：断链/告警横幅从"看得见"变成"知道能点"，直达自检/事件页的动线真正打通。

### T5-15 ｜功能 ｜ P3
- **位置**：`PartialDischarge.qml:128-167`、`ArcProtect.qml:85-125`、`SmokeMonitor.qml:98-143`（趋势卡 Canvas）
- **问题**：三页 5 秒滚动趋势图只画网格 + 阈值虚线 + 折线，无 y 轴刻度数值（maxV 只在内部计算）、无 x 轴时间窗标注（40 点 × 5s = 200 秒只能从代码推）。运维判断"当前值离阈值多远"完全靠目测比例。
- **优化方向**：与 T5-20 的趋势组件抽象合并做：在图内四角标注 maxV/0 与时间窗（"近 200 s"），或阈值线旁标数值（threshold 已知，一行 Text 叠加即可起步）。
- **预期收益**：曲线从"看形状"升级为"读数值"，告警预判成本下降。

### T5-16 ｜功能 ｜ P3
- **位置**：`TrendPage.qml:55` 与 `TrendPage.qml:67`（两个 Tabs 各自 `Component.onCompleted: Qt.callLater(page.load)`）
- **问题**：页面构建时 load() 被排队执行两次（两个页签组件各自触发）。幂等无实害，但重复发起 6 次 SQLite 查询（3 相 × daily/monthly）。
- **优化方向**：初始化收敛到页面自身 `Component.onCompleted` 一次，页签只留 onCurrentIndexChanged。
- **预期收益**：进页查询减半；初始化路径单一可追。

### T5-17 ｜功能 ｜ P3
- **位置**：`FaceLibrary.qml:205-234`（Connections 嵌在 Column 内、缩进 8 空格）
- **问题**：录入弹窗的 `Connections { target: AppCore.subsys; onFaceEnrollDone ... }` 缩进在 Column 的 Btn 之后（191-204 行的兄弟位置），视觉上是"Column 的孙子"，实际挂在 enrollDlg 作用域。功能正常，但结构误导，改动时极易被整体挪错层级（挪进 Column 内非 Item 上下文会报错或静默失效）。
- **优化方向**：移到弹窗根作用域（与 property 声明同级）并统一缩进。
- **预期收益**：消除结构歧义，降低后续误改风险。

---

## 三、UI/UX 与视觉一致性

### T5-18 ｜UI 一致性 ｜ P2
- **位置**：`MechChar.qml:23-47/50-53/129-133`、`SystemCheck.qml:78-80/119-122`、`Infrared.qml:28-32/53-74`（裸 `Rectangle { radius: 10; color: Theme.surface; border.color: Theme.line }`）对照其余页面统一用 `Card`（Panel，rCard=8）
- **问题**：三页绕过 Card/Panel 体系手写卡片：圆角 10 vs 全站 8、描边/底色手抄 Theme 键、无顶缘高光——与 Card 渲染结果存在可见差异（尤其顶缘那 1px 青色高光）。设计令牌"rCard/rBtn 全仓在用"的注释（main.cpp）与实况不符。
- **优化方向**：MechChar/SystemCheck 改用 Card（Layout 高度写法不变）；Infrared 随 T5-05 处置。若确需 10px 圆角档位，在 Theme 登记 rPanel 并让 Card 支持档位参数。
- **预期收益**：卡片体系唯一权威，改令牌全站生效；视觉分档不再两套并存。

### T5-19 ｜UI 一致性 ｜ P2
- **位置**：`Btn.qml:74`（`Qt.rgba(0.208, 0.784, 0.961, 0.55)` = primary #35C8F5）、`Panel.qml:29`（同色 0.16 顶光）、`EnvMonitor.qml:155/157`（`Qt.rgba(0.243, 0.863, 0.506, ...)` = ok #3EDC81）、`TempMonitor.qml:223/252`（primary/ok 两处 Canvas 填充）
- **问题**：主题色的 RGB 数值副本散落 5 处以上，全部绕过 Theme 表。main.cpp Theme 注释明确"改配色只改这张表"，但这些副本改表不会跟（换 primary/ok 色值时按钮描边、面板顶光、加热卡底色、历史图填充会保持旧色）。Chip.qml:17-24 已示范正确写法（`Qt.rgba(Theme.ok.r, Theme.ok.g, Theme.ok.b, alpha)`）。
- **优化方向**：全部改用 Theme 派生写法（QML 侧 `Qt.rgba(Theme.primary.r, ...)`；Canvas 里 `"" + Theme.primary` 或先取成 property）；顺带在 Theme 表加 primary/ok 的半透明档位键（如 primaryAlpha16）供 Panel 顶光这类高频用途。
- **预期收益**：换主题色一次生效全站；消除"改了表还有 5 处不跟"的隐性漂移源。

### T5-20 ｜UI 一致性 ｜ P2（与 T5-15 合并实施更优）
- **位置**：`PartialDischarge.qml:18-45 + 124-167`、`ArcProtect.qml:18-35 + 85-125`、`SmokeMonitor.qml:18-45 + 98-143`
- **问题**：三页各自维护一套 `property var buf` + 5s Timer + 40 点滚动窗口 + 同构 Canvas onPaint（清屏 → 网格 4 分 → 阈值虚线 setLineDash([7,5]) → 折线）+ "采样中"占位文案。代码逐行相似度 ~80%，采样点数/最大值策略各有微差（局放还多了基线偏移 `(threshold - 40)` 特殊逻辑）。改采样节奏、改配色、加坐标轴都要三处同步。
- **优化方向**：抽 `TrendStrip` 组件：入参（当前值 / 阈值 / online / interval / 样本上限 / 颜色），内部自持 Timer（visible 门控）与 Canvas；局放的基线偏移做成可选属性。
- **预期收益**：三页一处修三处生效；趋势交互（将来加缩放/暂停）有唯一落点；净减约 150 行重复。

### T5-21 ｜UI/可读性 ｜ P3
- **位置**：`GaugeRing.qml:136`（多字符单位 10px）、`EventAuditCard.qml:85-90`（10px 且 `visible: false` 恒不显示的 CSV 说明文字）
- **问题**：GaugeRing 多字符单位（%RH）10px 是全站最小字号，7 寸屏 1 米外不可读（ParamSettings 文件头的实测方法学表明 12px 常规都只有 3.9:1，10px 更低）；EventAuditCard 那段是**死文字**（visible 永假，信息从未到达用户，"CSV 带 BOM Excel 不乱码"是有价值的运维提示）。
- **优化方向**：单位字号升 11~12px；死文字要么删除要么挪到导出按钮旁的 12px 常显提示（信息有用，不该埋）。
- **预期收益**：最小可读字号下限统一；有用的导出提示真正被看见。

### T5-22 ｜UI 一致性 ｜ P3
- **位置**：`main.qml:602`（toast z:200）、`main.qml:633`（faceAuth z:100）、`main.qml:560`（熄屏 z:999）、`main.qml:686/697`（键盘吸收层 1999999 / 键盘 2000000）
- **问题**：弹层层级用 5 个量级跳跃的魔法数字表达（100→200→999→1999999→2000000），层级契约（toast 应在弹窗上/下？键盘永远最高？）只存在于数字大小里，无命名无注释表。将来加新浮层只能再发明一个更大的数。
- **优化方向**：main.qml 顶部建 `readonly property int zLayer` 序列表（keyboard/absorb/blank/toast/dialog 命名档位），各处引用。
- **预期收益**：层级关系可读可评审；新增浮层不再数字攀比。

### T5-23 ｜UI 一致性 ｜ P3
- **位置**：`Chip.qml:8`（tone: "ok | bad | warn | neutral"）对照 `EnvMonitor.qml:42-46`（roomTone 返回 "bad"/"ok"/"neutral" 字符串）及各页散写的 tone 字面量
- **问题**：语义色 tone 用字符串约定在组件与页面函数间传递，拼错（如 "oK"/"warning"）不报错、静默落入 neutral 分支，状态显示退化为灰色而无任何警告。
- **优化方向**：tone 字面量集中为共享常量（如 ToneJs 单例或 QtObject），页面函数返回该常量；或在 Chip 的 tone setter 里对未知值 console.warn。
- **预期收益**：状态色配置错误从"静默灰"变成可发现。

### T5-24 ｜UI/视觉 ｜ P3
- **位置**：`PrimaryDiagram.qml:41-47`（inkWire #7EB6DE / sigOn #B3261E / sigOff #106B34 / sigUnk #8A9AA8 / inkLabel / inkValue 共 7 色）
- **问题**：一次图图纸配色整页硬编码。白图纸卡的独立配色是**有意的**（GB 单线图惯例、配电红合绿分语义，注释充分），不算 bug；但这些色值游离在 Theme 治理之外，与其他页的语义色（Theme.danger/ok）各表——图上"红=合"与界面"红=告警"语义不同却都叫红，将来有人统一改色时极易误伤。
- **优化方向**：图纸色登记为 Theme 子键（Theme.diagramWire / diagramOn / diagramOff / diagramUnk），命名上与状态色明确区隔；或至少在 Theme 表注释区声明"一次图配色独立，勿与状态色合并"。
- **预期收益**：配色治理边界清晰，防止未来的"好心统一"破坏图纸语义。

---

## 四、代码质量

### T5-25 ｜质量 ｜ P3
- **位置**：`TempMonitor.qml:212-231`（dayCanvas onPaint）与 `TempMonitor.qml:241-260`（monCanvas onPaint）
- **问题**：日/月两个历史 Canvas 的 onPaint 逐行同构（求极值 → pad 15% → X/Y 映射 → 面积填充 → 均值线），仅填充色（primary vs ok）与数据源不同。约 50 行 ×2 份。
- **优化方向**：抽公共 paintHistory(ctx, d, fillColor, lineColor) 函数或并入 T5-20 的趋势组件。
- **预期收益**：减重复；改图表样式（如加点标记）一处生效。

### T5-26 ｜质量/性能 ｜ P3
- **位置**：`DataHome.qml:111-123`（无线测温卡：Text 内联 `readonly property var s: page.tempStats()`、Rectangle color 绑 `page.tempStats().off`、Text 又绑 `s`）
- **问题**：tempStats()（O(12) 循环）在同一刷新周期被求值 3 次以上（两处内联属性 + 一处直接调用绑定）。数值若在两次求值间变化，卡上 dot 与文字会短暂不一致。
- **优化方向**：页面级声明一处 `readonly property var tempS: tempStats()`，三处绑定引用它。
- **预期收益**：每刷新少 2 次遍历；dot/文字/数字永远同帧一致。

### T5-27 ｜质量 ｜ P3
- **位置**：`FileManager.qml:212`（`property var data: ({ ok: false, frames: [], count: 0, stepSec: 5 })`）
- **问题**：在 Dialog 根上自定义名为 `data` 的属性——`data` 是 QML 的 default property 保留语义（所有 children 走 data 挂载），在弹窗对象上再定义同名 var 虽然当前可用，但语义碰撞极易在后续维护中造成误解（读代码的人分不清 previewDlg.data 是"子项列表"还是"负载"）。
- **优化方向**：改名 payload / frameData。
- **预期收益**：消除保留字歧义。

### T5-28 ｜质量 ｜ P3
- **位置**：`DialogCard.qml:73-74`（height = header + contentItem.implicitHeight + footer + padding 手动求和）
- **问题**：高度公式依赖 contentItem 是能报 implicitHeight 的布局（ColumnLayout/Column）。若调用方传普通 Item（implicitHeight 0），弹窗高度塌陷到 header+footer，且无任何警告——这类误用属于"看代码不报错、上屏才炸"。
- **优化方向**：打开时对 contentItem.implicitHeight===0 的情况 console.warn（调试期暴露）；文档注释已在文件头但可在运行时再兜一道。
- **预期收益**：误用早失败，避免上屏排查。

### T5-29 ｜质量 ｜ P3
- **位置**：`SystemHome.qml:30/44/62/84/106/129/143/157`（8 张宫格卡 MouseArea）、`DataHome.qml:67/101/136/177/213`（5 张专题卡）
- **问题**：13 处整卡点击的 MouseArea 无按压反馈（对比 Btn 有 pressed 变色、BottomNav 有 containsPress 联动）。触摸屏上"点到了吗"只能靠页面切换成功与否倒推，点空白响应慢时体验发懵。卡片点击是全站最高频的导航动作。
- **优化方向**：抽 TappableCard（Card + MouseArea + pressed 时叠 Theme.bandPress 一层），13 处替换。
- **预期收益**：全站卡片获得一致的按压确认感（与按钮/页签反馈语言对齐）。

### T5-30 ｜质量/健壮性 ｜ P3
- **位置**：`main.qml:64-85`（sectionUrl 字典）+ `main.qml:221-222`（未命中回退 PrimaryDiagram，无 warn）；`DataSubNav.qml:14-19`（sectionOf 字符串映射）；各页 `AppCore.requestOpenSection("中文串")` 调用约 30 处
- **问题**：导航寻址全靠中文字符串字面量，section 名拼错（"局放" vs "局放监测"）的结果是**静默跳回一次图**——无告警、无日志，排查只能全仓 grep。
- **优化方向**：section 名集中为共享常量对象（一处定义、各页引用）；goTo 未命中时 console.warn(section)；DataSubNav 的映射改用常量。
- **预期收益**：导航路由拼错从"静默回首页"变成启动期/点击期可发现的警告。

### T5-31 ｜质量 ｜ P3
- **位置**：`EventAuditCard.qml:85-90`（恒 visible:false 的说明 Label）
- **问题**：一段写完就从未启用的 UI 文案（见 T5-21 后半）。属死代码。
- **优化方向**：删除或启用（二选一，随 T5-21 一并处理）。
- **预期收益**：死代码归零。

### T5-32 ｜质量 ｜ P3
- **位置**：`ParamSettings.qml:44-55`（refillInputs 递归 children 扫描 fieldKey）与 `DialogCard.qml:82-95`（focusFirstInput 递归扫描 echoMode）
- **问题**：两处"运行时遍历对象树找控件"的同构模式：不声明依赖、不可静态检查，控件层级调整（比如 Input 外包一层 Loader/Item）即静默失效。
- **优化方向**：短期在两处函数注释标注"层级敏感"；长期随 T5-03 草稿事务下沉时改为显式注册（页面维护 key→控件 id 映射，声明式引用）。
- **预期收益**：回填/聚焦逻辑对布局重构免疫。

---

## 五、性能

### T5-33 ｜性能/内存 ｜ P2
- **位置**：`Icon.qml:25-216`（每个图标一个 Canvas）+ 全站引用（BottomNav 5、DataHome 6+、SystemHome 8、PageHeader/EmptyState/各卡片 chevron 等，常驻合计约 60~80 个实例，列表页随条目翻倍）
- **问题**：图标方案（Canvas 手绘，规避字体图标缺字与 QtQuick.Shapes 依赖）选型有充分理由且 onPaint 仅属性变化触发，但**实例基数 × Canvas 纹理**在 software 后端下不便宜：每个 Canvas 独立光栅化缓冲；BottomNav 切换 Tab 使 5 个图标因 fg 色变化全部重绘；EventLog/FileManager 列表滚动时每行 chevron 也要独立光栅。当前帧率可接受（未报卡顿），但它是常驻内存与切帧成本中最大的"结构性税"。
- **优化方向**：为常用 24×24 图标建"按 (name,color,size) 缓存"的图片表（首次 Canvas 渲染后 cache成 Image 供同参数实例复用），或用 QPainter 预生成 QImage 注册为 image provider；列表内图标优先复用缓存实例。
- **预期收益**：常驻纹理数与切 Tab/滚动重绘成本显著下降；software 渲染帧预算宽松（键盘整屏重绘、视频页并行时受益）。

### T5-34 ｜性能 ｜ P3
- **位置**：`main.qml:128`（idleSec Timer `running: true` 恒跑）
- **问题**：熄屏计时器在 blanked 之后仍每秒 +1（计数值已无意义，唤醒由 MouseArea/人体感应置零触发）。熄屏后想 CPU 归零，这 1Hz 还在醒着。同文件顶栏时钟 Timer（330 行）属于"顶栏常显"的合理常跑。
- **优化方向**：blanked 为真时暂停该 Timer（唤醒事件里 restart + 清零）。
- **预期收益**：熄屏态消除最后两个周期性唤醒源之一，利于柜面低功耗形象（另一个是时钟 Timer，属有意保留）。

### T5-35 ｜性能 ｜ P3
- **位置**：`PrimaryDiagram.qml:125-139`（onPaint 先全量画 32px 网格）对照 `86-90`（页底另有 grid_40 平铺）
- **问题**：Canvas 每次重绘（含数据变化触发的 onPrimaryDiagramChanged）都重新画整个白卡图纸网格，而网格与器件数据无关。数据每变一次，网格部分纯属重复劳动（software 后端逐线 stroke）。
- **优化方向**：网格预渲染为小图平铺（与页底同法），或把网格与器件拆两层 Canvas（网格层只在尺寸变化时重画）。
- **预期收益**：状态刷新重绘开销约减半；一次图是总览首页，刷新频率不低。

---

## 六、真机适配（eglfs / 触摸 / VNC）

### T5-36 ｜真机/稳定性 ｜ P2
- **位置**：`main.qml:709-717`（Component.onCompleted 里把 `Overlay.overlay.parent` 改挂 canvas 并 anchors.fill）
- **问题**：为修"竖装屏弹窗横置"（12-04）把 overlay 整体搬进 canvas。该写法依赖 QQuickOverlay 的内部行为（overlay 的 parent 重新分配不被框架复位），在 Qt 5.15.13 实测稳定，但这不是公开契约：Qt 升级（或某天某页在 onCompleted 之前创建 Popup 触发 overlay 懒初始化顺序变化）可能复位 parent，全部弹窗重新横置且无告警。当前没有自动化用例锁这个行为。
- **优化方向**：在 tests/截图验收集里加一条"rotate 模式下弹窗/软键盘截图与基准一致"的自动比对（DDCJ_SHOT_DIR 驱动已有弹窗截图通道，shotDialogList 就是为此建的，成本低）；升级 Qt 时该用例是第一道闸。
- **预期收益**：把"修过的坑"变成"被测试钉死的坑"，防升级回归。

### T5-37 ｜真机 ｜ P3
- **位置**：`main.qml:43-54` + `main.cpp:239-240`（screenAvailW/H 启动快照 + minimum/maximum 锁死）
- **问题**：窗口尺寸启动算一次后锁死（注释：防 resize 请求风暴），运行期不响应屏幕变化。eglfs 单屏产品场景无影响；但 VNC 客户端换分辨率、WSLg 拖窗口到不同 DPI 屏时布局不跟随，需重启进程。属已声明的权衡，列为低优先级记录。
- **优化方向**：为调试场景加环境变量（如 DDCJ_UI_FORCE_W/H 或"允许 resize"开关），产品路径保持锁死。
- **预期收益**：开发/演示少一次重启，产品行为不变。

---

## 七、信号连接与属性绑定专项

### T5-38 ｜绑定健壮性 ｜ P2
- **位置**：`VideoPage.qml:49-52`、`ParamSettings.qml:141-144/269-272/288-289`、`DeviceStatus.qml:237-242`（五处同构 `Connections { onXxxChanged: 控件.currentIndex/checked = 模型值 }` 命令式回写）
- **问题**：为规避"用户交互撕绑定"（QML 经典坑，注释记录充分），全站采用"初值命令式 + Connections 回写"样板 ×5 处。每处手写完整且正确，但这是同一模式的五份拷贝；第六个类似控件出现时，漏写回写 Connections 的后果是"假状态"（界面显示与板端脱钩）——DeviceStatus.qml:231-233 注释描述过这种事故。
- **优化方向**：抽 BoundSelect / BoundToggle 组件（内部持 Connections 回写，对外只暴露 model + 属性名），五处替换；ParamSettings 的三处可随 T5-03 草稿下沉一并消灭。
- **预期收益**：样板减五份；"假状态"这类高危回归的结构性根因消除。

### T5-39 ｜绑定/口径待核 ｜ P3
- **位置**：`DataHome.qml:153-162`（局放卡状态行 `pd.some(c.level>=2) ? "存在告警通道" : "三通道正常"`）
- **问题**：顶栏告警聚合对 sim 局放数据有明确排除（main.qml:111-113 `pd[j].sim !== true` 才进告警），但数据页局放卡的状态行不区分 sim：若 pdPresent 为真且通道为出厂示例数据（sim=true），卡上显示"三通道正常"——与"没有的东西不能显示成有"的口径存在张力。是否成立取决于 C++ 侧 pdPresent 与 sim 数据的同时性（QML 层无法判定），列为**待核实**项而非定论。
- **优化方向**：核实 C++ 侧 pdChannels 含 sim 通道时 pdPresent 的取值；若可能同时为真，状态行对 sim 通道显示"示例数据"或排除后计算（与顶栏同规则）。
- **预期收益**：三处 sim 口径（顶栏/数据卡/明细页）完全一致，出厂态不出现"示例数据被算成正常"。

---

## 八、熄屏与键盘联动的边界（专项核对记录）

| 检查点 | 结论 |
|---|---|
| 换页时键盘收起 | ✓ `pageHost.show()` 首行 `KeyPad.detach()`（main.qml:509） |
| 弹窗关闭时键盘收起 | ✓ DialogCard `onAboutToHide: KeyPad.detach()`（74 行）、FaceLibrary enrollDlg 同（122 行） |
| 键盘弹出时弹窗避让 | ✓ bottomMargin 参与居中计算（DialogCard:72、FaceLibrary:120） |
| 键盘弹出时关闭误触 | ✓ closePolicy 切换（DialogCard:55-56） |
| 面板外点击穿透 | ✓ 吸收层已修（main.qml:683-689，12-09） |
| **熄屏时键盘收起** | **✗ T5-12** |
| 绑定目标销毁自动松手 | ✓ KeyPad._guard onDestroyed（KeyPad.qml:93-97） |

---

## 九、达标项清单（审计确认为良好实践，不计入问题数）

1. **如实标注体系完整**：视频测试画面角标（VideoPage:132-154）、文件"测试画面"标（FileManager:135-141，且 path 与 sim 语义分离注释清晰）、事件"示例"标（EventLog:138-147）、局放/机械/弧光按外设显隐、DeviceStatus 未接显示 "--"——"没有的东西不能显示成有"已贯彻到绑定层。
2. **业务/视图分离纪律**：重逻辑（Modbus/录像/AI/文件）零 QML 落地；QML 内最重的计算仅是列表筛选与聚合展示。
3. **Timer 全部 visible 门控**：三趋势页、SystemCheck、Infrared、EventLog 三卡（active 传入）——常驻模式下后台定时器不空转（除 T5-34 的 idle 秒表）。
4. **绑定环治理**：PageBase 的命令式 contentHeight/applyFill、EventLog 拆卡迁移注释——2026-11-20 段错误的教训已结构化消化。
5. **触摸目标**：Btn 52px 下限（含仰角场景论证）、SegChips/Tabs/列表行 44px+、底栏 80px 整块——全站达标。
6. **软键盘设计**：validator 驱动盘型切换、`press()` 的 QML IntValidator 不可调坑规避、insert→text 赋值策略——工程细节扎实。
7. **Canvas 按需重绘 + 行为克制**：软件渲染约束下的动画纪律（只颜色插值、显式 bool 控制 visible）。
8. **PageBase 统一滚动骨架**：14 页滚动口径一处维护。
9. **弹窗几何口径统一**：anchors.centerIn（DialogCard:62-71 的根因记录是全项目最有价值的一页注释）。
10. **Events/Files 列表按筛选实例化**（visibleEvents/visibleFiles）：避免全量 delegate。
11. **告警聚合排除 sim 局放**（main.qml:111-113）。
12. **人脸/密码双路径认证**（口径：authMethod 带入审计留痕）。

---

## 十、统计

| 维度 | P0 | P1 | P2 | P3 | 小计 |
|---|---|---|---|---|---|
| 架构与职责 | 0 | 1（T5-01 归此列） | 4 | 5 | 10 |
| 功能/交互 | 0 | 1 | 3 | 4 | 8 |
| UI/UX 一致性 | 0 | 0 | 2 | 4 | 6 |
| 代码质量 | 0 | 0 | 0 | 7 | 7 |
| 性能 | 0 | 0 | 1 | 2 | 3 |
| 真机适配 | 0 | 0 | 1 | 1 | 2 |
| 绑定/信号 | 0 | 0 | 1 | 1 | 2 |
| **合计** | **0** | **2** | **12** | **24** | **38** |

> 注：T5-01 计入"架构与职责"行；达标项 12 条不计入。

**优先级 Top 6（建议修复顺序）**：
1. T5-01（P1）认证密码路径无锁定/防爆破
2. T5-02（P1）FileManager 录像文案指向不存在的入口
3. T5-11（P2）人脸通过后 0.8s 自动执行高危操作
4. T5-12（P2）熄屏不收软键盘
5. T5-04（P2）常驻页不可见时绑定仍全量求值
6. T5-19（P2）主题色硬编码副本 5 处（改动最小、防漂移收益直接）

---

## 附：审计覆盖清单（49/49）

- 根：main.qml（718）· BottomNav.qml（83）· FaceAuthDialog.qml（243）
- components 26：Btn(110) Card(6) Chip(49) DataSubNav(38) DialogCard(181) EmptyState(62) GaugeRing(149) Icon(217) Input(50) KeyPad(155) Kpi(65) MetalBand(37) PageBase(95) PageHeader(63) Panel(31) RecordsNav(13) SegChips(53) Select(104) SoftKeyboard(127) StatusBit(46) StatusDot(27) StatusPill(53) Stepper(64) Tabs(39) Toggle(56) CameraPreview(135)
- pages 22：PrimaryDiagram(329) DataHome(252) EnvMonitor(172) TempMonitor(282) PartialDischarge(185) ArcProtect(143) SmokeMonitor(162) MechChar(175) TrendPage(178) VideoPage(216) EventLog(199) EventAuditCard(132) EventTraceCard(168) EventBoardRecordsCard(152) FileManager(388) SystemHome(167) ParamSettings(412) DeviceStatus(293) SecurityOps(159) FaceLibrary(237) SystemCheck(181) Infrared(93，经 grep 证实为不可达页面，见 T5-05)

辅助证据源：main.cpp（Theme 表/screenAvail/uiRotateDeg/qmlRegisterSingletonType）、qml.qrc（资源清单）、README.md §一（页面口径）。所有行号均来自实际读取的文件内容。