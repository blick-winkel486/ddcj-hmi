# QML 语法与运行机制（结合本项目代码）

这份文档只讲 QML 本身：它怎么声明、怎么绑定、怎么响应、怎么布局、怎么和 C++ 对接、哪里会踩坑。
不按文件讲业务；业务与页面梳理见《QML界面层代码解读》。文中的例子都来自 `qt-app/src/qml/`。

## 目录

1. QML 是什么，和 C 有什么区别
2. 一个文件就是一个类型
3. 属性系统（重点）
4. 绑定：界面为什么能自动更新
5. 信号、处理器与 Connections
6. QML 里的 JavaScript
7. 布局：anchors 与 Layout
8. 复用：Repeater、Loader、自定义组件
9. 常用控件与它们的脾气
10. 弹层：Dialog、Popup、Drawer
11. 绘图与图片
12. 与 C++ 的接口
13. 性能：哪些写法会拖慢
14. 调试：看懂报错
15. 本项目实证的 20 个坑
16. 语法速查表

---

# 1. QML 是什么，和 C 有什么区别

QML 是**声明式**语言：你描述"界面应该是什么样、依赖什么"，引擎负责在依赖变化时重新求值。C 是命令式：你写"先做什么、再做什么"。

| 维度 | C | QML |
|---|---|---|
| 程序结构 | `main()` 往下执行 | **对象树**：缩进/花括号就是父子关系，没有入口函数 |
| 数据变化 | 赋值 `x = 5` | **绑定** `x: 表达式`，依赖变了自动重算 |
| 事件 | 回调/中断 | **信号** → 处理器 `onXxx` |
| 变量 | 栈/堆存储 | **属性**：有名字、类型、可被外部读写、可通知 |
| 内存 | malloc/free | 对象树托管：父对象销毁，子对象一起销毁 |
| 布局 | 算坐标 | `anchors` 或 `Layout`，由引擎算 |

一个必须建立的直觉：**QML 文件不是"一段代码"，是一棵对象树**。写 `Rectangle { Label { } }`，就是"创建一个矩形，它有一个子标签"。

---

# 2. 一个文件就是一个类型

```qml
// BottomNav.qml
ToolBar {
    id: nav
    RowLayout {
        Repeater { ... }
    }
}
```

- 文件名 `BottomNav.qml` = 类型名 `BottomNav`。在别的文件写 `BottomNav { id: bottomNav }`，就是实例化。
- 根元素决定这个类型的"基类"：`ApplicationWindow`（窗口）、`Page`（页面）、`Item`（空白容器）、`Rectangle`（可见矩形）。
- 子对象默认坐标相对父对象；父对象移动/缩放，子对象跟着动。
- `id` 是**文件内引用名**，只在当前文件有效，不对外暴露。外部要用，必须通过属性暴露（如 `property int activeIndex`）。

导入：

```qml
import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import DDCJ.Video 1.0          // C++ 注册的模块（VideoView）
import "qrc:/src/qml/components"  // 相对目录里的自定义组件
```

---

# 3. 属性系统

## 3.1 声明属性

```qml
property var st: AppCore.model.deviceStatus   // 任意 JS 值（map/array/对象）
property int tabIdx: 0                         // 整数
property bool unlocked: false                  // 布尔
property string title: ""                      // 字符串
readonly property real designW: 600            // 只读（外部不能改）
required property var modelData                // 必须由外部注入（Repeater 用）
```

| 类型 | 用途 | 项目例子 |
|---|---|---|
| `var` | 接 C++ 的 `QVariantMap` / `QVariantList`、对象、数组 | `st`、`pts`、`check` |
| `int` / `real` | 计数、尺寸、温度 | `idleSec`、`tries` |
| `bool` | 开关、状态 | `unlocked`、`showing` |
| `string` | 文本 | `pageTitle`、`operation` |
| `readonly` | 只允许内部改 | `blanked`、`designW` |
| `required` | 强制外部传，不传报错 | `modelData`、`index` |

**为什么 C++ 的 map 只能用 `var`**：QML 不认识 `QVariantMap` 这个类型名，写 `property QVariantMap st` 会直接报错。`var` 在 QML 里就是"任意 JS 值"。

## 3.2 属性是"可观察的变量"

普通变量改了没人知道；属性改了会发通知，所有依赖它的绑定会重算。QML 的自动刷新全靠这一点。

## 3.3 `property alias`（本项目未用，但常见）

`property alias` 是把内部对象的属性"转发"出去，本身不存值：

```qml
// 概念示例
property alias text: innerLabel.text
```

好处是外部能直接改内部控件；坏处是暴露了实现细节。本项目选择"用普通属性 + 显式赋值"，避免外部直接改内部控件。

---

# 4. 绑定：界面为什么能自动更新

## 4.1 冒号是绑定，等号是赋值

```qml
color: st.comm ? Theme.success : Theme.danger   // 绑定：st.comm 变，颜色自动变
color = "red"                                   // 赋值：一次性，原来的绑定被切断
```

| 写法 | 行为 | 什么时候用 |
|---|---|---|
| `prop: 表达式` | 建立绑定，依赖变化自动重算 | 绝大多数声明 |
| `prop = 值` | 立即赋值，**断开**原有绑定 | 命令式修改（要谨慎） |

`BottomNav` 的 `checked: index === nav.activeIndex` 就是绑定：`activeIndex` 一变，5 个按钮的高亮自动更新。

## 4.2 绑定的三个必要条件

1. 右边表达式里**真的读了**那个属性（引擎才知道依赖它）；
2. 被依赖的属性有**变更通知**（QML 属性自带；C++ 的 `Q_PROPERTY` 必须写 `NOTIFY`）；
3. 绑定没有被 `=` 打断。

少一个，界面就不会自动更新，而且**不会报错**。

## 4.3 为什么"整块 map 每秒换掉"，`st.comm` 还能更新

C++ 侧每轮询一次，重新组装一份 `QVariantMap`，然后 `emit deviceStatusChanged()`。QML 侧：

```qml
property var st: AppCore.model.deviceStatus
```

`st` 这个绑定依赖 `deviceStatus` 属性（有 `NOTIFY`），通知来了就重新求值，`st` 换成**新的一份 map**；所有 `st.xxx` 的表达式依赖 `st`，于是整体重算。

所以：**不是"map 内部字段变化被感知"，而是"整个 map 被替换，触发上层重算"**。这也是为什么 C++ 不需要为 30 个字段各写一个 NOTIFY，代价是页面级重算。

## 4.4 绑定被打断的典型场景

```qml
Switch {
    checked: AppCore.model.control[modelData.auto] === true
    onToggled: AppCore.model.setAutoMode(modelData.idx, checked)
}
```

用户拨动开关时，控件内部会**给 `checked` 赋值**（这是控件行为），绑定被打断；随后 C++ 又发通知想改回来。两边同时改一个值，多次切换后可能不一致（本项目已知问题）。

规避方式：

- 只显示不反向写（用只读指示，不用可交互开关）；
- 或用 `Binding { target: ...; property: "checked"; value: ...; when: ... }` 显式控制什么时候允许绑定生效；
- 或让控件只负责"发命令"，显示完全由另一份只读状态驱动。

## 4.5 绑定循环（Binding loop）

```qml
width: parent.width - 24
// 而 parent 的 width 又依赖子项的 implicitWidth → 互相依赖
```

引擎会打印 `Binding loop detected for property "width"`，然后取一个值继续跑，界面可能"看起来正常但数值不对"。

本项目真实案例：toast 的宽度如果读 `Label.contentWidth`，而 Label 的宽度又绑父宽，就会循环。解决：用 `TextMetrics` 单独量文字宽度，不参与父子宽度链。

## 4.6 什么时候必须手动刷新

`Q_INVOKABLE` 函数返回的是**快照**，没有变更通知：

```qml
property var check: ({ ... })
function refresh(manual) { check = AppCore.selfCheck(manual === true) }
Timer { interval: 3000; running: page.visible; onTriggered: page.refresh(false) }
```

调一次拿一次；不调就永远是旧值。所以自检页、审计统计、抽帧结果都配了定时器或手动按钮。

---

# 5. 信号、处理器与 Connections

## 5.1 声明信号

```qml
signal nav(int index)
```

信号是"发生了一件事"的广播，不带实现。`BottomNav` 点击时 `nav.nav(index)` 发出，`main.qml` 的 `onNav` 接住。

## 5.2 处理器

```qml
Button {
    onClicked: root.goTo("一次图")          // 信号处理器
}
```

命名规则：`on` + 信号名首字母大写。参数可直接用信号里的名字（`onNav: function(idx){...}`）。

## 5.3 QML 里"调用" C++ 信号 = 发射

```qml
onClicked: AppCore.requestFaceAuth("遥控分闸", "remoteTrip")
```

`requestFaceAuth` 在 C++ 里是 **signal**，不是函数。QML 里这样写等于"发射这个信号"，`main.qml` 的 `Connections` 接住后打开弹层。

这就是"页面只能请求认证、不能执行动作"的实现基础：页面能广播请求，但没有执行入口。

## 5.4 Connections：跨对象接信号

```qml
Connections {
    target: AppCore.model
    function onControlChanged() { root.menu = root.buildMenu() }
    function onControlFeedback(text, ok) { toast.show(text, ok) }
}
```

- `target` 写谁，就接谁的信号；接错对象永远收不到，且不报错。
- 参数名可以自定义，但**顺序和个数**要对上。
- Qt 5.15 推荐用 `function onXxx(...)` 形式，旧写法 `onXxx: { ... }` 在参数多时容易出错。

## 5.5 C++ 侧对应的三种东西

| C++ | QML 侧 | 说明 |
|---|---|---|
| `signals: void foo(int);` | `onFoo: function(i)` | 事件 |
| `public slots: void bar();` | `obj.bar()` | 可调用 |
| `Q_INVOKABLE` | `obj.baz()` | 可调用，可有返回值 |
| `Q_PROPERTY(... NOTIFY ...)` | `obj.prop` + 绑定 | 状态 |

---

# 6. QML 里的 JavaScript

QML 的属性表达式、函数体都是 JavaScript。

## 6.1 值与类型

| 写法 | 含义 |
|---|---|
| `var x` | 任意值 |
| `undefined` | 键不存在、函数没返回 |
| `null` | 显式的空 |
| `{}` | 对象（map） |
| `[]` | 数组 |
| `"text"` | 字符串 |
| `true/false` | 布尔 |

**最常见的静默失败**：键名拼错得到 `undefined`，不报错。比如 `st.tempX` 不存在，界面显示 `undefined` 或 0，看起来"有数据"。

## 6.2 对象与动态键

```qml
st.comm                    // 固定键
st["comm"]                 // 等价
st[modelData.st]           // 动态键：同一个模板读不同字段
AppCore.model.control[modelData.auto]
```

动态键是 `Repeater` 复用模板的关键：一份 delegate 通过 `modelData.st` 读 `heat1/heat2/dehumid...`。

## 6.3 常用运算

```qml
a ? b : c                  // 三元
a === b                    // 严格相等（推荐）
a !== b
a && b                     // 短路与
a || b                     // 短路或：常用作兜底默认值
!a
(ast.days || 730)          // days 缺失/0 时兜 730
```

## 6.4 字符串与数字

```qml
(26.53).toFixed(1)         // "26.5"
Number("9600")             // 9600
parseInt("01F4", 16)       // 500
String(9600)               // "9600"
"abc".length
s.indexOf("命中") === 0     // 前缀判断
s.trim()
```

## 6.5 数组

```qml
arr.length
arr[i]
arr.push(x)
arr.indexOf(x)
for (var i = 0; i < arr.length; ++i) { ... }
```

## 6.6 时间

```qml
Date.now()                              // 毫秒时间戳
new Date()
Qt.formatTime(new Date(), "hh:mm:ss")   // 10:03:22
Qt.formatDate(d, "yyyy-MM-dd")          // 2026-11-18
```

## 6.7 函数与作用域

```qml
function goTo(section) {
    var idx = root.tabs.indexOf(section);
    ...
}
```

- 函数定义在对象上，用 `对象.函数()` 调；同一文件内可直接写函数名。
- 函数里访问属性要带 `id` 前缀（`root.pageTitle`），否则会先在局部找，容易拿到 `undefined`。
- 没有块级作用域（`var` 是函数级）；循环里创建闭包要小心。

---

# 7. 布局：anchors 与 Layout

## 7.1 anchors（钉住）

```qml
Rectangle {
    anchors.fill: parent
    anchors.centerIn: parent
    anchors.top: topBar.bottom
    anchors.left: parent.left; anchors.right: parent.right
    anchors.margins: 16
}
```

特点：直接、可预测，适合"贴住父对象/兄弟对象"。

## 7.2 Layout（交给布局器）

```qml
ColumnLayout {
    Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 52 }
    Item { Layout.fillWidth: true }        // 弹簧
    Button { Layout.preferredWidth: 74 }
}
```

| 附加属性 | 含义 |
|---|---|
| `Layout.fillWidth/fillHeight` | 拉伸占据剩余空间 |
| `Layout.preferredWidth/preferredHeight` | 首选尺寸 |
| `Layout.minimumWidth/maximumWidth` | 约束 |
| `Layout.alignment` | 对齐 |
| `Layout.leftMargin/rightMargin/topMargin/bottomMargin` | 外边距 |
| `Layout.columnSpan/rowSpan` | 跨列/行（GridLayout） |

## 7.3 两套不能混用

- 在 `Layout` 里给子项写 `width/height`，可能被布局器忽略（实际用 `implicitWidth/implicitHeight`）。
- 在 `anchors` 体系里写 `Layout.*` 不生效。
- 经验：外层用 `anchors` 贴窗口，内层用 `Layout` 排列。

## 7.4 尺寸的优先级

```text
显式 width/height（非 Layout 场景）
  > Layout.preferredWidth/preferredHeight（Layout 场景）
    > implicitWidth/implicitHeight（内容自带）
```

`implicitHeight` 是控件根据内容算出来的"我至少需要多高"。Label 文本变长，`implicitHeight` 会变，所以卡片高度应绑 `implicitHeight + 边距`，而不是写死。

## 7.5 本项目四条硬规则

| 规则 | 错误写法 | 后果 |
|---|---|---|
| 宽度绑视口，不绑布局父项 | `width: parent.width` | 卡片只剩 87/136 px |
| 高度用 Layout | `height: 52` | 被忽略 |
| 卡片高度跟内容 | 写死高度 | 文字换行被裁 |
| 一行多按钮给死宽 | 只写 `fillWidth` | 最后一个被挤出屏幕 |

## 7.6 滚动容器

```qml
Flickable {
    anchors.fill: parent
    clip: true
    contentWidth: width
    contentHeight: Math.max(col.implicitHeight, page.height)
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
    ColumnLayout { id: col; width: parent.width }
}
```

- `contentHeight` 必须**大于等于视口**才能滚；内容不满一屏时用 `Math.max(..., page.height)` 撑满，避免下方断层。
- 板上 `ScrollView` 实测拖不动，项目统一用裸 `Flickable`。
- `clip: true` 防止内容画到容器外。

---

# 8. 复用：Repeater、Loader、自定义组件

## 8.1 Repeater

```qml
Repeater {
    model: AppCore.model.tempPoints
    delegate: Rectangle {
        required property var modelData
        required property int index
        ...
    }
}
```

- `model` 可以是数组、`QVariantList`、数字。
- delegate 里用 `modelData` 取当前项；数组模型还有 `index`。
- Qt 5.15 里建议写 `required property` 显式声明，否则某些版本下 `modelData` 作用域不稳。
- `Repeater` 只负责生成，不负责布局；外层要有 `Row/Column/Grid`。

## 8.2 Loader

```qml
Loader {
    property string pageUrl: modelData
    property bool wanted: false
    active: wanted
    source: pageUrl
    visible: false
}
```

- `source` 指定要加载的 QML 文件；`active: false` 时不构建。
- **坑**：运行期给 `source` 重新赋值，在 `Repeater` 委托里实测无效（`status` 一直 `Null`）。要么一开始绑好、用 `active` 控制，要么用 `Loader.setSource()` 并检查 `status`。
- `Loader.item` 是加载出来的对象，未加载时为 `null`。
- 本项目用它做"18 页常驻、按需构建"。

## 8.3 自定义组件

一个 `.qml` 文件就是一个组件类型。目录里的组件通过相对 import 使用：

```qml
import "qrc:/src/qml/components"
PageHeader { title: "视频监控" }
```

组件对外只暴露 `property` / `signal` / `function`；内部 `id` 外部看不到。

## 8.4 组件边界怎么定

判断标准：**是否"到处长得完全一样、语义单一"**。项目只抽了页头、在线点、继电器胶囊、开关位四个；卡片样式各页有差异，硬抽会引入大量参数。

---

# 9. 常用控件与它们的脾气

| 控件 | 用途 | 关键属性/信号 | 注意 |
|---|---|---|---|
| `Label` | 文本 | `text`、`font.pixelSize`、`wrapMode`、`elide` | `width` 不够会裁；换行要 `Text.Wrap` |
| `Button` | 按钮 | `text`、`enabled`、`onClicked`、`flat`、`palette.button` | 改底色用 `palette.button`，不是 `background` |
| `TextField` | 输入 | `text`、`echoMode`、`validator`、`onEditingFinished` | 密码用 `TextInput.Password` |
| `Switch` | 开关 | `checked`、`onToggled` | `checked` 会被用户操作赋值，绑定会断 |
| `ComboBox` | 下拉 | `model`、`currentIndex`、`onActivated` | 初始化时 `currentIndex` 可能未就绪 |
| `SpinBox` | 数字 | `value`、`from`、`to`、`stepSize`、`onValueModified` | 范围外自动夹取 |
| `TabBar/TabButton` | 页签 | `currentIndex` | 与内容区索引要手动同步 |
| `GroupBox` | 分组 | `title`、`enabled` | 禁用会向下继承 |
| `BusyIndicator` | 转圈 | `running` | 别在隐藏页面常开 |
| `ToolTip` | 悬停提示 | `ToolTip.visible/text` | 触摸屏上意义有限 |
| `Image` | 图片 | `source`、`fillMode`、`cache`、`asynchronous` | 同一 URL 不会自动重取，要加时间戳 |
| `Canvas` | 绘图 | `onPaint`、`requestPaint()` | 数据变不会自动重绘 |
| `Timer` | 定时 | `interval`、`repeat`、`running`、`onTriggered` | 页面隐藏要停 |

文本对齐：

```qml
Label {
    horizontalAlignment: Text.AlignHCenter
    verticalAlignment: Text.AlignVCenter
    wrapMode: Text.Wrap
    maximumLineCount: 2
    elide: Text.ElideRight
}
```

---

# 10. 弹层：Dialog、Popup、Drawer

| 类型 | 自带 | 适用 | 定位 |
|---|---|---|---|
| `Dialog` | 标题、`standardButtons`、`onAccepted/onRejected` | 确认框、输入框 | 手动 `x/y` 或 `anchors.centerIn`（在页面内时） |
| `Popup` | `modal`、`open()/close()`、`onOpened/onClosed` | 自定义内容（认证、预览） | 窗口级要绝对坐标 |
| `Drawer` | 边缘滑出 | 功能菜单 | `edge: Qt.RightEdge` |

```qml
Dialog {
    title: "确认清除"
    modal: true
    standardButtons: Dialog.Ok | Dialog.Cancel
    onAccepted: AppCore.model.clearEventLog()
}
```

注意：

- `Dialog.Ok | Dialog.Cancel` 是位或组合；`Dialog.Close` 只有一个关闭按钮。
- `modal: true` 只挡交互，不自动加遮罩；需要遮罩自己加 `Rectangle`。
- 窗口级弹层（本项目认证弹层）要自己算 `x/y` 居中，并设 `z` 高于内容、低于提示条。
- 弹层打开时要启动的定时器放 `onOpened`，关闭时在 `onClosed` 停掉，否则后台一直跑。

---

# 11. 绘图与图片

## 11.1 Canvas

```qml
Canvas {
    onPaint: {
        var ctx = getContext("2d");
        ctx.clearRect(0, 0, width, height);
        ctx.fillStyle = "#2e9e4f";
        ctx.beginPath();
        ctx.arc(x, y, 4, 0, 6.28);
        ctx.fill();
        ctx.fillText("标签", 10, 20);
    }
}
```

- `onPaint` 只在需要时调用；数据变了要 `requestPaint()`。
- 坐标是**画布内像素**，不随 `scale` 变。
- 频繁重绘（每秒多次）会吃 CPU，工业屏上要控制。

## 11.2 图片与缓存

> ⚠ **本项目 12-09 起已改用 `AiCameraView`（C++ `QQuickPaintedItem`，每 66 ms 画最新帧）**：下面 `image://` + 时间戳是 11 月及更早的取景方式，现仅作"图片提供者与缓存"的语法示例保留。

```qml
Image {
    source: "image://aiface/live?" + Date.now()
    cache: false
    asynchronous: true
}
```

- `image://provider/id` 是 C++ 注册的图片提供者，每次请求调 C++ 取图。
- 同一 URL 会被缓存，**必须加变化的 query**（时间戳）才会重新取。
- `asynchronous: true` 避免大图解码卡 UI。

## 11.3 视频

`VideoView`（`DDCJ.Video`）是 C++ 注册的控件：

```qml
VideoView {
    source: modelData.rtsp
    onVisibleChanged: visible ? start() : stop()
}
```

属性 `live/status/fps/testPattern` 是只读状态；启停用 `start()/stop()`，没有 `active` 属性。

---

# 12. 与 C++ 的接口

## 12.1 全局对象

```cpp
engine.rootContext()->setContextProperty("AppCore", &core);
engine.rootContext()->setContextProperty("Theme", themeMap);
```

QML 里直接用 `AppCore`、`Theme`，不需要 import。全局名字要少，否则到处都能拿到、职责不清。

## 12.2 属性

```cpp
Q_PROPERTY(QVariantMap deviceStatus READ deviceStatus NOTIFY deviceStatusChanged)
```

对应 QML 的 `AppCore.model.deviceStatus` + 自动更新。**必须写 NOTIFY**，否则绑定不会刷新。

## 12.3 方法

```cpp
Q_INVOKABLE QVariantMap selfCheck(bool manual = false);
public slots: void setManualOutput(int idx, bool on);
```

QML 侧 `AppCore.selfCheck(false)`、`AppCore.model.setManualOutput(0, true)`。

## 12.4 信号

```cpp
signals: void controlFeedback(const QString& text, bool ok);
```

QML 侧 `Connections { target: AppCore.model; function onControlFeedback(text, ok) {...} }`。

## 12.5 注册类型与图片提供者

```cpp
qmlRegisterType<VideoView>("DDCJ.Video", 1, 0, "VideoView");
engine.addImageProvider("aiface", provider);
```

对应 `import DDCJ.Video 1.0` 与 `image://aiface/...`（取景已改 `AiCameraView`，见 §11.2 注）。

## 12.6 生命周期

- C++ 对象由 C++ 管；QML 只持有引用，不负责 delete。
- QML 创建的控件由对象树管；`Loader` 卸载时其 `item` 会被销毁。
- 跨线程要注意：QML 只在 GUI 线程跑，C++ 后台线程的结果必须用信号回到 GUI 线程。

---

# 13. 性能：哪些写法会拖慢

| 写法 | 代价 | 建议 |
|---|---|---|
| 绑定里遍历大数组 | 每次通知都重算 | 先算一次存属性 |
| 整块 map 每秒替换 | 全页绑定重算 | 点数大时改逐字段 NOTIFY |
| 页面常驻 + 定时器不绑 `visible` | 后台持续跑 | `running: page.visible` |
| `Canvas` 高频重绘 | CPU 占用 | 降帧、只在数据变时画 |
| 大图 `asynchronous: false` | 解码卡 UI | 异步 + `sourceSize` |
| 每帧建对象（`Repeater` 大 model） | 构建慢 | 分页/懒加载 |
| 绑定链过深 | 一处变化引发长链 | 减少中间属性 |

本项目可接受"整块 map"，因为单页最多 12 点；这是规模判断，不是通用结论。

---

# 14. 调试：看懂报错

| 报错 | 含义 | 常见原因 |
|---|---|---|
| `ReferenceError: xxx is not defined` | 表达式里用了不存在的名字 | 拼错、作用域不对、初始化顺序 |
| `Unable to assign [undefined] to ...` | 把 `undefined` 赋给有类型的属性 | 键不存在、接口没返回 |
| `Binding loop detected for property` | 绑定互相依赖 | 父子宽高互读 |
| `Cannot assign to non-existent property` | 属性名写错 | 控件没有这个属性 |
| `TypeError: Cannot read property 'x' of undefined` | 对 `undefined` 取成员 | map 还没到、键错 |
| `QML module not found` | import 路径/模块名错 | 未注册或路径不对 |

调试手段：

- `console.log("[提示条]", msg)`：输出到 `run.log`（板上）或终端。
- 看 `qml warning` 的第一行，它通常指出**文件和行号**。
- 绑定问题：临时把表达式换成常量，确认是数据还是绑定。
- 界面不刷新：先查"被依赖属性有没有 NOTIFY"，再查"绑定有没有被 `=` 打断"。

---

# 15. 本项目实证的 20 个坑

1. `width: parent.width` 在布局里 → 卡片只剩 87/136 px；改 `width: sv.width`。
2. 布局里写 `height` 不生效；改 `Layout.preferredHeight`。
3. `ScrollView` 在板上拖不动；改裸 `Flickable`。
4. `Loader` 运行期改 `source` 无效；用 `active`。
5. `Canvas` 数据变不自动重绘；要 `requestPaint()`。
6. toast 宽度读 `contentWidth` 触发 `Binding loop`；改 `TextMetrics`。
7. `visible: opacity > 0.01` 在软件渲染下抓不到；改显式 bool。
8. `Switch.checked` 双向写导致界面/模型不一致。
9. `Repeater` delegate 里 `parent` 不一定是你以为的那个（`MechChar` 曾整条变黑）。
10. 绑定里 `ReferenceError` 会把绑定**永久打死**，之后不再刷新（`FileManager` 的 Tab 索引）。
11. 键名拼错不报错，只得到 `undefined`。
12. `Q_INVOKABLE` 没有通知，必须自己定时刷新。
13. 常驻页面定时器不绑 `visible` → 后台一直跑。
14. 弹层放在页面内会被页面边界裁掉；全屏模态要放窗口级。
15. 绝对坐标弹层在窗口缩放后要重算 `x/y`。
16. `image://` 同一 URL 不重取；要加时间戳。
17. `VideoView` 没有 `active`；用 `start()/stop()`。
18. 页面切换销毁重建会丢滚动位置；改常驻 + `visible`。
19. 文本不设 `wrapMode`，长句被裁；卡片高度不跟 `implicitHeight`，换行被盖。
20. 认证弹层通过后仍会有在途识别结果回来；必须判"已通过"再忽略。

---

# 16. 语法速查表

| 写法 | 含义 |
|---|---|
| `Type { ... }` | 创建一个对象 |
| `id: name` | 文件内引用名 |
| `property type name: value` | 声明属性并绑定 |
| `readonly property` | 只读属性 |
| `required property` | 必须外部注入 |
| `signal foo(int x)` | 声明信号 |
| `onFoo: function(x){...}` | 接信号 |
| `function f(a){...}` | 函数 |
| `Component.onCompleted: ...` | 构建完成回调 |
| `anchors.fill/centerIn/top/...` | 贴住/居中 |
| `Layout.fillWidth/preferredHeight/...` | 布局 |
| `x ? y : z` | 三元 |
| `a === b` / `a !== b` | 严格比较 |
| `a && b` / `a \|\| b` | 短路 |
| `a[b]` | 动态键/下标 |
| `arr.length/push/indexOf` | 数组操作 |
| `x.toFixed(n)` | 保留小数 |
| `Date.now()` / `Qt.formatTime` | 时间 |
| `Timer { interval; repeat; running; onTriggered }` | 定时器 |
| `Repeater { model; delegate }` | 批量生成 |
| `Loader { source; active }` | 动态加载 |
| `Connections { target; function onXxx }` | 跨对象接信号 |
| `Dialog { standardButtons; onAccepted }` | 对话框 |
| `Popup { modal; open(); close() }` | 自定义弹层 |
| `Drawer { edge }` | 侧边抽屉 |
| `Canvas { onPaint }` | 绘图 |
| `Behavior on prop { NumberAnimation { duration } }` | 属性动画 |
| `Text.Wrap/ElideRight/AlignHCenter` | 文本枚举 |
| `Flickable.StopAtBounds` | 滚动边界 |
| `ScrollBar.AsNeeded` | 滚动条策略 |
