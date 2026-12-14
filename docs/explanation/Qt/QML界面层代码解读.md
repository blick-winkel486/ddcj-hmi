# QML 界面层代码解读（功能梳理版）

> **2026-11-27 界面重构说明**：本文写于重构前（21 个 QML / 4006 行 / 14 页），**正文按该基线阅读**。当前为 **53 个 QML / 8159 行 / 18 页 / 5 个一级 Tab**（统计时点 2026-12-09 实测：`main.qml` 737 行、18 个 `pageUrls`；`buildMenu` 与右侧 Drawer 已删除，新增 `DataHome` / `SystemHome` / `SecurityOps` / `SmokeMonitor` / `TrendPage`）；当前结构见 §0.10。导航与入口以 `docs/reference/触摸界面_功能与接口说明.md` §0.2 为准。

覆盖 `qt-app/src/qml/` 全部 **21 个 .qml 文件、4006 行**：骨架 1 + 底栏 1 + 认证弹层 1 + 通用组件 4 + 页面 14。

> **这一版怎么读**
> 1. 每个代码段先讲**它干什么**（功能），再讲**怎么实现**（关键手法），最后讲**数据/界面的流向**（值从哪来、点一下之后发生什么）。
> 2. 语法只在第一次卡住理解时解释一句，不逐记号拆。要查写法看附录 A。
> 3. 先读第零部分的架构，再看具体文件；否则每页都像"一堆控件的堆叠"。

## 目录

- [结构地图](#toc-1)
- [0.1 QML 层负责什么、不负责什么](#toc-2)
- [0.2 五层结构](#toc-3)
- [0.3 页面宿主：为什么是 14 个常驻 Loader](#toc-4)
- [0.4 三条数据流](#toc-5)
- [0.5 导航：一个字符串串起三处](#toc-6)
- [0.6 危险操作：认证与执行分离](#toc-7)
- [0.7 显示适配：一套 600×1024 画布](#toc-8)
- [0.8 六个取舍与代价](#toc-9)
- [0.9 四个架构风险](#toc-10)
- [0.10 文件一览（统计时点 2026-12-09：53 个 QML / 8159 行）](#toc-11)
- [1.1 窗口与尺寸（25–43 行）](#toc-12)
- [1.2 菜单构建（46–56 行）](#toc-13)
- [1.3 熄屏计时（59–62 行）](#toc-14)
- [1.4 统一导航（71–102 行）](#toc-15)
- [1.5 画布缩放（104–113 行）](#toc-16)
- [1.6 顶栏（115–142 行）](#toc-17)
- [1.7 页面宿主（150–212 行）——全文件最关键](#toc-18)
- [1.8 底栏挂载与熄屏遮罩（214–234 行）](#toc-19)
- [1.9 抽屉菜单（238–256 行）](#toc-20)
- [1.10 提示条（261–304 行）](#toc-21)
- [1.11 认证挂载与三组接线（307–343 行）](#toc-22)
- [1.12 一次点击与一次写操作的完整链路](#toc-23)
- [3.1 对外契约](#toc-24)
- [3.2 打开、关闭与复位（`onOpened / onClosed / reset`）](#toc-25)
- [3.3 扫描循环（600 ms 一帧，20 帧熔断）](#toc-26)
- [3.4 结果处理（`applyResult`）](#toc-27)
- [3.5 画面区（12-09 起：`AiCameraView` C++ 直画帧）](#toc-28)
- [3.6 密码态与按钮](#toc-29)
- [3.7 状态机](#toc-30)
- [4.1 `PageHeader.qml`（22 行）](#toc-31)
- [4.2 `StatusDot.qml`（26 行）](#toc-32)
- [4.3 `StatusPill.qml`（33 行）](#toc-33)
- [4.4 `StatusBit.qml`（32 行）](#toc-34)
- [5.1 标准结构](#toc-35)
- [5.2 取数三种套路](#toc-36)
- [5.3 布局四条硬规则](#toc-37)
- [5.4 页面定时器与弹窗](#toc-38)
- [5.5 页面与全局的分工](#toc-39)
- [6.1 一次系统图 `PrimaryDiagram.qml`（249 行）](#toc-40)
- [6.2 装置状态 `DeviceStatus.qml`（274 行）](#toc-41)
- [6.3 在线测温 `TempMonitor.qml`（297 行）](#toc-42)
- [6.4 环境监控 `EnvMonitor.qml`（76 行）](#toc-43)
- [6.5 视频监控 `VideoPage.qml`（219 行）](#toc-44)
- [7.1 局放监测 `PartialDischarge.qml`（108 行）](#toc-45)
- [7.2 机械特性 `MechChar.qml`（167 行）](#toc-46)
- [7.3 红外测温 `Infrared.qml`（107 行）](#toc-47)
- [7.4 弧光保护 `ArcProtect.qml`（108 行）](#toc-48)
- [7.5 事件记录 `EventLog.qml`（546 行）](#toc-49)
- [7.6 功能设置 `ParamSettings.qml`（315 行）](#toc-50)
- [7.7 人脸库 `FaceLibrary.qml`（158 行）](#toc-51)
- [7.8 文件管理 `FileManager.qml`（405 行）](#toc-52)
- [7.9 运行自检 `SystemCheck.qml`（212 行）](#toc-53)
- [8.1 状态怎么到界面](#toc-54)
- [8.2 写操作怎么闭环](#toc-55)
- [8.3 定时器总表](#toc-56)
- [8.4 导航与界面切换](#toc-57)
- [8.5 认证链（再述关键点）](#toc-58)
- [8.6 异步三处与"结果过期"](#toc-59)
- [8.7 "不造假"的八处](#toc-60)
- [8.8 性能注意五点](#toc-61)
- [9.1 常见改动落点](#toc-62)
- [9.2 遗留问题（10 条）](#toc-63)
- [B.1 `AppCore`](#toc-64)
- [B.2 `SwitchBoardModel`（`AppCore.model`）](#toc-65)
- [B.3 `SubsystemModel`（`AppCore.subsys`）](#toc-66)
- [B.4 其余四个子对象](#toc-67)
- [B.5 `VideoView`（`import DDCJ.Video 1.0`）](#toc-68)
- [B.6 全局量与 `Theme`](#toc-69)
- [C.1 `deviceStatus`（`AppCore.model.deviceStatus`）](#toc-70)
- [C.2 `control`（`AppCore.model.control`）](#toc-71)
- [C.3 `primaryDiagram`](#toc-72)
- [C.4 `tempPoints[i]`](#toc-73)
- [C.5 `envSensors[i]`](#toc-74)
- [C.6 `pdChannels[i]`](#toc-75)
- [C.7 `mechRecords[i]`](#toc-76)
- [C.8 `arcData`](#toc-77)
- [C.9 `videoChannels[i]`](#toc-78)
- [C.10 `events[i]`](#toc-79)
- [C.11 `fileList[i]`](#toc-80)
- [C.12 `faceLib[i]`](#toc-81)
- [C.13 `settings`](#toc-82)
- [C.14 `recordBlockInfo(which)`](#toc-83)
- [C.15 `selfCheck()`](#toc-84)
- [C.16 `auditStats()`](#toc-85)
- [C.17 `opTraces(n)[i]`](#toc-86)
- [C.18 人脸结果](#toc-87)
- [C.19 `previewReady(name, data)`](#toc-88)

---

<a id="toc-1"></a>
## 结构地图

| 读什么 | 在哪 | 内容 |
|---|---|---|
| 整套界面怎么组织 | 第零部分 | 五层结构、页面宿主、三条数据流、导航、认证、缩放、取舍 |
| 窗口骨架 | 第一部分 | `main.qml` 的 11 个功能区：尺寸、菜单、熄屏、导航、宿主、顶栏、抽屉、提示条、认证 |
| 底栏 / 认证 | 第二、三部分 | `BottomNav`、`FaceAuthDialog` |
| 小组件 | 第四部分 | 页头、在线点、继电器胶囊、开关位 |
| 新页面怎么读 | 第五部分 | 18 页共用的骨架与取数套路 |
| 一级页 | 第六部分 | 一次图、装置状态、测温、环境、视频 |
| 二级页 | 第七部分 | 局放、机械特性、红外、弧光、事件、设置、人脸、文件、自检 |
| 跨页机制 | 第八部分 | 数据流、定时器、写闭环、异步、诚实显示、性能 |
| 改动与遗留 | 第九部分 | 改什么改哪里 + 10 条待办 |
| 速查 | 附录 A~E | 写法、接口全表、字段字典、文件清单、术语 |

---

# 第零部分 整体架构：这套界面是怎么搭起来的

<a id="toc-2"></a>
## 0.1 QML 层负责什么、不负责什么

一句话：**QML 只做"看见"和"点得着"，不做"算"和"记"。**

| 事情 | 谁做 | 原因 |
|---|---|---|
| 画界面、排版、动画 | QML | 本职 |
| 轮询 Modbus、组帧、CRC、回读 | C++ `ModbusManager` + `SwitchBoardModel` | 时序敏感；要保证"一帧一事务" |
| 审计、录像、导出、人脸比对 | C++ | 要落盘、跨页共享、能被自检页查到 |
| 状态判断（越限/失联/三态） | 以 C++ 为准，QML 只做显示兜底 | 阈值存主板，QML 再算会出现"屏告警、主板不告警"的分裂 |
| 导航、弹层、输入校验 | QML | 纯交互 |

直接结果：**QML 里没有"业务真相"**。页面上的每个数字都能在附录 C 追到 C++ 的键，再追到点表寄存器。改业务规则改 C++，不改 QML。

本项目刻意没做的事：不在 QML 里判"温度是否告警"。阈值 0x002x 区可现场改，屏再算一遍就会和主板打架。

<a id="toc-3"></a>
## 0.2 五层结构

```text
① 窗口层  main.qml
   画布缩放 / 顶栏 / 底栏 / 抽屉 / 熄屏 / 提示条 / 认证挂载
② 宿主层  pageHost：14 个常驻 Loader + 可见性切换
   只负责"哪个页面在台前"
③ 页面层  pages/*.qml（14 个 Page）
   每页自己：取数 → 渲染 → 交互 → 调 C++
④ 组件层  components/*.qml + BottomNav + FaceAuthDialog
   只抽了 4 个真正复用的零件；弹层是独立交互单元
⑤ 契约层  AppCore / Theme / screenAvail* / DDCJ.Video
   C++ 注入的全局入口，QML 只能通过这些名字访问后端
```

**为什么只抽 4 个组件**：`PageHeader`、`StatusDot`、`StatusPill`、`StatusBit` 是"到处一样、且长得完全一致"的零件。卡片、标签、按钮排布在各页有细微差别，硬抽会引入一堆参数，反而难改。代价是样式分散（§0.8）。

<a id="toc-4"></a>
## 0.3 页面宿主：为什么是 14 个常驻 Loader

全篇最重要的架构决定。

| 方案 | 实测表现 | 结论 |
|---|---|---|
| `StackView` 压栈切页 | 每次切换阻塞 51 ms（环境）/171（装置）/237（视频）/328（测温），滚动位置被重置 | 淘汰 |
| 每次新建页面 | 更慢，还丢页面内状态 | 淘汰 |
| **14 个 Loader 常驻，切页只改 `visible`** | 切页接近 0 ms；滚动、选中、输入天然保留 | **采用** |

配套四个措施：

1. **内存**：18 页常驻，单页都轻（当前最大 412 行，12-09 实测），可接受。
2. **后台开销**：常驻页的定时器会一直跑 → 统一 `running: page.visible`（§8.3）。
3. **启动时间**：首屏只建 1 页，其余每 400 ms 建一个。
4. **`Loader` 的坑**：运行期改 `source` 实测无效（第一次之后不再加载），所以懒加载只能用 `active: wanted` 控"建/不建"；`show()` 只改 `visible`，不碰 `source`。

一句话：**用内存换切页手感**，再用"预建 + 定时器绑可见"把代价压回去。

<a id="toc-5"></a>
## 0.4 三条数据流

| 流向 | 机制 | 例子 | 发起方 |
|---|---|---|---|
| C++ → QML（状态） | `Q_PROPERTY` + `NOTIFY` + 绑定 | `deviceStatus`、`tempPoints`、`settings` | 轮询/回执 |
| QML → C++（命令） | `slot` / `Q_INVOKABLE` | `setManualOutput`、`exportFile`、`syncTimeToBoard` | 用户点击 |
| C++ → QML（一次性结果） | 信号 + `Connections` | `controlFeedback`、`faceRecognizeDone`、`previewReady` | 异步完成 |

**状态是"整块 map 每秒替换"**：C++ 每轮询一次就 `emit deviceStatusChanged()`，`st` 换成新 map，所有 `st.xxx` 绑定整体重算。C++ 侧简单（30 个字段不用各写一个 NOTIFY），代价是页面级重算（12 点无感，上千点要改）。

**一次性结果必须走信号**：认证结果、抽帧结果、导出提示没有"当前值"语义；用属性存最后一次结果，页面重建后会看到旧结果。

<a id="toc-6"></a>
## 0.5 导航：一个字符串串起三处

```text
底部 Tab ─┐
菜单项   ─┼→ goTo(section) → 关抽屉 / 设标题 / 复位熄屏 / 同步底栏高亮
页面内跳转 ─┘                → 查 urlMap → pageHost.show(url) → 切 visible
C++ 下发（0x0127）──────────┘
```

为什么用字符串：C++ 可以直接下发中文段名，新增页面只加表项。代价：`main.tabs`、`BottomNav` 的内联数组、`urlMap` 三处必须同名，写错不报错、点了没反应（§9.2 #8）。

现状：`urlMap` 14 项，菜单 9 项 + 5 个 Tab；"红外测温"在表里但不在菜单（§9.2 #6）。

<a id="toc-7"></a>
## 0.6 危险操作：认证与执行分离

```text
页面按钮 → AppCore.requestFaceAuth("操作名","动作码")   ← QML 发射信号
  → main.qml 打开 FaceAuthDialog
      人脸：600 ms 采帧 → 1:N 比对；或密码 verifyPassword()
        → accepted()
          → AppCore.executeAuth("动作码", "face"/"password")
            → SwitchBoardModel 槽 → 组帧 → 回执 → 回读 → 审计
```

三个要点：

1. **页面拿不到执行权**：只能请求认证，不能直接 `setNoClose(true)`。QML 层没有绕过路径。
2. **动作码是唯一凭据**：`executeAuth` 只认 `remoteTrip / noClose_on / noClose_off / listing_on / listing_off / selfcheck`。
3. **认证方式进审计**：事后能分清"刷脸过的"和"密码过的"。

弹层放 `main.qml` 而不是每页一个：它是全屏模态、要盖住底栏，放页内会被裁掉。

<a id="toc-8"></a>
## 0.7 显示适配：一套 600×1024 画布

```text
真实屏幕 → ApplicationWindow → Item canvas（固定 600×1024）
   scale = min(窗口宽/600, 窗口高/1024)，居中
```

所有页面只写一套坐标，换屏不改页面。代价是比例不一致时留边；项目屏 1024×600（1.706）与 600×1024（1.707）几乎一致，可忽略。不做响应式多套：型号固定、现场无法验证第二套。

<a id="toc-9"></a>
## 0.8 六个取舍与代价

| # | 选择 | 好处 | 代价 | 何时该改 |
|---|---|---|---|---|
| 1 | 整块 map + 单通知 | C++ 简单、字段增删不改接口 | 每次通知全页重算 | 单页绑定数百以上 |
| 2 | 18 页常驻 | 切页 0 卡、状态保留 | 内存常驻、定时器手动管 | 页面继续增多/单页变重 |
| 3 | 字符串路由 | C++ 可下发、改动小 | 三处重复、错字静默失败 | 页面稳定后改注册表 |
| 4 | 只抽 4 个组件 | 一致性、集中改动 | 样式分散 | 第 3 处重复卡片出现 |
| 5 | 业务判断在 C++ | 单一真相、可审计 | QML 要写未知/未接兜底 | 不改 |
| 6 | 大页不拆 | 页内闭环 | 单文件难读 | >600 行或多人并行 |

<a id="toc-10"></a>
## 0.9 四个架构风险

1. **字段名即契约**：C++ 改键名，QML 静默变 `undefined`，不报错。附录 C 是契约，改键必须同步。
2. **大页膨胀**：EventLog 546 行、FileManager 405 行，再塞功能会变成"什么都在这一个文件"。
3. **样式没有单一来源**：`Theme` 只有 9 个颜色，字体/间距/卡片仍散在各页。
4. **熄屏是全局副作用**：`goTo` 里顺手复位 `idleSec`，新增导航路径必须走 `goTo`，否则"操作了屏幕还黑"。

下一轮重构顺序：先拆大页，再收样式，最后动路由。

<a id="toc-11"></a>
## 0.10 文件一览（统计时点 2026-12-09：53 个 QML / 8159 行）

> 行数随迭代变化，本表是统计时点 2026-12-09 快照，精确值以 `wc -l` 为准；完整清单见 `qt-app/qml.qrc`。
> 正文各章（§一~§七）仍按 **11-27 重构前基线**解读（当时的 21 文件 / 4006 行），功能结论未变、入口与文件结构以本表为准。
> **数字以统计时点（2026-12-09）为准，勿跨文档精确引用。**

| 组 | 目录 | 文件数 | 行数 |
|---|---|---|---|
| 窗口骨架 / 底栏 / 认证弹层 | `qt-app/src/qml/*.qml`（`main` / `BottomNav` / `FaceAuthDialog`） | 3 | 1095 |
| 页面 | `qt-app/src/qml/pages/`（18 页在用 + 记录页卡片 3 + 选配 Infrared 等） | 23 | 4944 |
| 组件 | `qt-app/src/qml/components/`（含弹层输入件、通用组件） | 27 | 2120 |
| 合计 | | **53** | **8159** |

读的顺序建议：`main.qml` → 一个一级页（DeviceStatus，结构最典型）→ 一个二级页（EventLog，交互最复杂）→ 其余按需。

---

> **旧基线（重构前，仅供参考）**：本节及以下正文的行号、结构均按 2026-11-27 重构前基线（`main.qml` 344 行 / 14 页）书写；当前实测为 **`main.qml` 737 行、`pages/` 23 个 QML 文件、共 18 页**，请按当前结构阅读（见 §0.10 与文首说明）。

# 第一部分 窗口骨架 `main.qml`（737 行；正文行号按旧 344 行基线）

`main.qml` 不是"一个页面"，它是**容器 + 调度台**：管窗口尺寸、页面切换、全局弹层、全局提示、熄屏、认证分发。页面自己不管的事，全在这里。

先看它管的 11 件事：

| # | 功能区 | 行 | 作用 |
|---|---|---|---|
| 1 | 窗口与尺寸 | 25–43 | 锁死窗口，保证竖屏比例 |
| 2 | 菜单构建 | 46–56 | 按外设类型生成二级菜单 |
| 3 | 熄屏计时 | 59–62 | 无人操作自动黑屏 |
| 4 | 统一导航 | 71–102 | section → 页面 |
| 5 | 画布缩放 | 104–113 | 600×1024 等比映射 |
| 6 | 顶栏 | 115–142 | 标题、通信、时钟、菜单键 |
| 7 | 页面宿主 | 150–212 | 14 个常驻页面 |
| 8 | 底栏与熄屏遮罩 | 214–234 | 5 Tab、点击唤醒 |
| 9 | 抽屉菜单 | 238–256 | 二级功能入口 |
| 10 | 提示条 | 261–304 | 写操作回执 |
| 11 | 认证挂载与信号接线 | 307–343 | 认证弹层、跳转、回执、唤醒 |

<a id="toc-12"></a>
## 1.1 窗口与尺寸（25–43 行）

**功能**：把窗口固定成竖屏比例，并声明 5 个一级栏目名。

```qml
readonly property real designW: 600
readonly property real designH: 1024
readonly property real initH: Math.min(designH, screenAvailH * 0.95)
readonly property int winW: Math.round(initH * designW / designH)
readonly property int winH: Math.round(initH)

width: winW; height: winH
minimumWidth: winW; maximumWidth: winW
minimumHeight: winH; maximumHeight: winH
property var tabs: ["一次图", "装置状态", "无线测温", "环境监控", "视频"]
```

**实现要点**：

- 高度取 `min(1024, 屏幕可用高 × 0.95)`，宽度按 600:1024 反算，**永远保持设计比例**。
- 宽高同时设 `minimum == maximum`，窗口不可拖拽改变大小。原因写在注释里：避免拖动时不断触发 resize 请求；板上窗口管理器对这种"持续 resize"响应很差。
- `tabs` 是导航的**唯一栏目清单**，底栏高亮、`goTo` 反查都靠它。

**数据流**：无外部数据，`screenAvailH` 由 C++ 启动时注入（可用屏幕高，已扣任务栏）。

<a id="toc-13"></a>
## 1.2 菜单构建（46–56 行）

**功能**：生成右侧抽屉里的二级功能列表，内容随主板"接口 2 类型"变化。

```qml
function buildMenu() {
    var m = ["局放监测"];
    if (AppCore.model.sensor2Type === 1) m.push("弧光保护");
    if (AppCore.model.sensor2Type === 3) m.push("机械特性");
    m.push("事件记录"); m.push("功能设置"); m.push("人脸库"); m.push("文件管理");
    m.push("运行自检");
    return m;
}
property var menu: buildMenu()
```

**实现与数据流**：

- `sensor2Type` 来自 `control` map（点表 0x0019）：1=弧光、3=机械特性、2=烟感、0=不用。
- 菜单是**计算出来的数组**，不是写死的列表；`controlChanged` 时在 `Connections` 里重算（§1.11）。
- 为什么按类型显隐：主板没接弧光/机械特性时，对应页面没有数据源，菜单里出现只会让运维点进一个空页。

**注意**：`运行自检` 必须放在屏上可达的位置——现场没有 SSH，进不去就等于没有这个能力。

<a id="toc-14"></a>
## 1.3 熄屏计时（59–62 行）

**功能**：按主板"背光延时"设置自动黑屏；有人操作就重置。

```qml
property int idleSec: 0
readonly property bool blanked: AppCore.model.backlightMin > 0 &&
                                idleSec >= AppCore.model.backlightMin * 60
Timer { interval: 1000; running: true; repeat: true; onTriggered: root.idleSec += 1 }
```

**实现要点**：

- `backlightMin` = 0 表示"常亮"，所以先判 `> 0` 再判时间，否则 0 分钟会被算成"立刻黑屏"。
- `blanked` 是**派生值**，不手动置位；三个唤醒源只做一件事——把 `idleSec` 清零（触摸遮罩、`goTo`、人体感应/`activity`）。

**数据流**：`backlightMin` ← 0x0038；`idleSec` 本地每秒 +1；`blanked` 驱动遮罩透明度。

<a id="toc-15"></a>
## 1.4 统一导航（71–102 行）

**功能**：所有入口（底栏、菜单、页面内跳转、主板下发）都汇到 `goTo(section)`，由它完成"关抽屉、改标题、复位熄屏、同步高亮、切页面"。

```qml
property string currentPageUrl: "pages/PrimaryDiagram.qml"

function navGo(url) {
    if (url === currentPageUrl) return;   // 同一页：什么都不做
    pageHost.show(url);
    currentPageUrl = url;
}

function goTo(section) {
    menuDrawer.close();
    root.pageTitle = section;
    root.idleSec = 0;
    var idx = root.tabs.indexOf(section);
    bottomNav.activeIndex = idx;
    var urlMap = { "一次图": "pages/PrimaryDiagram.qml", ... };
    if (urlMap[section]) navGo(urlMap[section]);
    else navGo("pages/PrimaryDiagram.qml");
}
```

**实现要点**：

- `navGo` 的提前返回是关键：重复点当前 Tab 不重建、不重置滚动位置。
- `idx = tabs.indexOf(section)`：二级页不在 `tabs` 里，得到 −1，底栏自然不高亮任何 Tab。
- `urlMap` 是**唯一 section→文件 的映射**；未知 section 兜底回一次图，避免白屏。

**数据流**：

```text
点击 → goTo("事件记录")
     → pageTitle="事件记录"（顶栏立即变）
     → idleSec=0（亮屏）
     → bottomNav.activeIndex=-1（无 Tab 高亮）
     → urlMap 查得 pages/EventLog.qml → show() → 该 Loader visible=true
```

<a id="toc-16"></a>
## 1.5 画布缩放（104–113 行）

**功能**：把 600×1024 的设计稿整体映射到真实窗口，并作为所有页面的父容器。

```qml
Item {
    id: canvas
    width: 600; height: 1024
    anchors.centerIn: parent
    scale: Math.min(root.width / 600, root.height / 1024)
    opacity: 1.0
}
```

**实现要点**：`scale` 取宽高比例的**较小值**，保证不变形、只留边；`anchors.centerIn` 让留边均分。`opacity: 1.0` 是刻意保留的：通信中断时**只灰内容区**（`pageHost`），顶栏不跟着变淡，否则"通信中断"这个故障提示自己先看不清了。

<a id="toc-17"></a>
## 1.6 顶栏（115–142 行）

**功能**：显示当前页名、通信状态、时钟，提供菜单入口。

```qml
Label { text: root.pageTitle; ... }
Label { text: AppCore.model.deviceStatus.comm === false ? "通信:中断" : "通信:正常"
        color: ... ? "#ff8a8a" : "#bfe0ff" }
Label { id: clockLabel; text: "00:00:00" }
Button { text: "☰"; onClicked: menuDrawer.open() }
Timer { interval: 1000; running: true; repeat: true
        onTriggered: clockLabel.text = Qt.formatTime(new Date(), "hh:mm:ss") }
```

**实现要点**：

- 通信状态是**声明式绑定**，断连自动变红、恢复自动变蓝，不靠 `onCommLost` 命令式改（早期版本那样写过，恢复时忘了改回来）。
- 时钟每秒刷一次显示，**只影响这一个 Label**，不触发整页重算。
- 标题绑 `pageTitle`，由 `goTo` 统一改，页面自己不改标题。

**数据流**：`comm` ← `deviceStatus`（通信层）；`pageTitle` ← 本地导航；时钟 ← 本地 `Date`。

<a id="toc-18"></a>
## 1.7 页面宿主（150–212 行）——全文件最关键

**功能**：同时持有 14 个页面实例，决定"哪一个可见"，并在后台把没建过的页面补建出来。

```qml
Item {
    id: pageHost
    anchors.top: topBar.bottom
    anchors.bottom: bottomNav.top
    opacity: AppCore.model.deviceStatus.comm === false ? 0.45 : 1.0
    enabled: AppCore.model.deviceStatus.comm !== false

    readonly property var pageUrls: [ ...14 个路径... ]
    property string currentUrl: ""
    property int preloadIdx: 1

    Repeater {
        model: pageHost.pageUrls
        delegate: Loader {
            property string pageUrl: modelData
            property bool wanted: false
            anchors.fill: parent
            active: wanted          // ← 懒加载开关
            source: pageUrl         // ← 静态绑定，不在运行期改
            visible: false
        }
    }

    function show(url) {
        for (var i = 0; i < pageRep.count; ++i) {
            var ld = pageRep.itemAt(i);
            if (ld.pageUrl === url) { ld.wanted = true; ld.visible = true; }
            else if (ld.visible)    { ld.visible = false; }
        }
        currentUrl = url;
    }

    Component.onCompleted: show("pages/PrimaryDiagram.qml")

    Timer { interval: 400; repeat: true
            running: pageHost.preloadIdx < pageHost.pageUrls.length
            onTriggered: { pageRep.itemAt(pageHost.preloadIdx).wanted = true;
                           pageHost.preloadIdx += 1; } }
}
```

**实现要点**：

1. **一个页面一个 Loader**：`Repeater` 按 `pageUrls` 生成 14 个；`pageUrl` 记住自己的地址，`show()` 靠它匹配。
2. **`active` 才是懒加载开关**：`source` 一直绑着，但 `active:false` 时不建；置 true 才真正创建。注释里写明：运行期改 `source` 实测无效（`Loader.status` 一直是 `Null`）。
3. **`show()` 只改两个布尔**：目标页 `wanted=true`（首次构建）、`visible=true`；其他页只把 `visible` 置 false，**不销毁**——这就是切页快、滚动位置保留的原因。
4. **首屏 + 预建**：`onCompleted` 先建一次图；之后每 400 ms 把 `preloadIdx` 那一页建出来，18 页约 5 秒建完，不抢首屏。
5. **通信中断降级**：`opacity 0.45 + enabled false`，数据冻结但不清零、不闪烁；顶栏保持清晰。

**数据流**：

```text
goTo(section) → navGo(url) → show(url)
  → 遍历 14 个 Loader：匹配者 wanted=true/visible=true，其余 visible=false
  → 页面首次被 wanted 时才开始构建，之后一直复用
```

**代价**：14 份页面对象常驻。所有页面内定时器必须 `running: page.visible`，否则后台一起跑（§8.3）。

<a id="toc-19"></a>
## 1.8 底栏挂载与熄屏遮罩（214–234 行）

**功能**：把 5 个一级 Tab 放到底部；最上层再盖一张黑遮罩实现熄屏。

```qml
BottomNav {
    id: bottomNav
    height: 92
    onNav: function(idx){ if (idx >= 0 && idx < root.tabs.length) root.goTo(root.tabs[idx]); }
}

Rectangle {
    anchors.fill: parent
    color: "#000000"
    opacity: root.blanked ? 1 : 0
    enabled: root.blanked
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: 300 } }
    MouseArea { anchors.fill: parent; onClicked: root.idleSec = 0 }
}
```

**实现要点**：

- 底栏只上报"第几个 Tab"，由 `main.qml` 翻译成 section 再 `goTo`；底栏本身不认识页面路径。
- 遮罩放在 `canvas` 内、所有内容之上（后声明即在上层），`enabled: blanked` 确保黑屏时点不到下面的按钮。
- 任意点一下遮罩 = 唤醒（`idleSec=0`），不区分点在哪。

<a id="toc-20"></a>
## 1.9 抽屉菜单（238–256 行）

**功能**：右侧滑出二级功能列表。

```qml
Drawer {
    width: 300; height: root.height
    edge: Qt.RightEdge
    ListView { model: root.menu; delegate: ItemDelegate { text: modelData
        onClicked: root.goTo(modelData) } }
}
```

**实现要点**：`Drawer` 属于窗口级、**不放在 canvas 里**，所以不受 600×1024 缩放影响（它按真实像素展开，手指更好点）。列表直接绑 `root.menu`，菜单数组一变，抽屉内容自动更新。

<a id="toc-21"></a>
## 1.10 提示条（261–304 行）

**功能**：所有写操作的回执都从这里出——成功绿、失败红、2.8 秒自动消失。

```qml
Rectangle {
    property bool good: true
    property bool showing: false
    TextMetrics { id: toastMetrics; font: toastText.font; text: toastText.text }
    width: Math.min(root.width - 24, Math.max(240, toastMetrics.width + 40))
    opacity: toast.showing ? 1 : 0
    visible: toast.showing
    z: 200
    function show(msg, ok) {
        toastText.text = msg;
        toast.good = (ok !== false);
        toast.showing = true;
        toastTimer.restart();
    }
}
```

**实现要点**：

- **宽度用 `TextMetrics` 独立量**：不能读 `toastText.contentWidth`，因为 Label 的宽又绑父宽，两者互相依赖会触发 `Binding loop` 警告刷屏。
- **可见性用显式 `showing`**：早先写 `visible: opacity > 0.01`，依赖动画中间值，软件渲染下抓不到稳定状态，排查时误判"没显示"。
- `ok !== false`：调用方漏传 `ok` 时按成功处理，避免"没传参数就显示红的"。

**数据流**：`SwitchBoardModel.controlFeedback(text, ok)` → `Connections` → `toast.show()`；`AppCore` 侧的导出提示也走同一个出口。

<a id="toc-22"></a>
## 1.11 认证挂载与三组接线（307–343 行）

**功能**：挂载全屏认证弹层；接收 C++ 的三类事件：请求认证、请求跳转、活动复位、菜单重建、人体感应、下发回执。

```qml
FaceAuthDialog {
    id: faceAuth
    x: Math.round((root.width - width) / 2)
    y: Math.round((root.height - height) / 2)
    z: 100
    property string pendingAction: ""
    onAccepted: AppCore.executeAuth(faceAuth.pendingAction, faceAuth.authMethod)
}

Connections {
    target: AppCore
    function onRequestFaceAuth(operation, action) {
        faceAuth.operation = operation; faceAuth.pendingAction = action; faceAuth.open();
    }
    function onRequestOpenSection(section) { root.goTo(section) }
    function onActivity() { root.idleSec = 0 }
}
Connections {
    target: AppCore.model
    function onControlChanged() {
        root.menu = root.buildMenu();
        if (root.pageTitle === "弧光保护" && AppCore.model.sensor2Type !== 1) root.goTo("一次图");
        if (root.pageTitle === "机械特性" && AppCore.model.sensor2Type !== 3) root.goTo("一次图");
    }
    function onDeviceStatusChanged() { if (AppCore.model.humanPresent) root.idleSec = 0; }
    function onControlFeedback(text, ok) { toast.show(text, ok); }
}
```

**实现要点**：

- 弹层用**绝对坐标居中**（不在布局里），`z:100` 盖住页面和底栏，但低于提示条 `z:200`，这样"下发失败"的提示不会被弹层盖住。
- `pendingAction` 暂存动作码，`onAccepted` 才把它交给 `executeAuth`；弹层本身不执行任何动作。
- `onControlChanged` 做两件事：重建菜单（外设类型可能变了）、把正在看的"已失效页面"退回一次图。
- `onDeviceStatusChanged` 只关心 `humanPresent`：人靠近就唤醒。
- 注意 `target` 不同：认证/跳转在 `AppCore`，数据相关在 `AppCore.model`，接错对象永远收不到。

<a id="toc-23"></a>
## 1.12 一次点击与一次写操作的完整链路

**点底部 Tab**：

```text
BottomNav.onNav(idx) → main.goTo(tabs[idx])
  → menuDrawer.close() → pageTitle/tab 高亮/idleSec
  → urlMap → pageHost.show(url) → Loader.visible 切换
  → 目标页若首次：构建（400 ms 预建通常已建好）→ 页面自身绑定开始取数
```

**一次高危操作**：

```text
PrimaryDiagram 按钮 → requestFaceAuth("禁止合闸 投入","noClose_on")
  → main 打开弹层 → 人脸 600 ms 一帧，1:N 比对
  → 通过 → accepted() → executeAuth("noClose_on","face")
  → SwitchBoardModel.setNoClose(true) → 0x05 线圈 13
  → 回执 → 回读（本项无回读位）→ controlFeedback("已下发…请现场确认", true)
  → main.toast 显示；同时审计落库、必要时触发录像
```

---

# 第二部分 底栏 `BottomNav.qml`（39 行）

**功能**：5 个一级 Tab 的显示与点击上报；高亮由外部 `activeIndex` 控制。

```qml
ToolBar {
    id: nav
    property int activeIndex: 0
    signal nav(int index)
    RowLayout {
        Repeater {
            model: ["一次图", "装置状态", "无线测温", "环境监控", "视频"]
            delegate: Button {
                text: modelData
                checkable: true
                checked: index === nav.activeIndex
                onClicked: nav.nav(index)
            }
        }
    }
}
```

**实现梳理**：

| 部分 | 干了什么 | 数据从哪来 |
|---|---|---|
| `activeIndex` | 决定哪一个按钮高亮 | `main.goTo` 写入；二级页时为 −1，全不高亮 |
| `signal nav(int)` | 只上报"第几个"，由 `main` 翻译成页面 | 点击 |
| `Repeater + 内联数组` | 生成 5 个等宽按钮 | 硬编码 |

**为什么这样设计**：底栏不持有路由表，避免"底栏也知道页面路径"造成两处真相。`checked` 绑定 `activeIndex`，导航一处改、底栏自动跟着亮。

**代价**：5 个名字在 `main.tabs` 和这里各写一份，改一处忘另一处会错位（§9.2 #8）。更彻底的做法是把 `main.tabs` 作为 `model` 传进来，当前没做。

---

# 第三部分 认证弹层 `FaceAuthDialog.qml`（269 行）

**功能**：高风险操作的统一身份证明入口。支持人脸（1:N）与密码（0x0039）两种方式；**只证明身份，不执行动作**。

<a id="toc-24"></a>
## 3.1 对外契约

| 成员 | 类型 | 作用 |
|---|---|---|
| `operation` | string | 显示给用户的操作名（"禁止合闸 投入"） |
| `pendingAction` | string（由 main 附加） | 动作码，通过后交给 `executeAuth` |
| `authMethod` | string | `"face"` / `"password"`，随审计落库 |
| `scanText` | string | 扫描区的实时提示 |
| `tries` | int | 已尝试帧数，20 次熔断 |
| `accepted()` / `rejected()` | 信号 | 结果出口 |

<a id="toc-25"></a>
## 3.2 打开、关闭与复位（`onOpened / onClosed / reset`）

**功能**：每次打开都从干净状态开始，避免上一轮的"已通过"残留；打开即预热取帧。

```qml
function reset() {
    usePassword = false; authMethod = "face"; pwdInput.text = ""
    scanState = "idle"; scanText = "请正对柜前摄像头"
    whoName = ""; whoScore = 0; tries = 0
    scanTimer.stop(); acceptTimer.stop()
}
onOpened: {
    reset()
    AppCore.subsys.faceWarmStart()   // 预热低频 RTSP，否则每次尝试重连（实测一次授权 24 秒）
    scanTimer.start()
}
onClosed: { scanTimer.stop(); acceptTimer.stop(); AppCore.subsys.faceWarmStop() }
```

**实现梳理**：`main.qml` 只做三步——写 `operation`、写 `pendingAction`、`open()`；其余（复位、预热、起扫描、停预热）都由弹层自己在 `onOpened/onClosed` 完成。这样"打开认证"只有一个入口，不会出现某页忘了复位。

<a id="toc-26"></a>
## 3.3 扫描循环（600 ms 一帧，20 帧熔断）

**功能**：弹层打开期间持续请求识别，直到成功、取消或超时。

```qml
Timer {
    interval: 600; repeat: true; running: false
    onTriggered: {
        if (dlg.tries >= 20) { stop(); scanText += "（已尝试 12 秒，可重试或用密码）"; return; }
        dlg.tries += 1;
        AppCore.subsys.recognizeFaceAsync();
    }
}
```

**数据流**：

```text
Timer 触发 → recognizeFaceAsync()（立即返回，不阻塞 UI）
   → 后台取帧/检测/比对
   → faceRecognizeDone(map)
   → Connections → applyResult(map)
```

**为什么异步**：同步版 `recognizeFace()` 在视频页关着时要冷启 RTSP，1~4 秒，会把 Modbus 轮询和触摸一起卡住（实测主板读超时）。异步版立刻返回，结果用信号带回。

<a id="toc-27"></a>
## 3.4 结果处理（`applyResult`）

**功能**：把识别结果翻译成"通过/继续扫/换密码"，并处理失败原因。

```qml
function applyResult(r) {
    if (dlg.authMethod === "face") return;       // 已通过：忽略后续帧
    if (r.ok) { dlg.authMethod = "face"; dlg.scanText = "认证通过：" + r.name; acceptTimer.start(); return; }
    ...按 r.reason 拼提示...
}
```

**实现梳理**：

- **先判"已通过"**：通过后仍会有在途结果回来，不拦就会重复触发。
- 成功不立刻关，启动 800 ms `acceptTimer`，让人看清"认证通过：某某"再 `accepted()`。
- 失败按 `reason` 分文案：`no_model`（模型未就绪，建议密码）、`no_frame`（取不到画面）、`no_face`（没脸）、`db_unavailable/empty_db/unknown`（库问题，带 `detail`）。
- 相似度不达标时给出"最像谁、多少分、阈值多少"，但明确写"不像"，不暗示"就是此人"。

<a id="toc-28"></a>
## 3.5 画面区（12-09 起：`AiCameraView` C++ 直画帧）

**功能**：显示实时预览，让人知道自己有没有在画面里。

```qml
AiCameraView { anchors.fill: parent; rotate: 0 }   // C++ 自绘，内部每 66 ms 画一帧最新画面
```

**实现梳理**：

- `AiCameraView` 是 C++ 的 `QQuickPaintedItem`：**帧到了直接画**，不再走 `image://aiface/live?时间戳`
  （换 URL 反而要重新解码，15 fps 下开销大）。
- 等比 Fit（`qMin`，12-09 由 Crop 改）；取景框已按帧比例做成竖框（160×270 / 110×186），
  比例一致时等价于铺满。
- 取不到帧时显示占位提示，不显示黑块（避免误判"摄像头坏了"）。
- **历史**：11 月版本是 `Image { source: "image://aiface/live?"+Date.now() }` + 500 ms Timer，已删除。

<a id="toc-29"></a>
## 3.6 密码态与按钮

**功能**：人脸不可用时兜底；也允许直接切密码。

```qml
TextField { id: pwdInput; echoMode: TextInput.Password; ... }
Button { text: "用密码"; onClicked: { dlg.usePassword = true; scanTimer.stop() } }
Button { text: "确认"; enabled: pwdInput.text.length > 0
         onClicked: { if (AppCore.model.verifyPassword(pwdInput.text)) {
                           dlg.authMethod = "password"; dlg.close(); dlg.accepted()
                       } else { pwdTip.text = "密码错误"; pwdInput.text = "" } } }
```

**梳理**：密码比对在 C++（`verifyPassword` 与 0x0039 比对），QML 不存明文、不比长度；错误只提示，不锁定（锁定策略在主板上）。

<a id="toc-30"></a>
## 3.7 状态机

```text
closed → openDialog() → scanning(人脸)
   ├ 识别通过 → passed(800 ms) → accepted() → main.executeAuth()
   ├ 切密码 → password → 正确 → accepted()
   ├ 20 帧未过 → timeout(可重试/切密码)
   └ 取消 → rejected()
```

**设计原因**：状态出口只有 `accepted/rejected` 两个，`main.qml` 不需要知道中间过程；动作码只在 `accepted` 后使用一次。

---

# 第四部分 通用组件（4 个文件 / 113 行）

四个组件都很小，作用只有一个：**把"到处长得一样"的东西固定下来**。

<a id="toc-31"></a>
## 4.1 `PageHeader.qml`（22 行）

**功能**：页头"色条 + 标题 + 可选副标题"。

```qml
Item {
    property string title: ""
    property string subtitle: ""
    implicitHeight: 44
    Rectangle { width: 4; height: 22; color: Theme.accent; ... }
    Label { text: title; font.pixelSize: 20; font.bold: true }
    Label { text: subtitle; visible: subtitle !== ""; color: Theme.muted }
}
```

**梳理**：只包标题，不包滚动容器——各页滚动结构不同，谁用谁自己决定外层怎么滚。当前只有 6 页使用，其余手写标题（§9.2 #7）。

<a id="toc-32"></a>
## 4.2 `StatusDot.qml`（26 行）

**功能**：一个"在线/离线"小圆点。

```qml
Rectangle {
    property bool online: true
    width: 8; height: 8; radius: 4
    color: online ? Theme.success : "#b9c0c7"
}
```

**梳理**：颜色只有两态，不做闪烁——闪烁在工业屏上会被误读成"正在通信"。

<a id="toc-33"></a>
## 4.3 `StatusPill.qml`（33 行）

**功能**：继电器/开关量的"闭合/断开"胶囊标签。

```qml
Rectangle {
    property bool closed: false
    property string label: ""
    color: closed ? "#fde8e8" : "#eef1f4"
    Label { text: label + (closed ? " 闭合" : " 断开")
            color: closed ? Theme.danger : "#6b7480" }
}
```

**梳理**：**红=闭合**是全项目统一约定（闭合意味着有输出/危险）。组件只负责显示，不判断该不该闭合。

<a id="toc-34"></a>
## 4.4 `StatusBit.qml`（32 行）

**功能**：7 路开入的单个位显示（"合位/分位/试验位…"）。

```qml
Column {
    property string name: ""
    property bool on: false
    spacing: 4
    Rectangle { width: 10; height: 10; radius: 5; color: on ? Theme.success : "#c9ced6" }
    Label { text: name; ... }
    Label { text: on ? "1" : "0"; color: on ? Theme.success : Theme.muted }
}
```

**梳理**：一行"点名 + 灯 + 0/1"。用 `Column` 时子项要 `anchors.horizontalCenter` 才居中（组件里已写）。

**为什么只有这四个**：它们"语义单一、样式固定"。卡片、按钮组在不同页面尺寸/间距有差异，抽出来要传一堆参数，不如各页自己写（代价见 §0.8 第 4 条）。

---

> **旧基线（重构前，仅供参考）**：本节按重构前 14 页基线书写；当前为 **18 页**（`pages/` 23 个 QML 文件），页面骨架套路不变，数量以当前为准。

# 第五部分 页面共同骨架（当前 18 个页面；旧基线为 14 个）

看懂这一部分，后面每一页只需要关注"这一页特有的那几段"。

<a id="toc-35"></a>
## 5.1 标准结构

```qml
Page {
    id: page
    background: Rectangle { color: Theme.pageBg }

    property var st: AppCore.model.deviceStatus   // 取数（按页需要）
    ...
    Flickable {                                    // 或 ScrollView（多数页用裸 Flickable）
        anchors.fill: parent
        contentWidth: width
        contentHeight: Math.max(col.implicitHeight, page.height)
        boundsBehavior: Flickable.StopAtBounds
        ColumnLayout {
            width: parent.width
            ...
        }
    }
}
```

**为什么常是裸 `Flickable`**：板上 `ScrollView` 实测拖不动/滚不动（嵌套后手势被吞），裸 `Flickable` 可控。

**为什么 `contentHeight` 要 `Math.max(..., page.height)`**：内容不满一屏时，Flickable 高度仍撑满，卡片不会被挤在顶部、下方留一条背景色断层。

<a id="toc-36"></a>
## 5.2 取数三种套路

| 套路 | 页面例子 | 实现 | 刷新 |
|---|---|---|---|
| 绑整块 map | `DeviceStatus`（`deviceStatus`）、`PrimaryDiagram`（`primaryDiagram`） | `property var st: AppCore.model.deviceStatus` | C++ 通知 → 全页重算 |
| 绑 list | `TempMonitor`（`tempPoints`）、`EnvMonitor`（`envSensors`） | `Repeater { model: ... }` | 同上 |
| 快照 + 定时器 | `SystemCheck`（`selfCheck()`）、`EventLog`（`auditStats()`） | 定时器调 `Q_INVOKABLE` 赋给属性 | 页面自己控制节奏 |

`Q_INVOKABLE` **没有变更通知**：调一次拿一次快照，不会自动更新；必须配定时器或手动刷新。

<a id="toc-37"></a>
## 5.3 布局四条硬规则

| 规则 | 错误写法 | 后果 |
|---|---|---|
| 宽度绑视口 | `width: parent.width`（在布局里） | 卡片只剩 87/136 px |
| 高度走布局 | `height: 52` | 被忽略，实际用 `implicitHeight` |
| 吸收余量 | 全部写死高度 | 底部大片空白 |
| 一行多按钮给死宽 | 只写 `fillWidth` | 最后一个被挤出屏幕 |

补充：`Layout.preferredWidth` 定宽、`Layout.fillHeight: true` 吸收剩余高度、`Column` 子项要 `horizontalCenter` 才居中。

<a id="toc-38"></a>
## 5.4 页面定时器与弹窗

- 页面内定时器一律 `running: page.visible`（常驻页面，否则后台跑）。
- 弹窗两种：`Dialog`（带标准按钮，手动算 `x/y` 居中）与 `Popup`（自定义内容，`modal`）。`FileManager`/`FaceLibrary` 的弹窗可 `anchors.centerIn`，因为它们在页面内部；`FaceAuthDialog` 在窗口级，只能绝对坐标。

<a id="toc-39"></a>
## 5.5 页面与全局的分工

| 事情 | 页面做 | 全局做（main） |
|---|---|---|
| 标题 | 提供内容 | 顶栏显示 `pageTitle` |
| 跳转 | 调 `AppCore.requestOpenSection` | `goTo` 执行 |
| 认证 | 调 `requestFaceAuth` | 弹层 + `executeAuth` |
| 提示 | 不自己弹条 | `controlFeedback` → toast |
| 熄屏 | 不参与 | 任意点击/`goTo` 复位 |

页面**不碰全局状态**，只发请求；这是"页面可替换、全局逻辑只有一份"的基础。

---

# 第六部分 一级页面（底部 5 个 Tab）

<a id="toc-40"></a>
## 6.1 一次系统图 `PrimaryDiagram.qml`（249 行）

**这一页干什么**：用一张单线图回答"柜子现在什么状态、能不能操作"，并把四个高危操作入口放在图下方。

**为什么需要它**：运维在柜前第一眼看的是"断路器合没合、手车在哪、接地刀合没合、有没有带电"。这些位如果只做成文字列表，需要逐条读；画成图可以一眼判断。

### 界面结构

```text
Page
└─ ColumnLayout（内容一屏放下，不需要滚动）
   ├─ 标题行「开关柜一次系统图」
   ├─ 单线图（Canvas 画母线 / 断路器 / 手车 / 接地刀 / 柜体）
   ├─ 状态行（断路器、手车、接地刀、储能、带电）
   ├─ 高危操作 2×2：禁止合闸投入/解除、挂牌/摘牌、带电检测自检
   ├─ 回读能力提示（有无回读位）
   ├─ 挂牌状态行（含"来源不明"红字）
   └─ 底部 2 按钮：遥控分闸（红）、装置复归（灰）
```

**为什么这一页不滚动**：所有关键状态必须在 1 米外一屏看全；需要滚动就意味着"下面的信息会被忽略"。

### 数据流

| 显示 | 来源 | 变化时 |
|---|---|---|
| 断路器/手车/接地刀/储能/带电 | `AppCore.model.primaryDiagram`（`pd`） | `primaryDiagramChanged` → 整页重绑 |
| 挂牌状态、禁合/挂牌掩码、总许可 | `AppCore.model.control`（`control`） | `controlChanged` |
| 操作按钮的可用性 | `controlEnabled` | 同上 |

### 关键实现

**① 断路器必须三态，不能 `bool` 一刀切**

```qml
property int bstate: (pd && pd.breakerState !== undefined)
                     ? pd.breakerState
                     : ((pd && pd.breaker) ? 1 : 0)
```

- 功能：优先用 C++ 给的三态（0 分 / 1 合 / 2 未知），没有三态时才退回 `bool`。
- 原因：合位、分位两个辅助接点都断（掉线）时，`!分位` 会把"信号丢失"判成"合闸"——**往危险方向默认**。真机 `SW1_STATE=0x0000` 时就发生过，还和"挂牌：停电"自相矛盾。
- 数据流：`pd.breakerState` ← 0x0101 两位组合；QML 只做兜底，不重新定义状态。

**② 挂牌状态是一个 0~4 的枚举，不是一个布尔**

```qml
function listingText() {
    switch (AppCore.model.control.listingState) {
    case 0: return "停电"; case 1: return "送电";
    case 2: return "已接地"; case 3: return "禁止合闸·有人操作"; case 4: return "状态未知";
    }
}
```

- 功能：把 0x0104 翻成人话，并在"来源不明"时追加红字提醒。
- 原因：0x0104 = 3 是**合并态**（点表缺口 Q8）：只说"有人操作"，不说是"禁止合闸"还是"挂牌"。屏侧用掩码 `noClose/listed` 记录自己下发过哪一路；掩码为空却读到 3，就必须提示"来源不明，解除前到柜前确认"。
- 后果：不提示的话，用户会以为"两个都没投入"，实际柜前可能挂着机械牌。

**③ 操作按钮只发"认证请求"，不直接执行**

```qml
onClicked: AppCore.requestFaceAuth(
    (control.noClose === true) ? "禁止合闸 解除" : "禁止合闸 投入",
    (control.noClose === true) ? "noClose_off" : "noClose_on")
```

- 功能：按钮把"操作名 + 动作码"交给全局认证；通过后 `main.executeAuth` 再执行。
- 原因：页面没有执行权，绕不过认证；动作码固定枚举，传错不会执行任何事。
- 注意：`requestFaceAuth` 是 `AppCore` 的**信号**，QML 里"调用"它等于发射信号，`main.qml` 的 `Connections` 接住。

**④ 回读能力提示（诚实显示）**

```qml
text: (control.noClose === true)
      ? "禁止合闸：已下发，但主板无回读位（0x0104 只反映挂牌）——请现场确认柜体实际状态"
      : "提示：带电检测自检为一次性动作，主板不返回执行结果"
```

- 功能：告诉用户"这条命令没有回读位，别把屏上的状态当现场真相"。
- 原因：线圈 13（禁合）与线圈 11（自检）写下去主板只回 ACK，0x0104 不反映禁合。没有回读却显示"已生效"就是撒谎。

**⑤ 遥控分闸是空壳（已知缺口）**

- 按钮最显眼（红色大按钮），但点表里没有分闸目标地址，走到最后只回红条"点表未定义下发目标"，**一帧不发**。
- 处理：补点表或删按钮（Q9，§9.2 #1）。现在保留是因为"功能位"要留，但绝不能带病交付。

**已知问题**：无回读位的两项靠"已下发+现场确认"表达，不能算闭环；遥控分闸无目标。

---

<a id="toc-41"></a>
## 6.2 装置状态 `DeviceStatus.qml`（274 行）

**这一页干什么**：一屏看完装置的"感官"——两路温湿度、继电器输出、7 路开入、9 个外设在线位、5 路辅助手动控制、系统信息。

**为什么需要它**：这是运维的"体检页"。一次图看主回路，这一页看辅助系统（加热、除湿、排风、照明、传感器在线）。

### 界面结构

```text
标题行（装置状态 + 当前通道 endpointText + 通信胶囊）
卡1 温湿度监测（2 路：温度/湿度/越限）
卡2 继电器输出（6 路 + 2 路扩展，StatusPill 红=闭合）
卡3 开关量输入（7 路开入，StatusBit）
卡4 外设在线（9 个 StatusDot）
卡5 辅助控制（5 路：手动开关 + 自动模式 Switch）
卡6 系统信息（模块地址/波特率/版本/屏软件版本/时间）
```

### 数据流

| 卡 | 字段 | 来源 |
|---|---|---|
| 1 | `temp1/hum1/temp2/hum2`、`almT1/almH1/almT2/almH2`、`pWsd1/pWsd2` | `deviceStatus`（0x0107~0x010A、0x0102、0x0106） |
| 2 | `heat1/heat2/fan/dehumid/light/alarm` | `deviceStatus`（线圈 1~6 回读） |
| 3 | `inClose/inOpen/inTest/inWork/inEarth/inStore/inSpare` | `deviceStatus`（0x0101） |
| 4 | `pWireless/pWsd1/pWsd2/pArc/pPd/pSmoke/pTouch/pVoice/pHuman` | `deviceStatus`（0x0106） |
| 5 | 同上继电器位 + `control.autoHeat1/autoHeat2/autoDehum/autoFan` | `deviceStatus` + `control`（0x0018） |
| 6 | `control.moduleAddr/baud/softVer` + `AppCore.model.softVer` + `deviceStatus.boardClock` | `control`/`deviceStatus` |

另外标题右侧的 `AppCore.modbus.endpointText()` 显示当前通道（`rtu:/dev/ttyS1@115200` / TCP / Mock）。联调第一眼就看这里："通信正常"不代表走的是你要验的那条通道。

### 关键实现

**① 没接传感器不能显示 0**

```qml
Label { text: st.pWsd1 ? st.temp1.toFixed(1) + " ℃" : "-- ℃"
        color: !st.pWsd1 ? "#9aa4ae" : (st.almT1 ? Theme.danger : "#222") }
```

- 功能：在线位为 0 时一律显示 `--`，状态标"未接"。
- 原因：0x0107~0x010A 全 0（没接传感器）时，直接显示 `0.0 ℃ / 0 %RH` 并标"正常"，运维会以为柜内真是 0℃——比不显示更误导。
- 数据流：`pWsd1` ← 0x0106 在线位；温度 ← 0x0107（÷10）。

**② 卡 5 用 `Repeater` + 对象数组，避免五段重复代码**

```qml
Repeater {
    model: [
        { idx: 0, name: "加热 1", st: "heat1", auto: "autoHeat1" },
        { idx: 1, name: "加热 2", st: "heat2", auto: "autoHeat2" },
        { idx: 2, name: "除湿",   st: "dehumid", auto: "autoDehum" },
        { idx: 3, name: "排风",   st: "fan",     auto: "autoFan" },
        { idx: 4, name: "照明",   st: "light",   auto: "" }        // 照明无模式位
    ]
    delegate: RowLayout {
        // 状态灯
        Rectangle { color: st[modelData.st] === true ? Theme.success : "#c9ced4" }
        // 自动/手动（照明没有这一列）
        Switch { visible: modelData.auto !== ""
                 checked: AppCore.model.control[modelData.auto] === true
                 onToggled: AppCore.model.setAutoMode(modelData.idx, checked) }
        // 手动直控
        Button { text: st[modelData.st] === true ? "停止" : "启动"
                 onClicked: AppCore.model.setManualOutput(modelData.idx, !(st[modelData.st] === true)) }
    }
}
```

- 功能：五行控制用一份 delegate 生成；`modelData.st` / `modelData.auto` 是**动态键**，同一个模板读不同字段。
- 原因：手写五段会出现"改了一路忘另外四路"。
- 代价（已知）：`Switch.checked` 既绑定模型、用户拨动时又反向写 C++，C++ 再发通知，两边同时改一个值，多次切换后可能"界面与模型不一致"（§9.2 #3）。正确做法是只显示不反向写，或用 `Binding` 显式控制。

**③ 卡 6 的列宽按最长标签给**

- 功能：系统信息用固定两列，左列宽 110。
- 原因：左列短了，"屏软件版本"这类标签会换行，行高不齐、整卡变高。

**已知问题**：卡 5 绑定冲突；卡 1 的"未接"只覆盖温湿度，其他在线位只变灯不解释。

---

<a id="toc-42"></a>
## 6.3 在线测温 `TempMonitor.qml`（297 行）

**这一页干什么**：12 个无线测温点（4 组 × 3 相）逐点显示温度与告警等级；点开看历史、改名、配对地址。

**为什么需要它**：无线测温是开关柜最主要的发热监测手段。12 个点必须能"一眼扫出哪个异常"，而不是排成 12 行文字。

### 界面结构

```text
标题行（在线测温 + 汇总：最高/最低/平均/告警数）
12 点网格（4 行 × 3 列，每卡：点名 + 相 + 温度 + 等级色 + 在线点）
点卡片 → 历史弹窗（30 天 / 3 个月，按日/按月，可导出）
长按/按钮 → 改名弹窗
配对弹窗（地址高低字节）
```

### 数据流

| 显示 | 来源 | 说明 |
|---|---|---|
| 12 点温度/在线/等级 | `AppCore.model.tempPoints`（`pts`） | 每点：`id/tag/name/phase/t/online/level` |
| 汇总统计 | 本地函数 `stats()` 遍历 | 不来自后端 |
| 历史 | `AppCore.history.daily(id, days)` / `monthly(id, months)` | 弹窗打开时拉一次 |
| 改名 | `AppCore.model.setTempName(id, name)` | 屏侧本地，点表无寄存器 |
| 配对 | `AppCore.model.pairWirelessPoint(idx, hi, lo)` | 0x001E~0x0035 |

### 关键实现

**① 等级判定在 C++，QML 只上色**

```qml
function levelColor(lv) { return lv === 2 ? Theme.danger : (lv === 1 ? "#e6a23c" : Theme.success) }
```

- 功能：−1 失联灰、0 正常绿、1 注意橙、2 告警红。
- 原因：阈值在主板上（可现场改），QML 再判一次会出现"屏告警、主板不告警"。
- 数据流：`level` ← C++ 按阈值比较后的结果。

**② `stats()` 被绑定了 6 次**

```qml
property var sum: stats()   // 实际是在多个 Label 里直接调 stats()
```

- 功能：算最高/最低/平均/告警数，用于顶部汇总。
- 问题：一屏调 6 次，每次遍历 12 点；数据每秒变，等于每秒重算几十遍。规模小无感，但属于"绑定里做计算"的反模式（§9.2 #4）。
- 正确做法：先算一次存属性，其他绑定读属性。

**③ 历史弹窗打开才拉数据**

- 功能：`hist.open(id, name)` 时按当前点 id 拉 `daily(id, 30)` 与 `monthly(id, 3)`，存 `dayData/monData`；切"30 天/3 个月"只切显示。
- 原因：历史是低频需求，常驻轮询没意义；打开时拉一次即可。
- 数据流：`AppCore.history` → `QVariantList` → 弹窗内 `Repeater` 画表格 → 导出调 `exportTempHistory(id)`。

**④ 点卡片只在"在线"时进历史**

```qml
MouseArea { onClicked: { if (modelData.online !== false) hist.open(modelData.id, modelData.name) } }
```

- 原因：失联点没有历史可看，点进去只会得到空表，反而让人以为"这块没记录"。

**⑤ 顶部还有一个"导出全部"入口**

- 遍历 12 点调 `exportTempHistory(pts[i].id)`，一次生成全部历史报表。
- 原因：运维交接/月检要整柜数据，不想逐点导出 12 次。

**④ 失联点不显示 0℃**

- 功能：`online === false` 或 `level === -1` 时温度显示 `--`，卡片整体变灰。
- 原因：无线点掉线时寄存器常保持最后一次值或 0；显示 0 会让运维以为"温度正常"。

**已知问题**：`stats()` 重复计算；改名/配对弹窗只有输入校验，没有"地址是否重复"的预检。

---

<a id="toc-43"></a>
## 6.4 环境监控 `EnvMonitor.qml`（76 行）

**这一页干什么**：把环境量做成大数字卡——4 路温湿度常显，弧光、烟雾按接口 2 类型追加，同屏最多 5 张。

**为什么这么短**：所有字段都来自真实寄存器（0x0107~0x010A、0x0123、0x0124），没有寄存器的量（水浸、除湿机、过压）已删。页面只做"读列表 → 画卡片"，不需要交互。

### 界面与数据

```qml
Repeater {
    model: AppCore.subsys.envSensors      // 每项 {name,value,unit,online,alarm,key,opt}
    delegate: Rectangle {
        // opt: 0 常显；1 仅接口2=弧光；2 仅接口2=烟感。数字直接与 sensor2Type 比
        visible: modelData.opt === 0 || modelData.opt === AppCore.model.sensor2Type
        ...
    }
}
```

| 字段 | 含义 | 来源 |
|---|---|---|
| `value/unit` | 大数字与单位 | 0x0107~0x010A、0x0123/0x0124 |
| `online` | 在线 | 在线位 |
| `alarm` | 越限 | 主板判断 |
| `opt` | 显隐条件：0 常显 / 1 仅弧光 / 2 仅烟感 | C++ 组装时按接口类型给 |

**实现梳理**：

- **按 `opt` 显隐**：接口 2 配成弧光时才显示弧光卡，配成烟感时才显示烟雾卡；否则出现"没有传感器却有读数"的假象。
- **大数字格式化**：温度一位小数、湿度整数、弧光两位小数；单位单独一个 Label，字号小，不跟着数字放大。
- **未在线**：数字变 `--`、单位保留、卡片降透明度。

**设计原因**：环境量是"扫一眼"的信息，不需要趋势和交互；做成大数字比表格更适合 7 寸屏 1 米外阅读。

---

<a id="toc-44"></a>
## 6.5 视频监控 `VideoPage.qml`（219 行）

**这一页干什么**：两路柜内 IPC 上屏；事件触发短录；抓图；改录像时长；看存储占用。

**为什么不做 7×24 录像**：eMMC 只有 16 GB。策略是"事件触发"——有人操作柜内 / 遥控分闸 / 装置复归 / 挂牌·禁合 / 人体感应 → 两路同录一段（默认 2 分钟）；告警 → 触发后 8 秒（不含触发前画面，预录未实现）；保留最近 12 段且总量 ≤6 GB，超了循环覆盖最旧。


### 界面结构

```text
Page
└─ Flickable
   └─ ColumnLayout
      ├─ PageHeader「视频监控」
      ├─ AI 人脸检测（调试卡，交付前删）
      ├─ 通道1 卡片：标题 + 在线灯 + fps + VideoView
      ├─ 通道2 卡片：同上
      └─ 控制区：抓图 / 开始录像 / 录像时长 / 存储占用
```

### 数据流

| 显示 | 来源 | 刷新 |
|---|---|---|
| 通道名/地址/在线/录制中 | `AppCore.subsys.videoChannels`（`ch`） | `videoChanged` |
| 画面 | `VideoView { source: c.rtsp }`（`DDCJ.Video` 模块） | 内部线程推帧 |
| 有没有帧 | `VideoView.live` / `status` / `fps` / `testPattern` | 控件自身属性 |
| 存储占用 | `AppCore.subsys.storageInfo` | `fileChanged` |
| AI 调试指标 | `AppCore.inference` | 自身通知 |

### 关键实现

**① 在线灯看"有没有帧"，不看"配没配地址"**

```qml
color: vv.live ? Theme.success : "#b9c0c7"
text: vv.live ? (vv.fps.toFixed(0) + " fps") : "无信号"
```

- 功能：只有真的出帧才亮绿。
- 原因：RTSP 地址配了但网络不通/IP 错/摄像头断电时，"在线"会骗人。开发板上 IPC 未接时控件出彩条，所以另有 `testPattern` 角标写"测试画面（无 IPC）"，不冒充监控。

**② 视频控件按可见性启停**

```qml
VideoView {
    id: vv
    source: modelData.rtsp
    onVisibleChanged: visible ? start() : stop()
}
```

- 功能：控件可见才启管线，切走就停。
- 原因：两路 1080p 硬解常驻会挤占 NPU/内存；页面切走还拉流没有意义。
- 注意：`VideoView` 没有 `active` 属性，用的是 `start()/stop()`；写成 `active:` 不生效。

**③ 无帧遮罩**

- 功能：`!vv.live` 时在画面上盖一层半透明黑 + 文案（"无信号，检查网线/IP/供电"）。
- 原因：纯黑画面分不清"没信号"和"画面本来就是黑"。

**④ 抓图与录像**

```qml
Button { text: "抓图"; onClicked: AppCore.subsys.saveSnapshot(c.id) }
Button { text: c.rec ? "停止录像" : "开始录像"
         onClicked: c.rec ? AppCore.subsys.stopEventRecord(c.id)
                          : AppCore.subsys.startEventRecord(c.id, "手动") }
```

- 数据流：C++ 落盘 → `fileChanged` → 文件管理页出现新文件 → 再从那里导 U 盘。
- 为什么录像入口在页面上：现场需要"临时多录一段"的能力；但常规录像仍由事件触发，不靠人记得按。

**⑤ AI 调试卡（交付前删）**

- 功能：显示取帧来源、`lastInfo`、戴/未戴安全帽数、1:N 比对结果，以及"立即检测"按钮。
- 原因：联调时要一眼看出"模型在吃哪一路画面、有没有真推理"。
- 交付处理：**只删这张 UI 卡，不删 `InferenceManager`**（授权流程要用）。未装模型时明确写"未启用真推理"，不给假分数。

**已知问题**：调试卡待删；录像时长/存储阈值的文案与 C++ 常量需保持同步（改一处要改两处）。

---

# 第七部分 二级页面（功能菜单里的 9 页）

<a id="toc-45"></a>
## 7.1 局放监测 `PartialDischarge.qml`（108 行）

**功能**：三合一局放传感器的三个通道（AA 超声波 / TEV 地电波 / UHF 特高频），逐通道显示次数、幅值、均值、告警；下方 PRPD 图谱。

**数据流**：`AppCore.subsys.pdChannels`（每项 `id/tag/name/count/amp/mean/unit/alarm/level`）→ `Repeater` 三张卡。

**关键实现**：

- **单位不能统一**：三个通道物理量不同（dBμV / dBmV / dBm），单位跟着通道走，不能套一个。
- **PRPD 现在是指示数据**：`Math.random()` 画点，不是真实采样。真机由采集模块 `setPd(...)` 写入后，应按"相位-幅值"画（§9.2 #5）。
- 700 ms 定时器重绘，让图谱"活"；`running: page.visible`。

**为什么这样**：局放要看"有没有放电、多大量"，趋势图谱比数字直观；但真实 PRPD 需要原始相位数据，点表还没给，所以现阶段只能示意并明确标注。

---

<a id="toc-46"></a>
## 7.2 机械特性 `MechChar.qml`（167 行）

**功能**：监测断路器每次分合闸的电流、时长、速度，累计次数，画趋势，判断寿命。

**数据流**：`AppCore.subsys.mechRecords`（`time/op/current/duration/speed`）→ 最新一条大卡 + 最近 5 条列表 + 趋势 Canvas。

**关键实现**：

- 首次记录在 `mech[0]`，列表用 `Repeater` 取前 5。
- 趋势图 `Canvas` 的 `onPaint` 读 `mech`；`Component.onCompleted: requestPaint()` 只画一次。
- **缺陷**：新记录进来后 `Canvas` 不会自动重绘，页面也没定时器 → 图停留在旧数据，要等页面重建（§9.2 #5）。修复：`onMechChanged: canvas.requestPaint()`。

**为什么这样**：机械特性是"事后分析"，不需要秒级刷新；但趋势图不更新会让运维误判"最近没操作"。

---

<a id="toc-47"></a>
## 7.3 红外测温 `Infrared.qml`（107 行）

**功能**：把红外模块给的二维温度矩阵画成伪彩热图，给出最高温、平均温、色标。

**数据流**：`AppCore.subsys.infrared`（二维数组，行×列温度）→ `Canvas` 逐格填色；1000 ms 重绘。

**关键实现**：

- 每格按温度映射颜色（低=蓝、中=黄、高=红），画之前先求 `min/max` 定标。
- 空矩阵/全 0 时显示"无红外数据"，不画一片蓝（会像"全冷"）。
- 1000 ms 刷新：温度变化慢，更快没意义。

**已知问题**：菜单里没有入口（`urlMap` 有、`buildMenu` 没有），界面点不到（§9.2 #6）。原因是点表没有红外寄存器，页面只是预留。

---

<a id="toc-48"></a>
## 7.4 弧光保护 `ArcProtect.qml`（108 行）

**功能**：显示弧光强度（mW/cm²）、告警值、保护状态；仅当接口 2 = 弧光（1）时出现在菜单。

**数据流**：`AppCore.subsys.arcData`
- `[0]`：`label/value/unit/alarm`（当前强度）
- `[1]`：`value`（告警阈值，原始 1~1023）
- `[2]`：`value`（状态码）

**关键实现**：

- 强度用横向柱条 + 大数字，柱条长度按"当前/阈值"比例，超过 100% 截断并变红。
- 阈值单独一行，写"告警值：xxx"；不把阈值画进柱条刻度里，避免误读。
- 状态码翻成"正常 / 告警 / 传感器故障"。

**为什么独立一页**：弧光是"保护类"信息，和局放（监测类）不是一回事；接口 2 不配弧光时整页无数据，所以从菜单隐藏。

---

<a id="toc-49"></a>
## 7.5 事件记录 `EventLog.qml`（546 行）

**功能**：三层记录合一——屏侧事件列表、主板两个记录区（告警 0x0200 / 操作 0x0D00）、审计与操作轨迹。

**为什么这么大**：现场排障要回答三类问题："刚才发生了什么"（事件）、"主板记了什么"（记录区）、"这次操作卡在哪一步"（轨迹）。三者时间轴要对得上，所以放在同一页。

### 三层结构与数据源

| 层 | 内容 | 数据源 | 刷新 |
|---|---|---|---|
| 1 屏侧事件 | 时间/类型/描述/等级，可筛选 | `AppCore.subsys.events` | `eventsChanged` |
| 2 主板记录区 | 原始字 + 已解字段（布局未配时只显示原始） | `recordBlockInfo(0/1)` | 12 s 定时 |
| 3 审计/轨迹 | 审计统计 + 最近操作轨迹（可展开看每段耗时） | `auditStats()` / `opTraces(6)` | 8 s / 2.5 s |

### 关键实现

**① 主板记录区"没布局就只显示原始字"**

```qml
var r = AppCore.subsys.recordBlockInfo(which)
if (r.ok && r.hasFields) { ...按字段渲染... }
else { ...显示 r.records[i].raw 与"布局未配置"... }
```

- 原因：0x0200/0x0D00 的字段排布点表没给（缺口 Q7）。猜字段等于造假；只显示原始字，运维至少能对照点表手工读。

**② 出厂示例条目必须标"示例"**

- 数据里 `sim: true` 的行在时间/描述后加"示例"角标。
- 原因：板载区还没解包时列表里有演示数据，不标会被当成真实告警。

**③ 操作轨迹展示"卡在哪一步"**

```text
轨迹 #A17  禁止合闸 投入   face   10:03:22  总 1.42 s  ✔
  10:03:22.110 认证   人脸通过 0.98
  10:03:22.480 下发   线圈13 ← 1
  10:03:22.900 回执   ACK
  10:03:23.530 回读   无回读位，按已下发处理
```

- 数据源：`opTraces(6)`，每项 `id/action/auth/start/durMs/ok/open/stages[]`。
- 原因：现场问"我 10:03 按的挂牌到底怎么了"，看阶段耗时能直接分辨"没认证过 / 发不出去 / 发了没回 / 回了没生效"。

**④ 清记录要二次确认，清理是"一条命令、两处生效"**

```qml
// 确认后（QML 只发一条命令）：
if (clearDlg.isEvent) AppCore.model.clearEventLog();
else                  AppCore.model.clearOperationLog();
```

- 功能：清主板记录区（线圈 8 / 9）。
- 后续链路：C++ 下发成功后 `emit logsCleared(type)` → 屏侧把自己攒的那份列表也清掉。
- 原因：线圈 8/9 是瞬时命令，主板清了、屏侧列表不会自动清；不补这一步，用户点完"清除"看不到任何变化（10-28 反馈过）。**这一步在 C++ 侧完成，QML 只调一次。**

**已知问题**：示例条目待真布局替换；三条定时器在页面不可见时必须停（已按 `page.visible`）；导出筛选的边界（起止日期）需与后端一致。

---

<a id="toc-50"></a>
## 7.6 功能设置 `ParamSettings.qml`（315 行）

**功能**：改主板参数——通讯与显示、越限阈值、局放阈值、加热温控、系统与外设、对时、语音。全部写 0x0000~0x003B。

**数据流**：

| 方向 | 接口 | 说明 |
|---|---|---|
| 读 | `AppCore.subsys.settings`（22 键） | `settingsChanged` 后回填输入框 |
| 写 | `setSetting(k, v)` 改本地暂存 | 不立即下发 |
| 下发 | `applySettings()` | 逐项 0x06，0x10 批量禁用 |
| 回执 | `settingApplied(k,v)` / `controlFeedback` | 成功逐项提示，失败红条 |

### 关键实现

**① 密码门禁是页面级 `unlocked`**

```qml
property bool unlocked: false
Button { text: "解锁"; onClicked: unlockDlg.open() }
// 大部分输入与"应用"按钮：
enabled: unlocked
```

- 功能：未解锁时只能看、不能改。
- 原因：参数影响保护逻辑（阈值、波特率），不能让路过的人随手改。
- 漏洞（已知）：**时间设置与语音控制没有绑 `unlocked`**，未解锁也能写主板（§9.2 #2）。语音是有意的（现场要能静音），时间不是。

**② 输入校验在 QML，范围在 C++**

- `IntValidator` / `DoubleValidator` 限位置和范围；越界在输入时就被拒。
- 但最终合法性仍由 C++ 判（比如波特率只允许枚举值）；QML 校验只是"少发无效帧"。

**③ 批量下发要凑成一条审计**

- `applySettings` 把改过的项整理成数组交给 C++，逐项 0x06 下发；C++ 用 `BatchAgg` 汇总成**一条**审计，而不是"按一次按钮记十几条"。
- 原因：追溯时"按了一次却显示十几条"会被误读成操作了十几次。

**已知问题**：时间/语音未纳入门禁；0x003B 禁写、0x0F/0x10 不启用需与点表同步。

---

<a id="toc-51"></a>
## 7.7 人脸库 `FaceLibrary.qml`（158 行）

**功能**：展示已登记人员，支持录入（抓当前画面最大一张脸）与删除。

**数据流**：

| 操作 | 接口 | 结果 |
|---|---|---|
| 读库 | `AppCore.subsys.faceLib` | `id/name/role/faces/time` |
| 录入 | `enrollFaceAsync(name, role)` | `faceEnrollDone` → 成功刷新列表 |
| 删除 | `removeFace(id)` | `faceChanged` 刷新 |
| 库状态 | `faceInfo()` | 可用性、人数、阈值 |

**关键实现**：

- **录入是异步**：点"录入"后置忙态，结果由信号回来；失败按 `reason` 给具体建议（`no_frame` 查网线、`no_face` 别背光、`no_model` 模型未就绪）。
- **空库要有解释**：不是空白列表，而是"为什么空 + 怎么录 + 需要什么条件（正脸、光照、别戴帽）"。
- **删除二次确认**：删人不可恢复，确认框写清姓名与照片数。

**为什么不做"现场拍照上传"**：屏只有 7 寸、没有文件选择器；录入统一"抓当前画面最大脸"，减少操作路径。

---

<a id="toc-52"></a>
## 7.8 文件管理 `FileManager.qml`（405 行）

**功能**：浏览录像/图片/报表/配置，逐帧预览录像，导出到 U 盘，删除本机文件。

**为什么需要它**：板上所有产物（录像、抓图、报表、审计 CSV）最终都要靠 U 盘带走；现场没有 SSH。

### 结构

```text
顶部：分类 Tab（全部 / 录像 / 图片 / 报表 / 配置）+ 刷新按钮 + 存储行
列表：文件名 / 大小 / 时间 / 类型 / 操作（预览、导出、删除）
预览弹窗：逐帧图（requestPreview 异步抽帧）+ 帧计数 + 步长
```

### 数据流

| 动作 | 接口 | 后续 |
|---|---|---|
| 读列表 | `AppCore.subsys.fileList` | `fileChanged` |
| 手动刷新 | `refreshFiles()` | 重读目录 |
| 预览 | `requestPreview(name)` | `previewReady(name,data)` → 校验 name 再显示 |
| 导出 | `exportFile(name)` | `userNotify` → toast |
| 删除 | `deleteFile(name)` | 二次确认 → `fileChanged` |

### 关键实现

**① 预览必须异步且校验 `name`**

```qml
Connections {
    target: AppCore.subsys
    function onPreviewReady(name, data) {
        if (name !== fileDlg.fileName) return;   // 用户已换了一段录像，旧结果丢弃
        ...
    }
}
```

- 原因：抽帧起 gst 子进程，最长 20 秒；同步调用会按住 UI 和 Modbus 轮询。异步回来时用户可能已经换了文件，不校验就会"旧帧盖新片"。

**② 导出是唯一写 U 盘的地方**

- 全界面只有这里调 `exportFile`；导出成功提示"已导出，md5 一致"（后端校验）。
- 原因：把"写外部介质"收敛到一处，便于排查 U 盘未插/写保护/空间不足。

**③ 分类过滤在 QML**

- `fileList` 每项带 `type`，顶部 Tab 用 `tabIdx` 过滤出当前类。
- 原因：后端只维护一份真实文件列表，分类是视图层的事。
- 一个坑：过滤计数 `visCount` 不能直接绑 `typeTab.currentIndex`。页面构建时 TabBar 的 `currentIndex` 还没就绪，绑定会抛 `ReferenceError` 并被**永久打死**（之后切 Tab 不再刷新）。做法是用 Page 自己的 `property int tabIdx: 0` 中转，TabBar 的 `onCurrentIndexChanged` 再写 `tabIdx`。

**④ 删除按钮必须给死宽**

- 一行三个按钮（预览/导出/删除）时，只写 `fillWidth` 会把最后一个挤出屏幕（实测删除键被裁）。改为 `Layout.preferredWidth: 74`。

**已知问题**：删除不可撤销（只做二次确认，不做回收站）；预览帧率固定步长，长录像首帧可能不是操作瞬间。

---

<a id="toc-53"></a>
## 7.9 运行自检 `SystemCheck.qml`（212 行）

**功能**：把"这台屏现在能不能用"拆成五块（通信/时间/存储/可写性/服务），逐条给等级、值、一句话；再列"已知能力边界"。

**为什么需要它**：现场没有 SSH，出问题只能靠屏自述。自检页是唯一的"体检报告"。

### 数据流

```qml
property var check: ({ items: [], limits: [], level: 0, levelText: "检测中", stamp: "--:--:--" })
function refresh(manual) { check = AppCore.selfCheck(manual === true) }
Component.onCompleted: refresh(true)                 // 进页先跑一次完整检测（落日志）
Timer { interval: 3000; repeat: true; running: page.visible
        onTriggered: page.refresh(false) }            // 之后静默刷新，不刷日志
Button { text: "重新检测"; onClicked: page.refresh(true) }
```

`selfCheck(manual)` 返回：`items[]`（`group/name/value/level/note`）、`limits[]`、`level/levelText/stamp`。`manual=true`（点"重新检测"）会多落一条日志。

### 关键实现

**① 自检结果是快照，不是属性**

- 每 3 秒重跑一次，覆盖 `check`；没有"变更信号"可用。
- 原因：自检要探测文件系统、服务状态、写权限，做成实时属性代价太大。

**② 等级用颜色 + 一句话，不只给红绿**

- 每条都有 `note`："通信正常但用的是 Mock"、"存储剩余 1.2 GB，低于 2 GB 建议清理"。
- 原因：只给红灯，现场不知道下一步做什么。

**③ "已知能力边界"单列**

- 写清"没有红外寄存器 / 主板记录区布局未配置 / 遥控分闸无目标"等。
- 原因：这些不是故障，是还没接；混在告警里会让运维反复报修。

**④ 审计与存储的联动**

- 自检会读 `auditStats()` 的条数/体积，提示"审计库接近上限"。
- 原因：审计库涨满会拖慢写入，提前提示比事后失败好。

**已知问题**：3 秒重跑会重复探测文件系统，规模大时应加缓存；能力边界文案要与点表缺口同步（Q7/Q9 变化后要改）。

---

# 第八部分 跨页机制（所有页面共用的规则）

<a id="toc-54"></a>
## 8.1 状态怎么到界面

| 类型 | 写法 | 谁通知 | 页面要做什么 |
|---|---|---|---|
| map | `property var st: AppCore.model.deviceStatus` | `deviceStatusChanged` | 什么都不做，绑定自动重算 |
| list | `property var pts: AppCore.model.tempPoints` | `tempPointsChanged` | `Repeater` 自动重建 |
| 快照 | `property var check: AppCore.selfCheck(false)` | 无 | 自己定时重取 |
| 异步结果 | `Connections { function onXxxDone(r) }` | 信号 | 校验后再落地 |

<a id="toc-55"></a>
## 8.2 写操作怎么闭环

```text
页面点击 → slot（组帧 0x05/0x06）→ 等 ACK → 能回读的回读
  → controlFeedback(text, ok) → main.toast
  → 审计（终态一条）+ 轨迹（每段耗时）
```

三种结局的文案必须区分：**"已生效（已回读确认）" / "已下发，无回读位，请现场确认" / "主板未应答"**。把第三种写成"成功"就是造假。

<a id="toc-56"></a>
## 8.3 定时器总表

> **旧基线（重构前，仅供参考）**：下表按重构前基线整理；当前为 **18 页**，故"预建页面"一条的条件应为 `preloadIdx < 18`（旧表写 14）。

| 文件 | 间隔 | 用途 | 必须绑可见 |
|---|---|---|---|
| main | 1000 | 时钟 | 常驻 |
| main | 1000 | 熄屏计时 | 常驻 |
| main | 400 | 预建页面 | 条件 `preloadIdx < 18` |
| main | 2800 | toast 隐藏 | 事件驱动 |
| FaceAuthDialog | 600 / 800 / 500 | 扫描 / 停留 / 预览 | 弹层可见 |
| EventLog | 8000 / 2500 / 12000 | 审计 / 轨迹 / 板载区 | `page.visible` |
| SystemCheck | 3000 | 重跑自检 | `page.visible` |
| PartialDischarge | 700 | PRPD 重绘 | `page.visible` |
| Infrared | 1000 | 热图重绘 | `page.visible` |

手动刷新：FileManager（按钮）、TempMonitor 历史（打开弹窗时）。

<a id="toc-57"></a>
## 8.4 导航与界面切换

- 所有切换走 `goTo`；页面内跳转调 `AppCore.requestOpenSection(section)`（信号），由 `main` 统一执行。
- 切换只改 `Loader.visible`，不销毁页面 → 滚动位置、选中项、输入内容都保留。
- 二级页不在 `tabs` 里，底栏 `activeIndex = -1`，不高亮任何 Tab。

<a id="toc-58"></a>
## 8.5 认证链（再述关键点）

- 页面发 `requestFaceAuth(名, 码)`；弹层只证明身份；`main` 收到 `accepted` 才 `executeAuth(码, 方式)`。
- 动作码固定六个；页面传错不会执行。
- 认证方式进审计，事后可分"刷脸/密码"。

<a id="toc-59"></a>
## 8.6 异步三处与"结果过期"

| 异步 | 发起 | 结果 | 过期判断 |
|---|---|---|---|
| 人脸识别 | 600 ms 一次 | `faceRecognizeDone` | 已通过/弹层已关 |
| 人脸录入 | 点按钮 | `faceEnrollDone` | 忙态/弹层已关 |
| 录像抽帧 | 打开预览 | `previewReady(name,data)` | `name` 不是当前文件 |

套路：**发起置忙 → 信号回来 → 先校验是不是我要的那次 → 再落地**。

<a id="toc-60"></a>
## 8.7 "不造假"的八处

| 场景 | 做法 |
|---|---|
| 温湿度未接 | `-- ℃`，状态"未接" |
| IPC 未接但出彩条 | 角标"测试画面（无 IPC）" |
| 示例事件 | 标"示例" |
| 无回读位 | "已下发…请现场确认" |
| AI 未装模型 | "未启用真推理"，不给分数 |
| 人脸库为空 | 解释原因 + 怎么录 |
| 板载记录（告警区）未解包 | 只显示原始字；**操作区**自 2026-12-11 已解包（`dt6` 年两位 + 操作类型高低字节 → "照明熄灭"） |
| 能力缺口 | 单列"已知能力边界" |

<a id="toc-61"></a>
## 8.8 性能注意五点

1. 整块 map 每秒替换 → 全页重算；点数上千要改逐字段通知。
2. 绑定里别做重计算（`TempMonitor.stats()` 一屏 6 次）。
3. `Canvas` 不自动重绘（`MechChar` 趋势图）。
4. `TextMetrics` 防 `Binding loop`（toast 宽度）。
5. 常驻页面的定时器必须 `running: page.visible`。

---

# 第九部分 改动指南与遗留问题

<a id="toc-62"></a>
## 9.1 常见改动落点

| 想改什么 | 改哪里 | 同步 |
|---|---|---|
| 主题色/字号 | C++ 注入的 `Theme` | 页面局部色逐页搜 |
| 页头样式 | `components/PageHeader.qml` | 逐页替换手写标题 |
| 加页面 | 新建 `pages/X.qml` → `pageUrls` → `urlMap` → `buildMenu` | 索引文档 |
| 加一级 Tab | `main.tabs` + `BottomNav` 内联数组 + `urlMap` | 三处同名同序 |
| 加字段 | C++ map 组装 + `emit xxxChanged` | 附录 C |
| 加写操作 | `SwitchBoardModel`/`SubsystemModel` 的 slot | 高风险走 `executeAuth` |
| 加定时刷新 | 页面内 `Timer { running: page.visible }` | 不要放 main |
| 查通信通道 | 装置状态页标题右侧 `endpointText()` | 联调第一眼 |

<a id="toc-63"></a>
## 9.2 遗留问题（10 条）

| # | 问题 | 位置 | 影响 | 建议 |
|---|---|---|---|---|
| 1 | 遥控分闸空壳：无下发目标，一帧不发，按钮最显眼 | `PrimaryDiagram` / `remoteTrip` | 交付可见的功能缺失 | 补点表或删按钮（Q9） |
| 2 | 时间/语音未纳入密码门禁 | `ParamSettings` | 未解锁也能写主板 | 统一 `enabled: unlocked` 或说明豁免 |
| 3 | 卡 5 `Switch.checked` 既绑定又反向写 | `DeviceStatus` | 多次切换后显示不一致 | 只显示或用 `Binding` |
| 4 | `stats()` 在绑定里调 6 次 | `TempMonitor` | 每秒几十次遍历 | 算一次存属性 |
| 5 | 局放 PRPD 用随机示意；机械趋势不重绘 | `PartialDischarge` / `MechChar` | 图不是真实/不更新 | 接真实采样 + `requestPaint()` |
| 6 | 红外页不在菜单 | `main` / `Infrared` | 界面不可达 | 加菜单或删页 |
| 7 | `PageHeader` 只有 6 页用 | 多页 | 改标题要动多处 | 逐页替换 |
| 8 | `BottomNav` 与 `tabs` 两份栏目名 | `BottomNav` | 改一处忘另一处会错位 | 由 main 传 model |
| 9 | 视频页 AI 调试卡 | `VideoPage` | 交付界面带调试信息 | 删 UI，保留 C++ |
| 10 | 事件列表示例条目 | `EventLog` | 可能被误认真实 | 已标"示例"，待 Q7 替换 |

---

# 附录 A 常用写法（一页速查）

| 写法 | 含义 | 本项目例子 |
|---|---|---|
| `property var x: 表达式` | 声明属性并绑定 | `st`、`pts`、`check` |
| `:` vs `=` | `:` 绑定（自动重算）；`=` 赋值（断开绑定） | `text: st.comm ? ...` |
| `id: foo` | 文件内引用名 | `page`、`sv`、`dlg` |
| `signal x(int i)` | 声明信号 | `BottomNav.nav` |
| `onXxx: function(...)` | 接信号 | `onNav`、`onClicked` |
| `Connections { target: ... }` | 跨对象接信号 | `AppCore.model` 的三组 |
| `a ? b : c` | 三元 | 状态上色 |
| `a === b` / `a !== b` | 严格比较 | `comm === false` |
| `a && b` / `a \|\| b` | 短路与/或 | 兜底默认值 |
| `x.toFixed(n)` | 保留小数 | 温度一位小数 |

---

# 附录 B C++ ↔ QML 接口全表

> **一个关键机制**：QML 里写 `AppCore.requestFaceAuth(a, b)`，不是"调用一个函数"，而是**发射 `AppCore` 的 `requestFaceAuth` 信号**。信号在 QML 里可以像函数一样调用（参数就是信号参数），`main.qml` 的 `Connections` 接住它。`requestOpenSection`、`activity` 同理。
>
> 相反，`public slots` 和 `Q_INVOKABLE` 才是"真调用"，有返回值。

<a id="toc-64"></a>
## B.1 `AppCore`

| 成员                                   | 种类          | 类型/签名                        | 说明                       |
| ------------------------------------ | ----------- | ---------------------------- | ------------------------ |
| `model`                              | 属性          | `SwitchBoardModel*`，CONSTANT | 实时数据 + 低风险动作             |
| `modbus`                             | 属性          | `ModbusManager*`，CONSTANT    | 通信通道                     |
| `inference`                          | 属性          | `InferenceManager*`，CONSTANT | AI 调试指标                  |
| `subsys`                             | 属性          | `SubsystemModel*`，CONSTANT   | 页面级数据 + 导出/人脸/文件         |
| `history`                            | 属性          | `HistoryStore*`，CONSTANT     | 温度历史                     |
| `audit`                              | 属性          | `AuditLog*`，CONSTANT         | 审计库                      |
| `requestFaceAuth(operation, action)` | **信号**      | `(QString, QString)`         | 页面请求认证（QML 发射）           |
| `requestOpenSection(section)`        | **信号**      | `(QString)`                  | 页面请求跳转（QML 发射）           |
| `activity()`                         | **信号**      | `()`                         | 任意操作 → 复位熄屏              |
| `executeAuth(action, method)`        | slot        | `(QString, QString="")`      | 认证通过后执行动作；`method` 只用于审计 |
| `selfCheck(manual)`                  | Q_INVOKABLE | `QVariantMap (bool=false)`   | 整机自检                     |
| `auditStats()`                       | Q_INVOKABLE | `QVariantMap`                | 审计统计                     |
| `exportAudit(from, to)`              | Q_INVOKABLE | `QString (QString, QString)` | 导出 CSV，返回提示文字            |
| `maintainAudit()`                    | Q_INVOKABLE | `int`                        | 手动跑一次保留策略                |
| `clearAudit()`                       | Q_INVOKABLE | `int`                        | 清空审计库，返回删除条数             |
| `opTraces(n)`                        | Q_INVOKABLE | `QVariantList (int=10)`      | 最近 n 条操作轨迹               |
| `startAll()`                         | slot        | `()`                         | 启动所有子系统                  |
| `notifyActivity()`                   | slot        | `()`                         | 复位熄屏计时                   |

<a id="toc-65"></a>
## B.2 `SwitchBoardModel`（`AppCore.model`）

### 属性

| 属性               | 类型             | 通知信号                    | 说明              |
| ---------------- | -------------- | ----------------------- | --------------- |
| `deviceStatus`   | `QVariantMap`  | `deviceStatusChanged`   | 装置状态整表          |
| `tempPoints`     | `QVariantList` | `tempPointsChanged`     | 12 个测温点         |
| `primaryDiagram` | `QVariantMap`  | `primaryDiagramChanged` | 一次图             |
| `control`        | `QVariantMap`  | `controlChanged`        | 参数/模式/掩码整表      |
| `sensor2Type`    | int            | `controlChanged`        | 接口2 类型（0/1/2/3） |
| `adminCode`      | int            | `controlChanged`        | 管理员密码           |
| `backlightMin`   | int            | `controlChanged`        | 背光延时分钟          |
| `controlEnabled` | bool           | `controlChanged`        | 操作总许可           |
| `listingUnknown` | bool           | `controlChanged`        | 挂牌来源不明          |
| `humanPresent`   | bool           | `deviceStatusChanged`   | 人体感应            |
| `boardClock`     | QString        | `deviceStatusChanged`   | 主板时钟            |
| `softVer`        | QString        | `controlChanged`        | 软件版本            |

### 方法

| 成员                                                     | 种类          | 签名               | 说明                  |
| ------------------------------------------------------ | ----------- | ---------------- | ------------------- |
| `verifyPassword(pwd)`                                  | Q_INVOKABLE | `bool (QString)` | 与 0x0039 比对         |
| `pointOnline(idx)`                                     | Q_INVOKABLE | `bool (int)`     | 某测点是否在线             |
| `setManualOutput(idx,on)`                              | slot        | `(int,bool)`     | 手动开/关 0~4           |
| `setAutoMode(idx,on)`                                  | slot        | `(int,bool)`     | 自动/手动 0~3           |
| `setControlInterface(on)`                              | slot        | `(bool)`         | 0x0037              |
| `clearEventLog()` / `clearOperationLog()`              | slot        | `()`             | 线圈 8 / 9            |
| `syncTimeToBoard()`                                    | slot        | `()`             | 写 0x000D~0x0012     |
| `voiceCommand(cmd)`                                    | slot        | `(int)`          | 0~7                 |
| `setBacklightMin(v)`                                   | slot        | `(int)`          | 0x0038              |
| `setSensor2Type(t)`                                    | slot        | `(int)`          | 0x0019              |
| `setAdminCode(code)`                                   | slot        | `(int)`          | 0x0039              |
| `pairWirelessPoint(idx,hi,lo)`                         | slot        | `(int,int,int)`  | 0x001E~0x0035       |
| `setTempName(id,name)`                                 | slot        | `(int,QString)`  | 屏侧改名                |
| `deviceReset()`                                        | slot        | `()`             | 线圈 7                |
| `remoteTrip()`                                         | slot        | `()`             | 遥控分闸（空壳）            |
| `setNoClose(on)` / `setListing(on)` / `runSelfCheck()` | slot        | `(bool)` / `()`  | 高风险，经 `executeAuth` |

### 信号

| 信号                          | 参数               | 谁接                                              |
| --------------------------- | ---------------- | ----------------------------------------------- |
| `deviceStatusChanged`       | —                | 所有绑 `deviceStatus` 的页面 + `main.qml`             |
| `tempPointsChanged`         | —                | `TempMonitor`                                   |
| `primaryDiagramChanged`     | —                | `PrimaryDiagram`                                |
| `controlChanged`            | —                | `main.qml`（重建菜单）、`DeviceStatus`、`ParamSettings` |
| `controlFeedback(text, ok)` | `(QString,bool)` | `main.qml` → toast                              |
| `operationOccurred(reason)` | `QString`        | 录像触发                                            |
| `alarmRaised(what)`         | `QString`        | 告警短录                                            |
| `operationLogged(text)`     | `QString`        | 操作记录                                            |
| `logsCleared(type)`         | `int`            | 清列表                                             |

<a id="toc-66"></a>
## B.3 `SubsystemModel`（`AppCore.subsys`）

### 属性

| 属性              | 类型                 | 通知                | 用于页面      |
| --------------- | ------------------ | ----------------- | --------- |
| `pdChannels`    | `QVariantList`     | `pdChanged`       | 局放        |
| `events`        | `QVariantList`     | `eventsChanged`   | 事件记录      |
| `videoChannels` | `QVariantList`     | `videoChanged`    | 视频        |
| `envSensors`    | `QVariantList`     | `envChanged`      | 环境        |
| `mechRecords`   | `QVariantList`     | `mechChanged`     | 机械特性      |
| `arcData`       | `QVariantList`     | `arcChanged`      | 弧光        |
| `infrared`      | `QVariantList`（二维） | `infraredChanged` | 红外        |
| `faceLib`       | `QVariantList`     | `faceChanged`     | 人脸库       |
| `fileList`      | `QVariantList`     | `fileChanged`     | 文件管理      |
| `settings`      | `QVariantMap`      | `settingsChanged` | 功能设置、装置状态 |
| `storageInfo`   | `QString`          | `fileChanged`     | 视频页存储行    |

### 方法（QML 实际调用的）

| 成员                                                                | 种类          | 签名                        | 说明             |
| ----------------------------------------------------------------- | ----------- | ------------------------- | -------------- |
| `requestPreview(name)`                                            | Q_INVOKABLE | `void`                    | 异步抽帧           |
| `previewReady(name,data)`                                         | 信号          | `(QString,QVariantMap)`   | 抽帧结果           |
| `recordBlockInfo(which)`                                          | Q_INVOKABLE | `QVariantMap (int)`       | 0=告警区 1=操作区    |
| `reloadRecordLayout()`                                            | Q_INVOKABLE | `QString`                 | 重载布局，返回提示      |
| `faceInfo()`                                                      | Q_INVOKABLE | `QVariantMap`             | 库状态            |
| `enrollFace(name,role,photo,embedding)`                           | Q_INVOKABLE | `QString`                 | 底层入库（QML 不用）   |
| `matchFace(embedding)`                                            | Q_INVOKABLE | `QVariantMap`             | 1:N 比对（QML 不用） |
| `setFaceThreshold(v)`                                             | Q_INVOKABLE | `QString`                 | 改阈值            |
| `captureFace()` / `recognizeFace()` / `enrollFaceFromCamera(...)` | Q_INVOKABLE | `QVariantMap` / `QString` | **同步版，界面不用**   |
| `recognizeFaceAsync()`                                            | Q_INVOKABLE | `void`                    | 异步识别           |
| `enrollFaceAsync(name,role)`                                      | Q_INVOKABLE | `void`                    | 异步录入           |
| `faceWarmStart()` / `faceWarmStop()`                              | Q_INVOKABLE | `void`                    | 预热/停预热         |
| `faceRecognizeDone(result)`                                       | 信号          | `QVariantMap`             | 识别结果           |
| `faceEnrollDone(result)`                                          | 信号          | `QVariantMap`             | 录入结果           |
| `setSetting(k,v)`                                                 | slot        | `(QString,QVariant)`      | 改一个参数          |
| `applySettings()`                                                 | slot        | `()`                      | 批量下发           |
| `refreshVideo()`                                                  | slot        | `()`                      | 刷新视频通道         |
| `startEventRecord(ch,reason)` / `stopEventRecord(ch)`             | slot        | `(int,QString)` / `(int)` | 事件录像           |
| `saveSnapshot(ch)`                                                | slot        | `(int)`                   | 抓图             |
| `setRecordLen(text)`                                              | slot        | `(QString)`               | 录像时长           |
| `refreshFiles()`                                                  | slot        | `()`                      | 重读文件列表         |
| `exportFile(name)`                                                | slot        | `(QString)`               | 导出到 U 盘        |
| `deleteFile(name)`                                                | slot        | `(QString)`               | 删除本机文件         |
| `loadFaceLib()`                                                   | slot        | `()`                      | 重读人脸库          |
| `removeFace(id)`                                                  | slot        | `(int)`                   | 删人             |
| `exportEvents(filter)`                                            | slot        | `QString (QString)`       | 导出事件报表         |
| `exportTempHistory(id)`                                           | slot        | `QString (int)`           | 导出温度历史         |
| `addEvent(e)` / `clearLocalEvents(type)`                          | slot        | `(QVariantMap)` / `(int)` | 屏侧列表维护         |
| `setPd/setMech/setEnvValues/applyRecordBlock`                     | slot        | 驱动用                       | 真机采集写入         |
| `recordBlockChanged()`                                            | 信号          | `()`                      | 记录区有新内容        |
| `settingApplied(k,v)`                                             | 信号          | `(QString,QVariant)`      | 单项下发成功         |
| `userNotify(text,ok)`                                             | 信号          | `(QString,bool)`          | 屏侧提示           |

<a id="toc-67"></a>
## B.4 其余四个子对象

| 对象                  | 成员                                                                | 说明                                  |
| ------------------- | ----------------------------------------------------------------- | ----------------------------------- |
| `AppCore.history`   | `daily(pointId, days)`                                            | 返回 `[{date,max,min,avg}]`           |
|                     | `monthly(pointId, months)`                                        | 同上，按月                               |
| `AppCore.inference` | `available` / `sim`                                               | 模型是否可用 / 是否在模拟                      |
|                     | `sourceDesc`                                                      | 取帧来源描述                              |
|                     | `faceCount` / `bestScore`                                         | 检出人脸数 / 最高相似度                       |
|                     | `helmetOk` / `helmetNo`                                           | 戴/未戴安全帽                             |
|                     | `lastInfo`                                                        | 上次推理一句话                             |
|                     | `compareInfo`                                                     | 1:N 比对结果文字                          |
|                     | `detectNow()`                                                     | 立即检测一次                              |
| `AppCore.audit`     | `count` / `stats()` / `exportCsv()` / `purgeAll()` / `maintain()` | QML 主要通过 `AppCore.auditStats()` 间接用 |
|                     | `appended()`                                                      | 有新审计时发                              |
| `AppCore.modbus`    | `endpointText()`                                                  | 当前通道描述（rtu:/tcp:/mock）              |
|                     | `diagnose()`                                                      | 通信诊断文字                              |

<a id="toc-68"></a>
## B.5 `VideoView`（`import DDCJ.Video 1.0`）

| 成员                   | 类型         | 说明            |
| -------------------- | ---------- | ------------- |
| `source`             | string     | RTSP 地址，空=不拉流 |
| `rotate`             | int        | 0 / 180       |
| `live`               | bool（只读）   | 是否真的有帧        |
| `status`             | string（只读） | 状态文字（"无信号…"）  |
| `fps`                | real（只读）   | 实测帧率          |
| `testPattern`        | bool（只读）   | 是否彩条          |
| `start()` / `stop()` | 方法         | 启停管线（幂等）      |

<a id="toc-69"></a>
## B.6 全局量与 `Theme`

| 名字                              | 类型         | 值/说明           |
| ------------------------------- | ---------- | -------------- |
| `AppCore`                       | `AppCore*` | 见上             |
| `Theme`                         | map        | 12 个键，见 `main.cpp` 注入的 Theme（12 键） |
| `screenAvailW` / `screenAvailH` | int        | 可用屏幕宽/高        |
| `AiCameraView`（C++ 类型）        | 自绘组件       | 认证弹层实时帧（每 66 ms 画最新帧） |
| `DDCJ.Video`                    | 模块         | 注册 `VideoView` |

---

# 附录 C 字段字典（每个 map/list 的每个键）

<a id="toc-70"></a>
## C.1 `deviceStatus`（`AppCore.model.deviceStatus`）

| 键                 | 类型     | 含义                         | 寄存器                  |
| ----------------- | ------ | -------------------------- | -------------------- |
| `temp1` / `temp2` | real   | 断路器室 / 电缆室温度 ℃             | 0x0107 / 0x0109（÷10） |
| `hum1` / `hum2`   | int    | 湿度 %RH                     | 0x0108 / 0x010A      |
| `almT1` / `almH1` | bool   | 1 路温度 / 湿度越限               | 0x0102               |
| `almT2` / `almH2` | bool   | 2 路温度 / 湿度越限               | 0x0102               |
| `heat1` / `heat2` | bool   | 加热1 / 加热2 继电器闭合            | 线圈 1/2 回读            |
| `fan`             | bool   | 排风                         | 线圈 4                 |
| `dehumid`         | bool   | 除湿                         | 线圈 3                 |
| `light`           | bool   | 照明                         | 线圈 5                 |
| `alarm`           | bool   | 告警输出                       | 线圈 6                 |
| `lockClosed`      | bool   | 带电闭锁触点                     | 0x0106               |
| `lockAction`      | bool   | 闭锁继电器动作                    | 线圈                   |
| `comm`            | bool   | 通信正常                       | 通信状态                 |
| `inClose`         | bool   | 合位                         | 0x0101               |
| `inOpen`          | bool   | 分位                         | 0x0101               |
| `inTest`          | bool   | 试验位置                       | 0x0101               |
| `inWork`          | bool   | 工作位置                       | 0x0101               |
| `inEarth`         | bool   | 接地刀合                       | 0x0101               |
| `inStore`         | bool   | 已储能                        | 0x0101               |
| `inSpare`         | bool   | 备用                         | 0x0101               |
| `pWireless`       | bool   | 无线测温在线                     | 0x0106               |
| `pWsd1` / `pWsd2` | bool   | 温湿度1 / 2 在线                | 0x0106               |
| `pArc`            | bool   | 弧光在线                       | 0x0106               |
| `pPd`             | bool   | 局放在线                       | 0x0106               |
| `pSmoke`          | bool   | 烟感在线                       | 0x0106               |
| `pTouch`          | bool   | 触摸屏在线                      | 0x0106               |
| `pVoice`          | bool   | 语音在线                       | 0x0106               |
| `pHuman`          | bool   | 人体感应                       | 0x0106               |
| `boardClock`      | string | 主板时钟 `yyyy-MM-dd HH:mm:ss` | 0x003A               |

<a id="toc-71"></a>
## C.2 `control`（`AppCore.model.control`）

| 键                         | 类型     | 含义                                         | 寄存器      |
| ------------------------- | ------ | ------------------------------------------ | -------- |
| `autoHeat1` / `autoHeat2` | bool   | 加热1/2 自动模式                                 | 0x0018   |
| `autoDehum`               | bool   | 除湿自动                                       | 0x0018   |
| `autoFan`                 | bool   | 排风自动                                       | 0x0018   |
| `sensor2Type`             | int    | 接口2：0 不用 / 1 弧光 / 2 烟感 / 3 机械特性            | 0x0019   |
| `listingState`            | int    | 挂牌：0 停电 / 1 送电 / 2 已接地 / 3 禁止合闸有人操作 / 4 未知 | 0x0104   |
| `noClose`                 | bool   | 禁止合闸已投入（屏侧掩码）                              | 线圈 13    |
| `listed`                  | bool   | 已挂牌（屏侧掩码）                                  | 线圈 14    |
| `noCloseVerified`         | bool   | 禁止合闸是否经回读确认                                | 屏侧       |
| `controlEnabled`          | bool   | 操作总许可                                      | 屏侧+C++   |
| `backlightMin`            | int    | 背光延时 min（0=常亮）                             | 0x0038   |
| `adminCode`               | int    | 管理员密码 1~9999                               | 0x0039   |
| `softVer`                 | string | 软件版本                                       | 0x0000 区 |
| `moduleAddr`              | int    | 模块地址 1~247                                 | 0x0000   |
| `baud`                    | int    | 对外 485 波特率                                 | 0x0001   |

<a id="toc-72"></a>
## C.3 `primaryDiagram`

| 键              | 类型   | 含义                   |
| -------------- | ---- | -------------------- |
| `breaker`      | bool | 断路器合位（true=合）        |
| `breakerState` | int  | 0 分 / 1 合 / 2 未知     |
| `handcart`     | int  | 0 工作位 / 1 试验位 / 2 中间 |
| `earth`        | bool | 接地刀合                 |
| `store`        | bool | 已储能                  |
| `live`         | bool | 高压带电                 |

<a id="toc-73"></a>
## C.4 `tempPoints[i]`

| 键        | 类型     | 含义                         |
| -------- | ------ | -------------------------- |
| `id`     | int    | 1~12                       |
| `tag`    | string | `A1`~`C4`                  |
| `name`   | string | 上触臂/下触臂/母线/电缆出线 + 相        |
| `phase`  | string | `"A"` / `"B"` / `"C"`      |
| `t`      | real   | 温度 ℃                       |
| `online` | bool   | 在线（>300 s 无数据判失联）          |
| `level`  | int    | −1 失联 / 0 正常 / 1 注意 / 2 告警 |

<a id="toc-74"></a>
## C.5 `envSensors[i]`

| 键        | 类型     | 含义                             |
| -------- | ------ | ------------------------------ |
| `name`   | string | 名称                             |
| `value`  | real   | 数值                             |
| `unit`   | string | `℃` / `%RH` / `mW/cm²` / `ppm` |
| `online` | bool   | 在线                             |
| `alarm`  | bool   | 越限                             |
| `key`    | string | 内部键                            |
| `opt`    | int    | 0 常显 / 1 仅弧光 / 2 仅烟感           |

<a id="toc-75"></a>
## C.6 `pdChannels[i]`

| 键       | 类型     | 含义                      |
| ------- | ------ | ----------------------- |
| `id`    | int    | 1~3                     |
| `tag`   | string | `AA` / `TEV` / `UHF`    |
| `name`  | string | 通道名                     |
| `count` | int    | 放电次数                    |
| `amp`   | real   | 幅值                      |
| `mean`  | real   | 均值                      |
| `unit`  | string | `dBμV` / `dBmV` / `dBm` |
| `alarm` | bool   | 告警                      |
| `level` | int    | 0/1/2                   |

<a id="toc-76"></a>
## C.7 `mechRecords[i]`

| 键          | 类型     | 含义              |
| ---------- | ------ | --------------- |
| `time`     | string | 时间              |
| `op`       | string | `"合闸"` / `"分闸"` |
| `current`  | real   | 电流 A            |
| `duration` | int    | 时长 ms           |
| `speed`    | real   | 速度 m/s          |

<a id="toc-77"></a>
## C.8 `arcData`

| 下标    | 键               | 类型     | 含义             |
| ----- | --------------- | ------ | -------------- |
| `[0]` | `label`         | string | "弧光强度"         |
|       | `value`         | real   | mW/cm²         |
|       | `unit`          | string | `mW/cm²`       |
|       | `alarm`         | bool   | 是否告警           |
|       | `bar` / `ratio` | real   | 柱条比例（QML 未用）   |
| `[1]` | `value`         | real   | 告警值（原始 1~1023） |
| `[2]` | `value`         | int    | 状态码            |

<a id="toc-78"></a>
## C.9 `videoChannels[i]`

| 键        | 类型     | 含义             |
| -------- | ------ | -------------- |
| `id`     | int    | 通道号            |
| `name`   | string | 通道名            |
| `rtsp`   | string | RTSP 地址（空=未接入） |
| `online` | bool   | 配置了地址          |
| `rec`    | bool   | 正在录像           |
| `rotate` | int    | 0 / 180        |
| `note`   | string | 录制时可能带"测试画面"   |

<a id="toc-79"></a>
## C.10 `events[i]`

| 键       | 类型     | 含义          |
| ------- | ------ | ----------- |
| `time`  | string | 时间          |
| `type`  | int    | 0 告警 / 1 操作 |
| `text`  | string | 描述          |
| `value` | string | 附带值（可空）     |
| `level` | int    | 0/1/2       |
| `sim`   | bool   | 示例条目        |

<a id="toc-80"></a>
## C.11 `fileList[i]`

| 键      | 类型     | 含义                     |
| ------ | ------ | ---------------------- |
| `name` | string | 文件名（导出/删除用）            |
| `size` | string | 人类可读大小                 |
| `time` | string | 生成时间                   |
| `type` | string | 录像 / 图片 / 报表 / 配置 / 数据 |
| `path` | string | 真实路径（空=无实体）            |
| `sim`  | bool   | 内容是否测试画面               |

<a id="toc-81"></a>
## C.12 `faceLib[i]`

| 键       | 类型     | 含义       |
| ------- | ------ | -------- |
| `id`    | int    | 人员 id    |
| `name`  | string | 姓名       |
| `role`  | string | 管理员 / 运维 |
| `faces` | int    | 照片张数     |
| `time`  | string | 登记时间     |
|         |        |          |

<a id="toc-82"></a>
## C.13 `settings`

见 7.6 功能设置页的 22 键表。

<a id="toc-83"></a>
## C.14 `recordBlockInfo(which)`

| 键                           | 类型     | 含义                              |
| --------------------------- | ------ | ------------------------------- |
| `which`                     | int    | 0 告警 / 1 操作                     |
| `title`                     | string | "告警事件区 0x0200" / "操作记录区 0x0D00" |
| `seen`                      | bool   | 是否读到过                           |
| `ok`                        | bool   | 是否成功解包                          |
| `error`                     | string | 失败原因                            |
| `source`                    | string | 布局来源（builtin / 文件名）             |
| `totalWords`                | int    | 区总字数（161 / 141）                 |
| `recordWords`               | int    | 每条字数（8 / 7）                     |
| `maxRecords`                | int    | 容量（20）                          |
| `hasFields`                 | bool   | 布局是否带字段定义                       |
| `rawWords`                  | int    | 已读字数                            |
| `truncated`                 | bool   | 是否只读到一部分                        |
| `countKnown`                | bool   | 条数是否可信                          |
| `countRaw`                  | int    | 原始条数字                           |
| `count`                     | int    | 有效条数                            |
| `records[i].idx`            | int    | 第几条（1 起）                        |
| `records[i].raw`            | string | 原始十六进制字                         |
| `records[i].values[j].name` | string | 字段名                             |
| `records[i].values[j].text` | string | 字段值（人话）                         |

<a id="toc-84"></a>
## C.15 `selfCheck()`

| 键                | 类型       | 含义                 |
| ---------------- | -------- | ------------------ |
| `items[i].group` | string   | 分组（通信/时间/存储/可写/服务） |
| `items[i].name`  | string   | 条目名                |
| `items[i].value` | string   | 当前值（已格式化）          |
| `items[i].level` | int      | 0/1/2              |
| `items[i].note`  | string   | 一句话说明              |
| `limits`         | string[] | 能力边界文案             |
| `level`          | int      | 总体等级               |
| `levelText`      | string   | 总体结论               |
| `stamp`          | string   | 检测时刻               |

<a id="toc-85"></a>
## C.16 `auditStats()`

| 键                   | 类型     | 含义        |
| ------------------- | ------ | --------- |
| `ready`             | bool   | 库是否打开     |
| `path`              | string | 库路径       |
| `rows`              | int    | 条数        |
| `bytes`             | int    | 字节数       |
| `days`              | int    | 保留天数（730） |
| `maxMB`             | int    | 体积上限（200） |
| `oldest` / `newest` | string | 最早 / 最新时间 |

<a id="toc-86"></a>
## C.17 `opTraces(n)[i]`

| 键                  | 类型     | 含义                      |
| ------------------ | ------ | ----------------------- |
| `id`               | string | 轨迹号                     |
| `action`           | string | 动作名                     |
| `auth`             | string | `face` / `password` / 空 |
| `start`            | string | 开始时间                    |
| `durMs`            | int    | 总耗时                     |
| `ok`               | bool   | 成功                      |
| `open`             | bool   | 仍在执行                    |
| `stages[j].t`      | string | 阶段时刻                    |
| `stages[j].phase`  | string | 阶段名（认证/动作/下发/回执/回读/审计）  |
| `stages[j].detail` | string | 细节                      |
| `stages[j].ok`     | bool   | 该阶段是否正常                 |

<a id="toc-87"></a>
## C.18 人脸结果

`faceRecognizeDone(r)`：

| 键           | 类型     | 含义            |
| ----------- | ------ | ------------- |
| `ok`        | bool   | 是否认出          |
| `name`      | string | 人名（可能空）       |
| `score`     | real   | 相似度 0~1       |
| `threshold` | real   | 阈值（默认 0.95）   |
| `reason`    | string | 失败码（见 3.4 识别结果处理） |
| `detail`    | string | 失败细节          |

`faceEnrollDone(r)`：`ok` / `reason` / `detail` / `name` / `photo` / `faces`。

<a id="toc-88"></a>
## C.19 `previewReady(name, data)`

| 键         | 类型       | 含义       |
| --------- | -------- | -------- |
| `ok`      | bool     | 是否成功     |
| `stepSec` | int      | 每几秒一帧（5） |
| `frames`  | string[] | 帧图片 URL  |
| `count`   | int      | 帧数       |
| `error`   | string   | 失败原因     |
| `log`     | string   | 失败日志尾巴   |

---

# 附录 D 21 个文件清单（**重构前基线快照**：行数与合计 4006 只对应 11-27 前的代码结构；当前 53 个 / 8159 行见 §0.10）

| #  | 文件                           | 行数       | 角色             | 数据源                                                | 定时器             |
| -- | ---------------------------- | -------- | -------------- | -------------------------------------------------- | --------------- |
| 1  | `main.qml`                   | 344      | 骨架/导航/认证接线     | 全部                                                 | 1000×2、400、2800 |
| 2  | `BottomNav.qml`              | 39       | 底栏 5 Tab       | 内联 5 字符串                                           | —               |
| 3  | `FaceAuthDialog.qml`         | 269      | 认证弹层           | `subsys` 识别                                        | 600、800、500     |
| 4  | `components/PageHeader.qml`  | 22       | 标题             | `Theme`                                            | —               |
| 5  | `components/StatusDot.qml`   | 26       | 在线点            | 传入 `online`                                        | —               |
| 6  | `components/StatusPill.qml`  | 33       | 继电器胶囊          | 传入 `closed`                                        | —               |
| 7  | `components/StatusBit.qml`   | 32       | 开关位            | 传入 `on`                                            | —               |
| 8  | `pages/PrimaryDiagram.qml`   | 249      | 一次图 + 高危操作     | `primaryDiagram`、`control`                         | —               |
| 9  | `pages/DeviceStatus.qml`     | 274      | 装置状态 6 卡       | `deviceStatus`、`control`、`settings`                | —               |
| 10 | `pages/TempMonitor.qml`      | 297      | 12 点测温 + 历史    | `tempPoints`、`history`                             | 弹窗内按需           |
| 11 | `pages/EnvMonitor.qml`       | 76       | 环境 5 卡         | `envSensors`                                       | —               |
| 12 | `pages/VideoPage.qml`        | 219      | 双路视频 + 抓图      | `videoChannels`、`inference`                        | `VideoView` 自管  |
| 13 | `pages/PartialDischarge.qml` | 108      | 局放 3 通道 + PRPD | `pdChannels`                                       | 700             |
| 14 | `pages/MechChar.qml`         | 167      | 机械特性 + 趋势      | `mechRecords`                                      | —（缺陷：图表不重绘）     |
| 15 | `pages/Infrared.qml`         | 107      | 热图 + 色标        | `infrared`                                         | 1000            |
| 16 | `pages/ArcProtect.qml`       | 108      | 弧光强度/阈值/状态     | `arcData`                                          | —               |
| 17 | `pages/EventLog.qml`         | 546      | 记录三层 + 审计 + 轨迹 | `events`、`auditStats`、`opTraces`、`recordBlockInfo` | 8000、2500、12000 |
| 18 | `pages/ParamSettings.qml`    | 315      | 参数设置           | `settings`                                         | —               |
| 19 | `pages/FaceLibrary.qml`      | 158      | 人脸库管理          | `faceLib`                                          | —               |
| 20 | `pages/FileManager.qml`      | 405      | 文件浏览/预览/导出/删除  | `fileList`                                         | —               |
| 21 | `pages/SystemCheck.qml`      | 212      | 自检             | `selfCheck()`                                      | 3000            |
|    | **合计**                       | **4006** |                |                                                    |                 |

---

# 附录 E 术语表

| 术语    | 含义                             |
| ----- | ------------------------------ |
| 一次图   | 开关柜主回路单线图：母线→断路器→手车→接地刀→柜体     |
| 手车    | 断路器可抽出部分；工作位=接入回路，试验位=退出但带电    |
| 储能    | 断路器合闸弹簧已储能，具备合闸能力              |
| 挂牌    | 检修时挂"禁止操作"牌；与"禁止合闸"是两个独立操作     |
| 禁止合闸  | 电气闭锁，禁止断路器合闸（线圈 13）            |
| 带电闭锁  | 柜内带电时闭锁柜门/操作                   |
| 开入    | 开关量输入（无源触点），本项目 7 路            |
| 线圈    | Modbus 的位寄存器（0x01/0x05 读写）     |
| 寄存器   | Modbus 的 16 位字（0x03/0x06 读写）   |
| 点表    | 主板寄存器/线圈地址与含义的对照表（本项目 V1.1）    |
| 主站/从站 | 屏是主站，GD32 主板是从站 0x01           |
| 失联    | 测点超过 300 s 没有数据                |
| 越限    | 温度/湿度超过设定门限                    |
| 回读    | 写完之后再读一次，确认真的生效                |
| 掩码    | 屏侧记录"自己下发过哪一路"，用于解释合并状态        |
| 审计    | 屏侧 SQLite 记的终态（谁/何时/对什么/成没成）   |
| 轨迹    | 一次操作的过程与每段耗时（内存，最近 50 条）       |
| 软报/硬报 | 屏侧判断（软）/ 主板触点（硬）—— 本项目一律以主板位为准 |
| 预建    | 启动后在后台把页面先建出来，切页只切可见性          |
| 常驻复用  | 页面不销毁，切走只是 `visible=false`     |
| 设计画布  | 600×1024 的逻辑坐标，整体等比缩放          |

---
