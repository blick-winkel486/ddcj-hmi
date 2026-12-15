# Qt 应用代码组织：有哪些模块，它们怎么拼起来

> 这份文档只回答三个问题：**里面有哪些模块**、**模块之间怎么组织**、**要改东西时动哪里**。
> 不逐段讲代码怎么写。想看某一行的实现，去看同目录下的《QML 界面层代码解读》《Qt Modbus 主站代码逐行解析》《DDCJ 后端核心模块代码解读》——那几份是放大镜，这份是地图。

---

## 怎么读

| 你关心的问题 | 看哪一节 |
|---|---|
| 这个工程到底有多少东西、分成几层 | §1 全貌 |
| 文件都放在哪、为什么这么放 | §2 目录组织 |
| 有哪些模块、各自管什么、不管什么 | §3 模块清单 |
| 谁能调谁、为什么不能反过来 | §4 依赖方向 |
| 那么多对象是谁创建、谁接线的 | §5 装配：AppCore |
| 模块之间靠什么说话 | §6 四种通信方式 |
| 一个数据从设备到屏幕经过谁 | §7 两条端到端链路 |
| 界面层内部怎么组织 | §8 QML 层 |
| 数据落在哪 | §9 存储组织 |
| 哪些东西在后台跑 | §10 线程与定时器 |
| 加一个功能要动几个文件 | §11 改动路径 |
| 这套组织有什么代价 | §12 已知的欠账 |

---

# 一、全貌

## 1.1 规模

| 部分 | 数量 | 行数 |
|---|---|---|
| C++ 模块（`src/backend/`） | 按类拆分，63 个 `.h` / 31 个 `.cpp`（2026-12-15 实测） | 以源码为准 |
| 程序入口（`src/main.cpp`） | 1 | 以源码为准 |
| QML 界面（`src/qml/`） | 18 个独立页 · 5 个一级 Tab（另有若干 `*Card.qml` 组件） | 以源码为准 |

数量与行数会随迭代变化，**不要引用旧快照**；现行口径见 `docs/status/项目现状.md`。重点是代码**分布在互不认识的多个类里**，而不是堆在少数几个大文件里。

## 1.2 一句话结构

```text
                ┌──────────────────────────────┐
   界面          │  src/qml/  21 个 .qml        │  只管画和点
                └───────────────┬──────────────┘
                                │ 只认 AppCore 这一个入口
                ┌───────────────▼──────────────┐
   装配          │  AppCore                      │  建对象 + 接线 + 定时器
                └───────────────┬──────────────┘
        ┌───────────┬───────────┼───────────┬────────────┐
        ▼           ▼           ▼           ▼            ▼
   领域模型      子系统门面    通信协议    存储与留痕    多媒体/AI
   SwitchBoard  Subsystem   Modbus      History      VideoView
   InfoParse    Record      Manager     Audit        AiVision
                Media       Modbus      OpTrace      Inference
                Face        Client      LogSys
                EventDecode
        │           │           │           │            │
        └───────────┴───────────┴───────────┴────────────┘
                                │
                ┌───────────────▼──────────────┐
   设备/系统     │  点表寄存器 · SQLite · 文件 · 摄像头 / RKNN  │
                └──────────────────────────────┘
```

## 1.3 三条组织原则

1. **重活在 C++，QML 不做业务判断。**
   阈值判断、告警、越限、三态判定都在 C++ 一处完成，QML 只按结果上色。
   否则会出现「屏上告警、主板不告警」的分裂——同一套阈值存在两处，改一处必错一处。

2. **一个类一个职责，边界用「它不做什么」来写。**
   每个模块头文件的注释第一段都在说「为什么单独抽这一层」，反过来说就是「别人不该干这件事」。

3. **装配集中在一处，模块之间不互相 new。**
   `AppCore` 是唯一的接线员；`main.cpp` 只做启动，不碰业务。

---

# 二、目录组织

```text
qt-app/
├── qt-app.pro              构建清单：源文件、qml.qrc、GStreamer 条件编译
├── qml.qrc                 全部 QML 打进二进制（部署只需一个可执行文件）
├── src/
│   ├── main.cpp            入口：日志 → 信号 → 建 AppCore → 起 QML 引擎
│   ├── backend/            全部 C++ 业务，按类拆分（63 个 .h / 31 个 .cpp）
│   │   ├── backend_util.h  跨模块纯函数（路径、格式化、CSV 转义）
│   │   ├── point_table.h   寄存器地址常量，只有地址没有实现
│   │   └── *.h / *.cpp     一个类一对；main.cpp 直接 include 具体模块头
│   └── qml/
│       ├── main.qml        窗口骨架：顶栏 / 页面宿主 / 抽屉 / 熄屏 / 认证
│       ├── BottomNav.qml   底部 5 个一级入口
│       ├── FaceAuthDialog.qml  人脸认证弹层
│       ├── components/     4 个通用零件
│       └── pages/          18 个独立页（另有若干 *Card.qml 组件）
└── tests/                  纯函数单测（info_parse、modbusclient 的 CRC 与切帧）
```

几条落地规则：

| 规则 | 为什么 |
|---|---|
| 一个类一对 `.h/.cpp` | 改一个模块只编一个单元；拆分前是几个几千行的巨型文件，改一行全量重编 |
| main 直接 include 具体模块头 | 旧的聚合头 `backend.h` 已删除（`d6b7ef3`）；main.cpp 现在直接 include `app_core.h` / `switchboard_model.h` 等，不要再加回聚合层 |
| `backend_util.h` 只放「两个以上模块都用」的纯函数 | 一旦变成杂物间，拆分的收益会被抵消 |
| `point_table.h` 只放地址常量 | 点表是唯一数据契约，改点表=只改这一个文件，跑快照脚本看影响面 |
| QML 全部进 `.qrc` | 板上部署只需一个可执行文件，不存在「资源丢了一个文件界面空白」 |

---

# 三、模块清单

按职责分 6 组。**每组的边界都是「不做什么」划出来的。**

## 3.1 装配层（1 个）

| 模块 | 文件 | 行数 | 干什么 | 不做什么 |
|---|---|---|---|---|
| `AppCore` | app_core.h/.cpp | 94 / 970 | 建 6 个子对象、连信号、起定时器；对外暴露 `model / modbus / inference / subsys / history / audit` 六个属性 | 不做具体业务计算。它是插座，不是电器 |

## 3.2 领域模型（2 个）

| 模块 | 文件 | 行数 | 干什么 | 不做什么 |
|---|---|---|---|---|
| `SwitchBoardModel` | switchboard_model.h/.cpp | 311 / 1376 | 一次图 + 装置状态 + 控制下发。所有控制槽都对应点表里的线圈或寄存器 | 不组帧、不碰 socket。它说「要合这个闸」，由 Modbus 层去执行 |
| `InfoParse` | info_parse.h/.cpp | 66 / 136 | 纯函数：寄存器数组 → 物理量/布尔。可被单测直接喂数据断言 | 不持成员、不发信号、不做状态机。有状态的掩码和告警上升沿留给调用方 |

> `InfoParse` 单独抽出来的理由值得记：点表改址或位定义调整时，**错的不是编译，是界面上的数字**。抽出来之后改完跑单测就知道有没有把 0x0107 读成湿度。

## 3.3 通信协议（2 个）

| 模块 | 文件 | 行数 | 干什么 | 不做什么 |
|---|---|---|---|---|
| `ModbusManager` | modbus_manager.h/.cpp | 85 / 281 | 业务调度：按分区拆包下发、四个定时器切开总线时间、记录区分片与熔断、写回执带原因 | 不组帧，只决定「什么时候发什么」 |
| `ModbusClient` | modbusclient.h/.cpp | 228 / 709 | 请求队列 / 超时 / 异常码 / 串行化；传输层可插拔（TCP 的 MBAP / RTU 的 CRC16+termios） | 不掺业务语义，只保证「一帧一事务」 |

传输层是这里的组织要点：`ModbusClient` 只认抽象 Transport，`ModbusTcpTransport` 和 `ModbusRtuTransport` 各自组帧。所以**先跑 TCP 再换 RTU 不用改上层**。

## 3.4 子系统门面 + 从服务（5 个）

`SubsystemModel` 是这一组的门面，内部拆成 4 块，**对外 API 一个没变**——这是这个项目里最典型的「组织演进」方式。

| 模块 | 文件 | 行数 | 干什么 | 备注 |
|---|---|---|---|---|
| `SubsystemModel`（门面） | subsystem_model.h/.cpp | 202 / 495 | 局放 / 环境 / 记录区 / 视频 / 录像 / 文件 / 人脸库 / 设置，统一从这里转发 | QML 只认它，拆内部实现时页面零改动 |
| `RecordStore` | record_store.h/.cpp | 43 / 138 | 屏侧列表 + 原始块 + 布局解析 | 字段排布走 JSON 布局；没配就显示原始字，不猜 |
| `MediaStore` | media_store.h/.cpp | 132 / 1424 | 两路 IPC 通道、RTSP、录像/告警短录、抓图、配额裁剪、U 盘导出、抽帧 | 抽帧/导出走后台线程；录像收尾必须 SIGINT 等 EOS |
| `FaceService` | face_service.h/.cpp | 64 / 336 | 人脸采集 + 1:N 比对，异步 | 后台只算特征，入库回主线程 |
| `EventDecode` | eventdecode.h/.cpp | 66 / 290 | 0x0200 / 0x0D00 记录区解包骨架 | 只读真数据 + 按可配布局解释；主板没给格式就不假装知道 |

## 3.5 存储与留痕（4 个，全部是「同一个动作的不同视角」）

| 模块 | 文件 | 行数 | 记什么 | 用途 |
|---|---|---|---|---|
| `HistoryStore` | history_store.h/.cpp | 67 / 399 | 温度时序：1s 采样进内存，整分钟一个事务落 raw；三级 rollup | 报表、曲线（点表里没有历史寄存器，必须屏侧自建） |
| `AuditLog` | auditlog.h/.cpp | 115 / 428 | **终态**：谁、何时、对什么、做了什么、成没成，一条操作一条 | 追责、整表导出 |
| `OpTrace` | optrace.h/.cpp | 52 / 208 | **过程**：这次操作经过哪几段、每段耗时、卡在哪 | 「按了没反应」的定位 |
| `LogSys` | logsys.h/.cpp | 35 / 298 | 运行日志：时间戳 / 级别 / 模块 / 滚动 | 现场复盘 |

> 审计与轨迹分开是**故意的**：一条操作如果先记「已下发」再记「已生效」，日志里就是两条，追溯时会误以为操作了两次。所以审计只记终态，过程留给 OpTrace。

## 3.6 多媒体与 AI（3 个）

| 模块 | 文件 | 行数 | 干什么 | 关键约束 |
|---|---|---|---|---|
| `VideoView` | videoview.h/.cpp | 136 / 497 | 自己画视频：appsink → QImage → QQuickPaintedItem | 板上没有 qmlglsink，所以不用 VideoOutput；没接 IPC 时走彩条并**在界面标出来** |
| `AiVision` | aivision.h/.cpp | 122 / 1122 | 取帧 + 人脸检测（RKNN） | 优先复用预览那一帧，不新开 RTSP 会话（省一路解码；相机允许多路并发，见 `reference/板端环境与外设接入基线.md` §14）；换 MIPI 只改 `grabFrame()` |
| `InferenceManager` | inference_manager.h/.cpp | 117 / 240 | 推理线程 / 模型加载 / sim 标记 | 跑在独立线程 `ai-infer`；比对查库必须回主线程；没模型如实标 sim |

## 3.7 契约与工具（2 个纯头文件）

| 文件 | 内容 | 规则 |
|---|---|---|
| `point_table.h` | 全部寄存器地址与线圈编号 | 只放常量，不放实现；点表是最硬的契约 |
| `backend_util.h` | 路径、文本、格式化等纯函数 | 只放跨模块共用的 |

---

# 四、依赖方向

## 4.1 谁可以调谁

```text
main.cpp
  └→ AppCore ──────────────┬→ SwitchBoardModel ─→ ModbusManager ─→ ModbusClient ─→ Transport
                           ├→ SubsystemModel ─→ RecordStore / MediaStore / FaceService ─→ FaceStore
                           ├→ HistoryStore
                           ├→ AuditLog
                           ├→ OpTrace
                           └→ InferenceManager ─→ AiVision ─→ VideoView（借当前帧）

横切（谁都能用，且它们不认识任何人）：
  InfoParse（纯函数） · EventDecode（纯解析） · LogSys（全局消息处理） · point_table · backend_util
```

## 4.2 三条禁令

1. **QML 不许越过 AppCore。** 页面里没有文件 IO、没有 socket、没有 SQL。
2. **下层不许回头调上层。** 存储模块不会 `emit` 给页面，它只提供结果；由 AppCore 或模型去取。
3. **同层模块不许互相持有。** 需要协作就走 AppCore 转发的信号，或者走共同的落地数据（数据库/文件）。

## 4.3 演进方式：先加门面，再拆里面

`SubsystemModel` 原来是一个巨大的类，后来拆成 `RecordStore / MediaStore / FaceService`。
但**对外一个 API 都没动**，QML 一行没改。这是这个工程里可复用的重构套路：

> 拆之前先确认「外面只认门面」，然后再拆。先拆外面会连带改 14 个页面。

---

# 五、装配：AppCore

## 5.1 它做三件事

| 阶段 | 动作 |
|---|---|
| 建对象 | 6 个子对象按依赖顺序 new：存储 → 模型 → 协议 → 服务；`VideoView`/`AiVision` 由引擎侧注册 |
| 接信号 | 把「模型要下发」接到「协议去执行」，把「认证请求」接到 QML，把「一次性结果」接到页面 |
| 起定时器 | 审计维护、轨迹空闲收尾、自检心跳等；`startAll()` 统一启动后台轮询 |

## 5.2 对 QML 只开 6 个口

```text
AppCore.model       → 一次图 / 装置状态 / 控制下发
AppCore.modbus      → 通信诊断、通道配置
AppCore.inference   → 人脸检测、安全帽、1:N
AppCore.subsys      → 局放 / 环境 / 记录 / 视频 / 文件 / 人脸库 / 设置
AppCore.history     → 温度历史曲线与导出
AppCore.audit       → 操作记录、导出、清理
```

这 6 个属性都是 `CONSTANT`——对象生命周期跟着进程走，页面不需要创建也不需要销毁。
**QML 里没有任何 `new` 一个 C++ 对象的写法**，这是能放心拆 C++ 的前提。

## 5.3 为什么不让 QML 直接干活

- QML 管不了线程：SQLite 连接、RKNN 调用、gst 进程都必须在特定线程。
- QML 管不了生命周期：页面来回切，一 `new` 就漏。
- QML 里的判断改不动：阈值、三态、告警全在 C++ 一处，改一次全站生效。

---

# 六、模块之间的四种通信方式

| 场景 | 机制 | 例子 | 规矩 |
|---|---|---|---|
| 持续状态 | `Q_PROPERTY` + `NOTIFY` + QML 绑定 | `deviceStatus`、`tempPoints`、`settings` | 状态整块替换（一秒一次），不逐个字段发通知 |
| 用户命令 | `public slots` / `Q_INVOKABLE` | `setManualOutput`、`exportFile`、`syncTimeToBoard` | 命令必须有返回值或回执，不能「发了就算」 |
| 一次性结果 | `signal` + `Connections` | `controlFeedback`、`faceRecognizeDone`、`previewReady` | 一次性结果不许用属性存，否则页面重建会看到旧结果 |
| 跨进程/跨重启 | SQLite / 文件 | 历史、审计、录像、导出 | 写入方负责格式，读取方不许猜 |

**跨模块的三条硬约束**（都踩过坑）：

1. **跨线程一律 `QueuedConnection`。** 后台线程只产出数据，不碰 UI、不碰库。
2. **SQLite 连接归属创建它的线程。** 三个人脸/历史/审计库都是主线程连接，AI 线程算完把结果丢回来入库。
3. **模块之间只 `#include` 对方的头**，不 include `.cpp`，也不加回聚合头（旧的 `backend.h` 已删，main 直接 include 具体模块头）。

---

# 七、两条端到端链路

## 7.1 读：从寄存器到屏幕

```text
ModbusManager 定时器（按分区错开）
   → ModbusClient 入队（串行化，一帧一事务）
      → Transport 组帧（TCP: MBAP / RTU: CRC16+termios）
         → 主板应答 → 拆包 → 校验
   → InfoParse 纯函数：寄存器 → 物理量 / 布尔
   → SwitchBoardModel 写入属性 + 判三态/告警
   → emit xxxChanged
   → QML 绑定重算（页面只负责上色）
```

这条链上只有 `SwitchBoardModel` 有状态，其余都是无状态或只做转发。**所以点表解析能单测，协议能单测，唯独状态机要靠联调。**

## 7.2 写：从一次点击到一次留痕

```text
页面按钮
 → requestAuth(操作名, 动作码)        ← 页面只能「申请」，拿不到执行权
   → FaceAuthDialog：人脸 1:N 或密码兜底
     → AppCore.executeAuth(动作码)
       → SwitchBoardModel 槽：组批、串行下发
         → ModbusManager 写线圈/寄存器
           → 回执（1.5s 窗口）
             → 3.5s 后回读确认
               → AuditLog 记终态（一条）
               → OpTrace 记过程（认证/动作/下发/回执/回读/审计 各段耗时）
               → MediaStore 收尾录像
```

这条链一共穿过 6 个模块，但每个模块只知道自己那一段。**把它们串起来的是「动作码」这一个字符串**，不是模块之间的指针。

---

# 八、QML 层怎么组织

## 8.1 五层

| 层 | 文件 | 职责 |
|---|---|---|
| ① 窗口层 | `main.qml` | 画布缩放 / 顶栏 / 底栏 / 抽屉 / 熄屏 / 提示条 / 认证挂载 |
| ② 宿主层 | `main.qml` 内的 `pageHost` | 14 个常驻 `Loader`，只决定「谁在台前」 |
| ③ 页面层 | `pages/*.qml`（14） | 取数 → 渲染 → 交互 → 调 C++ |
| ④ 组件层 | `components/*.qml`（4）+ `BottomNav` + `FaceAuthDialog` | 真正复用的零件与独立交互单元 |
| ⑤ 契约层 | `AppCore` / `Theme` / `screenAvail*` / `DDCJ.Video` | C++ 注入的全局入口 |

## 8.2 两个关键决定

**① 14 个常驻 Loader，不用 StackView。**
`StackView.replace` 是销毁重建，板上实测切页阻塞：环境 51 ms / 装置 171 ms / 视频 237 / 测温 328，还会把滚动位置弹回顶部。
改成 14 个 Loader 常驻、切页只改 `visible`，开销接近 0。代价用三招压回去：单页都轻（最大 546 行）、定时器统一 `running: page.visible`、首屏只建 1 页其余每 400 ms 建一个。

**② 只抽 4 个组件。**
`PageHeader`、`StatusDot`、`StatusPill`、`StatusBit` 是「到处一样且长得完全一致」的零件。
卡片、标签、按钮排布在各页有细微差别，硬抽会引入一堆参数，反而更难改。**代价是样式分散（见 §12）。**

## 8.3 页面清单（14 个）

| 页面 | 入口 | 一句话职责 | 主要数据来源 | 行数 |
|---|---|---|---|---|
| `PrimaryDiagram` | 底栏 1 | 一次系统图，实时潮流与开关位 | `model.primaryDiagram` | 249 |
| `DeviceStatus` | 底栏 2 | 装置状态与手动分合闸 | `model.deviceStatus` + 控制槽 | 274 |
| `TempMonitor` | 底栏 3 | 12 点无线测温与历史曲线 | `model.tempPoints` + `history` | 297 |
| `EnvMonitor` | 底栏 4 | 环境温湿度 | `subsys` 环境块 | 76 |
| `VideoPage` | 底栏 5 | 柜内 IPC 实时画面与录像 | `DDCJ.Video` + `subsys` | 219 |
| `PartialDischarge` | 抽屉 | 局放幅值/次数 | `subsys` 局放块 | 108 |
| `MechChar` | 抽屉 | 机械特性分合闸曲线 | `subsys` | 167 |
| `Infrared` | 抽屉（不在菜单） | 红外测温点位 | `subsys` | 107 |
| `ArcProtect` | 抽屉 | 弧光保护状态 | `subsys` | 108 |
| `EventLog` | 抽屉 | 告警事件 / 操作记录 / 轨迹 | `subsys.records` + `audit` + `opTraces` | 546 |
| `ParamSettings` | 抽屉 | 参数读写与对时 | `model.settings` | 315 |
| `FaceLibrary` | 抽屉 | 人脸录入与删除 | `subsys` 人脸块 | 158 |
| `FileManager` | 抽屉 | 录像/导出文件与配额 | `subsys` 媒体块 | 405 |
| `SystemCheck` | 抽屉 | 五块自检（通信/时间/存储/可写/服务） | `AppCore.selfCheck()` | 212 |

## 8.4 导航：一个字符串串起三处

```text
底栏 Tab ─┐
菜单项   ─┼→ goTo(section) → 关抽屉 / 设标题 / 复位熄屏 / 同步底栏高亮
页面内跳转 ─┘                → 查 urlMap → pageHost.show(url) → 切 visible
C++ 下发（0x0127）──────────┘
```

用字符串的好处：C++ 能直接下发中文段名，加页面只加表项。
代价：`main.tabs`、`BottomNav` 的内联数组、`urlMap` 三处必须同名，**写错不报错，点了没反应**。

## 8.5 认证与执行分离

页面只能 `requestAuth(操作名, 动作码)`，**拿不到执行权**；只有 `FaceAuthDialog` 通过之后，`executeAuth` 才认那几个动作码（`remoteTrip / noClose_on / noClose_off / listing_on / listing_off / selfcheck`）。
QML 层没有绕过路径——这是这套界面里唯一一条「安全边界」，不是布局问题。

## 8.6 配色单点

所有颜色与关键尺寸在 `main.cpp` 里作为 `Theme` 注入，QML 只写 `Theme.primary`。
改造前同一批色值在 19 个 QML 里抄了 297 次（`#0b3d91` 出现 36 次），改一次配色要全仓替换。

---

# 九、存储组织

## 9.1 三个 SQLite 库，各管一件事

| 库 | 连接名 | 内容 | 保留策略 |
|---|---|---|---|
| 温度历史 | `ddcj_hist` | raw（1s 采样→分钟聚合）+ minute / day / month 三级 | raw 2 天、day 400 天、month 60 月 |
| 操作审计 | 独立连接 | 一条操作一条终态记录 | 时间 + 体积双闸，6 小时定时维护，15% 阈值触发 VACUUM |
| 人脸库 | `ddcj_face` | 128 维特征 + 照片**路径** | 照片不入库，人可直接在文件管理器看/删 |

分成三个库而不是一个，理由是**可靠性不同**：审计要求「不丢、可单独备份、能整表交给运维」，不能因为历史库损坏一起丢。

## 9.2 文件与目录约定

```text
<app>/data/
├── export/          屏侧生成的报表（业务产物，运维只记这一个位置）
├── audit/export/    审计 CSV（跟库待在一起）
├── face/            人脸照片（库里只存相对路径）
├── video/           录像 mp4
└── <布局 JSON>      记录区字段布局（没配就显示原始字）
```

`MediaStore` 负责配额裁剪与 U 盘导出；`backend_util.h` 里的 `uiExportDir()` 是唯一路径来源。

---

# 十、线程与定时器

## 10.1 线程

| 线程 | 跑什么 | 规矩 |
|---|---|---|
| 主 / GUI 线程 | 全部 QML、全部 SQLite 读写、Modbus 收发 | 不许阻塞：抽帧、导出、录像收尾都挪走 |
| `ai-infer` | 取帧 + 检测 + 出 128 维特征 | RKNN 每次自己 init/destroy，不共享 context；结果 `QueuedConnection` 回主线程 |
| 临时后台线程 | 抽帧、导出 | 干完即退，不常驻 |

## 10.2 定时器

| 谁 | 周期 | 干什么 |
|---|---|---|
| `ModbusManager` | 按分区错开 | 轮询遥测/状态/事件区，切开总线占用 |
| `SwitchBoardModel` | 3.5s（单次） | 下发后回读确认 |
| `AppCore` | 6 小时 | 审计保留策略（时间 + 体积双闸） |
| `OpTrace` | 1s | 空闲收尾：把「当前轨迹」落一条汇总 |
| `main.qml` | 1s | 熄屏计时（任意触摸由 C++ 事件过滤器复位） |
| 自检 | 2s | 页面展示刷新（不打日志） |

规则：**页面级定时器一律 `running: page.visible`**。14 个页面常驻，不绑可见性就是 14 份后台开销。

---

# 十一、加东西改哪里

## 11.1 加一个遥测点

```text
point_table.h        加地址常量
info_parse.h/.cpp    加字段 + 解析（可单测）
switchboard_model    写进属性并 emit
对应页面              绑定新字段（不改逻辑，只加显示）
```

**四个文件，其中两个能被单测覆盖。** 这就是把解析抽成纯函数的回报。

## 11.2 加一个页面

```text
src/qml/pages/NewPage.qml        新建（照 §8 的页面骨架：取数/渲染/交互）
main.qml                         加进 Loader 列表 + urlMap
BottomNav.qml 或抽屉菜单          加一个入口（三处同名，务必对齐）
qml.qrc                          一般不用改（按目录通配）
```

## 11.3 加一个危险操作

```text
动作码            在 executeAuth 的白名单里加一项
SwitchBoardModel  加一个槽，对应点表里的线圈/寄存器
AuditLog          自动有记录（终态）
OpTrace           自动有过程（各阶段 stage）
QML               页面只调 requestAuth，不碰执行
```

## 11.4 加一张表 / 一类记录

```text
新建一个类（一个库一个连接名，别共用）
AppCore 里 new + 暴露属性
需要跨线程 → 明确「谁写、谁读、在哪个线程」
```

---

# 十二、这套组织的代价（诚实清单）

| 欠账 | 表现 | 影响 |
|---|---|---|
| `SubsystemModel` 面太宽 | 8 个领域从一个门面出去，192 行头文件 | 已拆 4 块内部实现，但门面还在长大 |
| `SwitchBoardModel` 1276 行 | 模型 + 控制 + 回读 + 回执都在一处 | 还能忍，再加功能就该拆「控制」出去 |
| 导航三处同名 | `tabs` / `BottomNav` / `urlMap` | 写错不报错，点了没反应（只能靠人） |
| 样式分散 | 只抽了 4 个组件 | 改版式要逐页改 |
| 模型里带 Mock | `SwitchBoardModel` 有 Mock 定时器 | 真机/模拟切换靠约定，不靠编译期 |
| 假数据要人工兜 | 彩条视频、sim 推理、无布局的原始字 | 界面必须标出来，靠纪律不靠机制 |

这些不是「没想到」，是**当时的取舍**：先让 14 个页面在 500 MHz 级的板子上切得动，再谈抽象。

---

# 附录：文件清单

## A. C++（18 个模块）

| 模块 | 头 | 实现 | 行数 |
|---|---|---|---|
| AppCore | app_core.h | app_core.cpp | 94 / 970 |
| SwitchBoardModel | switchboard_model.h | .cpp | 311 / 1376 |
| SubsystemModel | subsystem_model.h | .cpp | 202 / 495 |
| ModbusManager | modbus_manager.h | .cpp | 85 / 281 |
| ModbusClient | modbusclient.h | .cpp | 228 / 709 |
| MediaStore | media_store.h | .cpp | 132 / 1424 |
| AiVision | aivision.h | .cpp | 122 / 1122 |
| VideoView | videoview.h | .cpp | 136 / 497 |
| AuditLog | auditlog.h | .cpp | 115 / 428 |
| FaceService | face_service.h | .cpp | 64 / 336 |
| HistoryStore | history_store.h | .cpp | 67 / 399 |
| LogSys | logsys.h | .cpp | 35 / 298 |
| EventDecode | eventdecode.h | .cpp | 66 / 290 |
| Facestore | facestore.h | .cpp | 74 / 256 |
| InferenceManager | inference_manager.h | .cpp | 117 / 240 |
| OpTrace | optrace.h | .cpp | 52 / 208 |
| RecordStore | record_store.h | .cpp | 43 / 138 |
| InfoParse | info_parse.h | .cpp | 66 / 136 |
| 纯头文件 | backend_util.h / point_table.h | — | 76 / 110 |

## B. QML（文件数与行数以磁盘为准）

骨架 3（`main` / `BottomNav` / `FaceAuthDialog`）+ 组件 + `pages/`：**18 个独立页 · 5 个一级 Tab**（现行口径见 `docs/status/项目现状.md`）。
