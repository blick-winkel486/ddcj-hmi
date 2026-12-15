import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 功能设置(点表 P9): 键名与 0x0000~0x003B 寄存器一一对应
//   0x0000 模块地址 / 0x0001 对外 RS485 波特率 / 0x0002 无线测温告警值 / 0x0003 环境温度告警值
//   0x0004 环境湿度告警值 / 0x0005~0x000C 加热1·2 温控湿控 / 0x0013 烟感告警值
//   0x0014~0x0016 局放 AA·TEV·UHF 告警值 / 0x0017 弧光告警值 / 0x0018 辅助功能模式
//   0x0019 传感器接口2类型 / 0x0036 语音控制 / 0x0037 控制界面开关 / 0x0038 背光延时
//   0x0039 管理员密码 / 0x000D~0x0012 时间设置
// ★ 2026-10-24 按点表收敛:
//   - 删除点表无源的「网络通讯 / 存储间隔 / 电力变比 / 抄表时间」;
//   - 删除点表不存在的各阈值"下限"与"排风阈值"(只有单值告警门限);
//   - "485 波特率"改标为「对外 RS485 波特率」, 默认 9600(屏↔主板链路固定 115200, 改不动);
//   - 门禁密码改为主板 0x0039 ADMIN_CODE(1~9999, 默认 1234), 与人脸认证兜底同一口径。
// ★ 下发协议: 0x10/0x0F 不启用, applySettings 逐项 0x06 写单寄存器; 0x003B 禁写。
// ★ 行末单位/寄存器地址注记：12px + font.bold，不要退回 11px 常规体。
//   板端逐像素量过（取盒内最暗像素对底色）：
//     11px 常规 ink3  3.63:1   ← 标称 9.06:1，拉丁笔画只到六七成覆盖
//     12px 常规 ink3  3.90:1   ← 加大字号救不回来，笔画是等比变细的
//     12px 粗体 ink3  8.25:1   ← 暗像素数 52→167，加粗才是这一档的杠杆
//   含汉字的注记不用加粗：汉字笔画重叠，11~14px 都能拿到满覆盖。
//   ⚠ font.weight: Font.Medium 在本机是空操作（VF 只注册了 400/700 两档，
//     500 就近落到 400，像素一模一样）；要变粗只能写 font.bold: true。
PageBase {
    title: "参数设置"
    contentSpacing: 12
    id: page
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("系统")
    property bool unlocked: false
    property var st: AppCore.subsys.settings
    // ★ 2026-12-08 草稿回滚：页面是常驻 Loader，切走不销毁。
    //   G-038（2026-12-10）：orig 快照 / dirty / saved / 回滚语义已下沉到 C++
    //   ParamDraft（param_draft.h），本页只调用 API；未点“应用并下发”就切走 →
    //   rollbackDraft() 返回 dirty 键的原值并逐项写回，避免“没保存却一直显示改后的值”。
    property var draft: AppCore.paramDraft
    // 输入控件显式注册表：回填只按 fieldKey 查表，不在每次刷新时递归整棵对象树。
    property var inputRegistry: ({})
    Component.onCompleted: { registerInputs(); resetDraft() }
    function commit(k, v){ draft.setValue(k, v); AppCore.subsys.setSetting(k, v) }

    // K42：参数草稿只写屏侧 m_settings，供 K43 的既有批量下发链使用。
    //   接口2/背光/密码的即时 doWriteParam() 槽一律不得再由编辑动作调用。
    //   点击“应用并下发”之前，任何参数编辑都不产生主板帧。
    readonly property int draftCount: draft.isDirty() ? draft.dirtyKeys().length : 0

    // ★ K11：弧光 mW/cm² → 点表 raw 0~1024 的唯一换算入口（与 info_parse.h
    //   的 arclight::kRawToMw=0.01 同一口径）。显示方向由 Input.srcScale 承担
    //   （存储 raw × 0.01 = 显示 mW/cm²），提交方向由这里承担。
    function toRawArc(mw) { return Math.round(Number(mw) / 0.01) }
    // R2-F-26：每个控件的合法域都从 SettingReg 元数据读取，不再手写第二套范围。
    function spec(key) { return AppCore.subsys.settingSpec(key) }
    function validRange(v, key) {
        var s = page.spec(key)
        if (!s || !isFinite(v)) return false
        return v >= s.min && v <= s.max
    }
    function commitRange(key, v, rawText) {
        if (String(rawText).replace(/^\s+|\s+$/g, "").length === 0) {
            page.saveStateMsg = "输入为空，未写入草稿"; return
        }
        if (!page.validRange(v, key)) { page.saveStateMsg = "输入超出允许范围，未写入草稿"; return }
        page.commit(key, v)
    }

    // ★ 2026-12-11：人脸比对阈值从「人脸库」页迁到本页。
    //   它是出厂标定参数（SFace 余弦相似度，出厂 0.363），原先摆在人脸库里与
    //   "录入/删除人员"混在一起、还直接显示数字，属于调试信息外露；现场随手改
    //   会把"能否刷脸下发"的责任推给值班员。这里沿用本页口径：未解锁只读。
    property real faceThreshold: 0.363
    property string faceThresholdMsg: ""
    function syncFaceThreshold() {
        var t = Number(AppCore.subsys.faceInfo().threshold)
        if (t > 0.0 && t <= 1.0) page.faceThreshold = t
    }
    function commitFaceThreshold(v) {
        if (!(v >= 0.100 && v <= 0.990)) {
            page.faceThresholdMsg = "请输入 0.100 ~ 0.990 之间的数值"
            return
        }
        var e = AppCore.subsys.setFaceThreshold(v)
        if (e && e.length > 0) {
            page.faceThresholdMsg = "写入失败：" + e
            return
        }
        page.faceThreshold = v
        page.faceThresholdMsg = "已保存 " + v.toFixed(3)
    }
    // 页面常驻 Loader，切走不销毁 —— 每次进入重新读一次库里的真值
    // ★ 第二轮审计 K14（2026-12-12）：**离页即锁定**。
    //   原来 onVisibleChanged 只管进来时读真值，`unlocked` 一直留着 ——
    //   解锁 → 切走 → 另一个人切回来，参数修改区仍可写，
    //   等于"进入参数设置需操作密码"这道边界被常驻 Loader 抹掉了。
    //   这里在离开时主动作废，并同步通知后端（审计/日志留一条"为什么又锁上了"）。
    onVisibleChanged: {
        if (visible) {
            syncFaceThreshold()
            // ★ K43：进入页面清掉上一次的保存结果提示（否则旧提示会跟着新一次进来）
            saveStateMsg = ""
        } else {
            // 离开页面：先自己复位，再让后端广播（其它页面/将来复用同一门闩时有据可依）
            if (unlocked) {
                unlocked = false
                AppCore.invalidateParamUnlock("离页")
            }
        }
    }
    // ★ K14：熄屏（main.qml 的 onBlankedChanged）与管理员密码变更走后端统一通知。
    //   只认这一个信号源，不在页面里另判一遍熄屏条件 —— 判据要收一处。
    Connections {
        target: AppCore
        function onParamUnlockInvalidated(reason) {
            if (page.unlocked) {
                page.unlocked = false
                page.paramLockMsg = "已重新锁定（" + reason + "），请重新输入密码"
            }
        }
    }
    // ★ 2026-12-15：主板配置区真值回填后，必须**命令式**写回输入框。
    //   原因：onCompleted 的 resetDraft() 已经给每个 Input.text 赋过一次值，
    //   QML 的 `text: page.st[key]` 绑定在那一刻就断了 —— 之后只改 m_settings
    //   不会让框里的数字变。这里补上"后端刷新 → 前端重填"这根线：
    //     · 非脏且无输入框在编辑：安全回填；
    //     · 强制刷新（参数批次失败后按主板真值纠偏）：连草稿基线一起重置，
    //       否则"改回原值 = 不脏"会对着过期快照判断（cfg_sync::shouldRebaseDraft）。
    //   ★ 为什么要单独判 activeFocus：草稿只在 onEditingFinished 时才变脏，
    //     光看 isDirty 挡不住"软键盘已弹出、正在输入但还没点完成"那一段 ——
    //     K06 原文要求"避免简单每次覆盖用户正在编辑的值"，这里就是那个边界。
    function anyInputFocused() {
        for (var k in inputRegistry) {
            var c = inputRegistry[k]
            if (c && c.activeFocus) return true
        }
        return false
    }
    Connections {
        target: AppCore.subsys
        function onSettingsChanged() {
            if (!page.draft.isDirty() && !page.anyInputFocused())
                page.refillInputs(AppCore.subsys.settings)
        }
        function onSettingsForcedRefresh() { page.resetDraft() }
    }
    // 锁定原因提示（原来统一显示"密码错误，请重试"，锁定时也说错了原因）
    property string paramLockMsg: ""
    // ★ K43：保存结果提示（区分"已下发 / 未下发 / 校验失败"三种）。
    //   与 paramLockMsg 分开，因为二者的来源和消失时机不同。
    property string saveStateMsg: ""
    // text 绑 page.st[key] 会被用户编辑撕断，程序改 st 不会自动回显输入框。
    // 逐项按 fieldKey 命令式回填（Input.qml 的 fieldKey + 递归 children 查找）。
    // ★ G-192（2026-12-10，层级敏感，短期保留）：这是一次"运行时遍历对象树找控件"。
    //   依赖三条不成文的约定：① 每个输入框都显式设 fieldKey；② fieldKey 与设置键同名；
    //   ③ 输入框必须是 page 的**子孙**（Repeater 委托、Loader 内容都算，弹窗里不算）。
    //   任何一条被破坏（把输入框挪进 DialogCard、改成 model/delegate 动态生成、
    //   或 fieldKey 写错一个字母）都不会报错，表现只是"程序改了值但框里没变"。
    //   长期随 G-038 改成显式注册（页面自己列出 [键, 控件] 对照），本轮只登记风险。
    function registerInputs() {
        var registry = ({})
        function walk(it) {
            if (!it || it.children === undefined) return
            for (var i = 0; i < it.children.length; ++i) {
                var c = it.children[i]
                if (c && c.fieldKey !== undefined && c.fieldKey !== "")
                    registry[c.fieldKey] = c
                walk(c)
            }
        }
        walk(page)
        inputRegistry = registry
    }
    function refillInputs(src) {
        for (var key in inputRegistry) {
            var c = inputRegistry[key]
            if (!c) continue
            if (c.setFromSource !== undefined) c.setFromSource(src[key])
            else c.text = src[key]
        }
    }
    function resetDraft() { registerInputs(); draft.reset(st); refillInputs(st) }
    function markSaved()  { draft.commit() }
    function rollbackDraft() {
        // 已点过“应用并下发”的离开不回滚（C++ 内部按 saved 判断），也不重填输入框。
        var wasSaved = draft.isSaved()
        var restore = draft.rollback()
        if (wasSaved) return
        for (var k in restore) AppCore.subsys.setSetting(k, restore[k])
        refillInputs(AppCore.subsys.settings)
    }

    // 分组统一成"白卡 + 圆角 + 1px 描边 + 墨色标题"。
    // ★ 不再继承 GroupBox：它的 label 由 Basic 样式单独定位，标题既压不住卡片
    //   圆角，还会拖出一条灰底标签条（截图里像给每组贴了张灰纸）。用 Rectangle
    //   自己搭，标题就在卡片内左上，跟其余页的 Card 完全一致。
    component Section: Rectangle {
        id: sec
        property string title: ""
        default property alias content: body.data
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: body.implicitHeight + 28
        radius: Theme.rCard
        color: Theme.surface
        border.width: 1
        border.color: Theme.line
        // ★ 未解锁时不整页褪色：锁的是"能不能改"，不是"能不能看"。

        ColumnLayout {
            id: body
            x: 14; y: 14
            width: parent.width - 28
            spacing: 10
            Label {
                text: sec.title
                font.pixelSize: 15; font.bold: true
                color: Theme.ink
            }
        }
    }

    // ★ ScrollView 在这里不滚（2026-10-27 实测）：它靠"内容项的 implicit 尺寸"推 contentHeight，
    //   而本页内容项又用 height: Math.max(implicitHeight, page.height) 顶住了视口高度，
    //   结果 contentHeight 恒等于视口高 → 滚不动，页面下半部分（时间设置/语音控制/
    //   接口2类型/背光/密码）在真机上根本够不到。
    //   改用 Flickable + 显式 contentHeight（= 内层布局的 implicitHeight），行为确定。

    // ---------- 密码门禁(0x0039) ----------
    Card {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        color: Theme.surface
        border.color: Theme.line
        Layout.preferredHeight: 64
        Rectangle { width: 4; height: parent.height - 20; radius: 2; color: unlocked ? Theme.ok : Theme.line2; anchors.left: parent.left; anchors.leftMargin: 10; anchors.verticalCenter: parent.verticalCenter }
        RowLayout { anchors.fill: parent; anchors.leftMargin: 26; anchors.rightMargin: 14; anchors.topMargin: 10; anchors.bottomMargin: 10; spacing: 10
            ColumnLayout {
                Layout.fillWidth: true; spacing: 2
                Label { text: unlocked ? "已解锁，可修改参数" : "参数修改需输入操作密码"
                    font.pixelSize: 15; color: unlocked ? Theme.ok : Theme.ink3 }
                // ★ K14：把"为什么又锁上了"说出来。原来复位后界面只会静默变回
                //   "参数修改需输入操作密码"，用户以为是界面抽风 ——
                //   而实际原因（离页/熄屏/改密码）恰恰是安全边界生效的证据。
                Label {
                    visible: page.paramLockMsg.length > 0 && !unlocked
                    text: page.paramLockMsg
                    font.pixelSize: 12; color: Theme.warn
                    wrapMode: Text.WordWrap; Layout.fillWidth: true
                }
            }
            Item { Layout.fillWidth: true }
            Btn { text: unlocked ? "锁定" : "输入密码"
                variant: unlocked ? "outline" : "primary"; tone: Theme.primaryFill; fs: 14
                Layout.preferredHeight: 52; Layout.preferredWidth: 108
                onClicked: unlocked ? (unlocked = false) : pwd.open() }
        }
    }


    // R2-F-26：点表未明确的阈值域是屏侧工程限制，不是主板法定范围。
    Label {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        text: "温湿度、烟雾及局放阈值范围由屏侧工程限制；点表仅给出默认值，需现场联调确认。"
        color: Theme.warn; font.pixelSize: 12; wrapMode: Text.WordWrap
    }

    // 当前输入有未通过字段 validator 的项时禁止应用，避免“界面允许、保存才拒绝”。
    readonly property bool inputsValid: {
        function walk(it) {
            if (!it || it.children === undefined) return true
            for (var i = 0; i < it.children.length; ++i) {
                var c = it.children[i]
                if (c && c.fieldKey !== undefined && c.acceptableInput === false) return false
                if (!walk(c)) return false
            }
            return true
        }
        return walk(page)
    }

    // ---------- 通讯与显示 ----------
    Section {
        title: "通讯与显示"; enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 10
                Label { text: "状态标题"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.fillWidth: true; font.pixelSize: 14
                    fieldKey: "title"; text: page.st["title"]
                    onEditingFinished: page.commit("title", text) } }
            RowLayout { spacing: 10
                Label { text: "模块地址"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 90; font.pixelSize: 14
                    fieldKey: "moduleAddr"; text: page.st["moduleAddr"]; validator: IntValidator { bottom: page.spec("moduleAddr").min; top: page.spec("moduleAddr").max }
                    onEditingFinished: page.commitRange("moduleAddr", Number(text), Number(text)) }
                Label { text: page.spec("moduleAddr").rangeText; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 10
                Label { text: "对外 485 波特率"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                // ★ G-100：初值 + 回写样板收进 BoundSelect（indexOf 映射走 readIndex）
                BoundSelect { id: baudSel; Layout.preferredWidth: 120; font.pixelSize: 13
                    model: ["2400","4800","9600","19200","38400","76800"]
                    source: AppCore.subsys
                    notifySignal: "settingsChanged"
                    readIndex: function() { return baudSel.model.indexOf(String(page.st["baud"])) }
                    commit: function(idx, text) { page.commit("baud", text) } }
                Label { text: "9600~115200"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
        }
    }

    // ---------- 越限告警阈值 ----------
    Section {
        title: "越限告警阈值"; enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 8
                Label { text: "无线测温"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "wtAlarm"; text: page.st["wtAlarm"]
                    validator: DoubleValidator { bottom: page.spec("wtAlarm").min; top: page.spec("wtAlarm").max; decimals: page.spec("wtAlarm").decimals }
                    onEditingFinished: page.commitRange("wtAlarm", Number(text), Number(text)) }
                Label { text: "℃"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "环境温度"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "envTempAlarm"; text: page.st["envTempAlarm"]
                    validator: DoubleValidator { bottom: page.spec("envTempAlarm").min; top: page.spec("envTempAlarm").max; decimals: page.spec("envTempAlarm").decimals }
                    onEditingFinished: page.commitRange("envTempAlarm", Number(text), Number(text)) }
                Label { text: "℃"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "环境湿度"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "envHumAlarm"; text: page.st["envHumAlarm"]
                    validator: DoubleValidator { bottom: page.spec("envHumAlarm").min; top: page.spec("envHumAlarm").max; decimals: page.spec("envHumAlarm").decimals }
                    onEditingFinished: page.commitRange("envHumAlarm", Number(text), Number(text)) }
                Label { text: "%RH"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "烟感浓度"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "smokeAlarm"; text: page.st["smokeAlarm"]
                    validator: IntValidator { bottom: page.spec("smokeAlarm").min; top: page.spec("smokeAlarm").max }
                    onEditingFinished: page.commitRange("smokeAlarm", Number(text), Number(text)) }
                Label { text: "ppm"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "弧光"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                // ★ K11：点表 0x0017 是 raw 0~1024（默认 500），现场按 mW/cm² 读数。
                //   srcScale 0.01：存储 500 → 显示 5.00，提交 5.00 → 存 500。
                //   与弧光页的强度/阈值同一物理口径，不再出现"500 mW/cm²"。
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "fireAlarm"
                    srcScale: 0.01; srcDecimals: 2
                    text: page.st["fireAlarm"]
                    validator: DoubleValidator { bottom: page.spec("fireAlarm").min; top: page.spec("fireAlarm").max; decimals: page.spec("fireAlarm").decimals }
                    onEditingFinished: {
                        if (!page.validRange(Number(text), "fireAlarm")) return
                        page.commit("fireAlarm", page.toRawArc(Number(text)))
                    } }
                Label { text: "mW/cm²"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
        }
    }

    // ---------- 局放告警阈值 ----------
    Section {
        title: "局放告警阈值"; enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 8
                Label { text: "超声波 AA"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "aaAlarm"; text: page.st["aaAlarm"]
                    validator: IntValidator { bottom: page.spec("aaAlarm").min; top: page.spec("aaAlarm").max }
                    onEditingFinished: page.commitRange("aaAlarm", Number(text), Number(text)) }
                Label { text: "dBμV"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "地电波 TEV"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "tevAlarm"; text: page.st["tevAlarm"]
                    validator: IntValidator { bottom: page.spec("tevAlarm").min; top: page.spec("tevAlarm").max }
                    onEditingFinished: page.commitRange("tevAlarm", Number(text), Number(text)) }
                Label { text: "dBmV"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "特高频 UHF"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 74; font.pixelSize: 14; fieldKey: "uhfAlarm"; text: page.st["uhfAlarm"]
                    validator: IntValidator { bottom: page.spec("uhfAlarm").min; top: page.spec("uhfAlarm").max }
                    onEditingFinished: page.commitRange("uhfAlarm", Number(text), Number(text)) }
                Label { text: "dBm"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
        }
    }

    // ---------- 加热温控(0x0005~0x000C) ----------
    Section {
        title: "加热温控"; enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 8
                Label { text: "加热1 启/停"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat1TStart"; text: page.st["heat1TStart"]
                    validator: DoubleValidator { bottom: page.spec("heat1TStart").min; top: page.spec("heat1TStart").max; decimals: page.spec("heat1TStart").decimals }
                    onEditingFinished: page.commitRange("heat1TStart", Number(text), Number(text)) }
                Label { text: "/" }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat1TStop"; text: page.st["heat1TStop"]
                    validator: DoubleValidator { bottom: page.spec("heat1TStop").min; top: page.spec("heat1TStop").max; decimals: page.spec("heat1TStop").decimals }
                    onEditingFinished: page.commitRange("heat1TStop", Number(text), Number(text)) }
                Label { text: "℃"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "加热1 湿启/停"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat1HStart"; text: page.st["heat1HStart"]
                    validator: DoubleValidator { bottom: page.spec("heat1HStart").min; top: page.spec("heat1HStart").max; decimals: page.spec("heat1HStart").decimals }
                    onEditingFinished: page.commitRange("heat1HStart", Number(text), Number(text)) }
                Label { text: "/" }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat1HStop"; text: page.st["heat1HStop"]
                    validator: DoubleValidator { bottom: page.spec("heat1HStop").min; top: page.spec("heat1HStop").max; decimals: page.spec("heat1HStop").decimals }
                    onEditingFinished: page.commitRange("heat1HStop", Number(text), Number(text)) }
                Label { text: "%RH"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "加热2 启/停"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat2TStart"; text: page.st["heat2TStart"]
                    validator: DoubleValidator { bottom: page.spec("heat2TStart").min; top: page.spec("heat2TStart").max; decimals: page.spec("heat2TStart").decimals }
                    onEditingFinished: page.commitRange("heat2TStart", Number(text), Number(text)) }
                Label { text: "/" }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat2TStop"; text: page.st["heat2TStop"]
                    validator: DoubleValidator { bottom: page.spec("heat2TStop").min; top: page.spec("heat2TStop").max; decimals: page.spec("heat2TStop").decimals }
                    onEditingFinished: page.commitRange("heat2TStop", Number(text), Number(text)) }
                Label { text: "℃"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "加热2 湿启/停"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat2HStart"; text: page.st["heat2HStart"]
                    validator: DoubleValidator { bottom: page.spec("heat2HStart").min; top: page.spec("heat2HStart").max; decimals: page.spec("heat2HStart").decimals }
                    onEditingFinished: page.commitRange("heat2HStart", Number(text), Number(text)) }
                Label { text: "/" }
                Input { Layout.preferredWidth: 62; font.pixelSize: 14; fieldKey: "heat2HStop"; text: page.st["heat2HStop"]
                    validator: DoubleValidator { bottom: page.spec("heat2HStop").min; top: page.spec("heat2HStop").max; decimals: page.spec("heat2HStop").decimals }
                    onEditingFinished: page.commitRange("heat2HStop", Number(text), Number(text)) }
                Label { text: "%RH"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
        }
    }

    // ---------- 系统与外设 ----------
    Label {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        visible: unlocked && page.draftCount > 0
        text: "有 " + page.draftCount + " 项未应用修改；切走页面将放弃，不会写入主板。"
        font.pixelSize: 13; color: Theme.warn
        wrapMode: Text.WordWrap
    }
    Section {
        title: "系统与外设（修改只进草稿，应用后才下发）"; enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 8
                Label { text: "传感器接口2"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                // ★ G-100：初值 + 回写样板收进 BoundSelect（取值来自 settings 草稿，走 readIndex）
                BoundSelect { id: sensorSel; Layout.preferredWidth: 130; font.pixelSize: 13
                    model: ["不使用","弧光","烟感","机械特性"]
                    source: AppCore.subsys
                    notifySignal: "settingsChanged"
                    readIndex: function() { return page.st["sensor2Type"] }
                    commit: function(idx, text) { page.commit("sensor2Type", idx) } }
                Label { text: "应用后生效"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "背光延时熄屏"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Stepper { from: page.spec("backlight").min; to: page.spec("backlight").max; stepSize: 1
                    value: page.st["backlight"]; Layout.preferredWidth: 160
                    // onValueModified 只在用户交互时触发(Qt 5.14+), 避免与 value 绑定互推成环
                    onValueModified: page.commit("backlight", value) }
                Label { text: "分钟；0=常亮；应用后生效"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "控制界面"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                // ★ G-100：同 DeviceStatus，命令式初值 + controlChanged 回写收进 BoundToggle
                BoundToggle { id: ctlTg; text: checked ? "已进入" : "已退出"
                    source: AppCore.model
                    valueProp: "controlEnabled"
                    notifySignal: "controlChanged"
                    commit: function(v) { AppCore.model.setControlInterface(v) } }
                Label { text: "开 / 关"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            RowLayout { spacing: 8
                Label { text: "管理员密码"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { id: f_admin; Layout.preferredWidth: 90; font.pixelSize: 14
                    echoMode: TextInput.Password; fieldKey: "adminCode"; text: page.st["adminCode"]
                    validator: IntValidator { bottom: page.spec("adminCode").min; top: page.spec("adminCode").max } }
                Btn { text: "存入草稿"; variant: "outline"; fs: 13
                    enabled: f_admin.acceptableInput && Number(f_admin.text) >= 1
                    Layout.preferredHeight: 52; Layout.preferredWidth: 104
                    onClicked: {
                        var v = Number(f_admin.text)
                        if (!page.validRange(v, "adminCode")) return
                        page.commit("adminCode", v)
                        f_admin.text = ""
                        page.saveStateMsg = "新密码已存入草稿；离开页面将放弃，点“应用并下发到主板”才写主板"
                    } }
                Label { text: "1~9999"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
        }
    }

    // ---------- 时间设置(0x000D~0x0012, 本板无 RTC 电池 → 开机对时) ----------
    Section {
        title: "时间设置"
        // 对时/语音同属"改参数"，未解锁时不许操作（原缺此行 → 未输密码也能对时/发语音）
        enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 10
                Label { text: "主板时钟"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Label { text: AppCore.model.boardClock; font.pixelSize: 15; font.bold: true; color: Theme.ink } }
            Btn {
                Layout.fillWidth: true; Layout.preferredHeight: 52
                text: "用本机时间给主板对时"
                variant: "primary"; tone: Theme.primaryFill; fs: 14
                onClicked: AppCore.model.syncTimeToBoard()
            }
        }
    }

    // ---------- 语音控制(0x0036) ----------
    Section {
        title: "语音控制"
        enabled: unlocked
        GridLayout { columns: 4; rowSpacing: 6; columnSpacing: 6; Layout.fillWidth: true
            Repeater {
                model: ["静音","开音","音量-","音量+","唤醒","退出","允许","禁止"]
                Btn {
                    Layout.fillWidth: true; Layout.preferredHeight: 52
                    text: modelData; fs: 13
                    variant: "neutral"
                    onClicked: AppCore.model.voiceCommand(index)
                }
            }
        }
    }

    // ---------- 人脸识别（放在最后：属于出厂标定，不是日常要看的项） ----------
    Section {
        title: "人脸识别"; enabled: unlocked
        ColumnLayout { spacing: 8; Layout.fillWidth: true
            RowLayout { spacing: 8
                Label { text: "比对阈值"; Layout.preferredWidth: 118; font.pixelSize: 14; color: Theme.ink2 }
                Input { Layout.preferredWidth: 90; font.pixelSize: 14
                    text: page.faceThreshold.toFixed(3)
                    validator: DoubleValidator { bottom: 0.100; top: 0.990; decimals: 3 }
                    onEditingFinished: page.commitFaceThreshold(Number(text)) }
                Label { text: "调高更严 / 调低更松"; font.pixelSize: 12; font.bold: true; color: Theme.muted } }
            Label {
                Layout.fillWidth: true; font.pixelSize: 12; color: Theme.ink3
                wrapMode: Text.WordWrap
                text: page.faceThresholdMsg !== "" ? page.faceThresholdMsg
                      : "出厂按现场光照与人员标定一次即可，日常无需调整。"
            }
        }
    }

    // ---------- 下发 / 复归 / 清除 ----------
    Btn {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 52
        text: draft.isDirty() ? "应用并下发到主板（" + draft.dirtyKeys().length + " 项）" : "应用并下发到主板"
        enabled: unlocked && draft.isDirty()
        variant: "primary"; tone: Theme.primaryFill; fs: 15
        onClicked: {
            // ★ K42：编辑动作已全部移除即时 doWriteParam()，到这里才进入既有 K43 批量链。
            //   Dispatched 也只代表入队，不代表主板真实终态。
            // ★ 第二轮审计 K43 / R2-F-21（2026-12-12）：**不再无条件 markSaved()**。
            //   原来这行是 `AppCore.subsys.applySettings(); page.markSaved()` ——
            //   无论校验失败、全跳过还是真下发，界面都标"已保存"，离开页面也不回滚。
            //   于是"改好没生效"与"改好已生效"在屏上长得一模一样。
            //
            //   现在按后端返回的批次结果分支：
            //     Dispatched  → 已进入下发闭环，草稿转"已保存"，等批次终态再纠偏；
            //     NothingToDo→ 一帧没发（全是未变/被跳过的项），**不标 saved**；
            //     Rejected    → 校验失败整批拒绝，**保留草稿**，用户还能改。
            //   ApplyResult 对应的整数值（见 applySettingsForUi）：
            //     0=Dispatched 1=NothingToDo 2=Rejected
            var passwordRequested = draft.orig()["adminCode"] !== st["adminCode"]
            var r = AppCore.subsys.applySettingsForUi()
            if (r === 0) {
                page.markSaved()
                // K14：密码修改一旦交给主板就必须重新验证，不能继续沿用旧解锁态。
                // 这里只作废解锁，不把 Dispatched 冒充密码已变更成功。
                if (passwordRequested)
                    AppCore.invalidateParamUnlock("管理员密码修改已下发，需重新验证")
                page.saveStateMsg = "修改已交给下发队列，尚未确认主板终态；最终结果以批次回执为准"
            } else if (r === 1) {
                // 后端已经 emit userNotify 说明了原因，这里不再重复弹提示
                page.saveStateMsg = "未下发任何帧（改动项都不适用），参数未变更"
            } else {
                page.saveStateMsg = "校验未通过，整批未下发；请按提示改正后再保存"
            }
        }
    }
    // ★ K43：把保存结果如实显示在按钮下面。
    //   原来这个位置什么都没有 —— 用户点完按钮只能靠顶部 toast 判断，
    //   而 toast 会被后续消息顶掉，回看时无从确认"上次到底存没存进去"。
    Label {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        visible: page.saveStateMsg.length > 0
        text: page.saveStateMsg
        color: Theme.warn; font.pixelSize: 13
        wrapMode: Text.WordWrap; lineHeight: 1.4
    }
    RowLayout {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.bottomMargin: 8; spacing: 12
        Btn {
            Layout.fillWidth: true; Layout.preferredHeight: 52; text: "装置复归"
            variant: "neutral"; fs: 14
            onClicked: AppCore.model.deviceReset()
        }
        Btn {
            Layout.fillWidth: true; Layout.preferredHeight: 52; text: "清除操作记录"
            variant: "dangerOutline"; fs: 14
            onClicked: { clearOp.what = "操作"; clearOp.open() }
        }
    }
    Item { Layout.fillHeight: true }

    // 密码门禁弹窗(0x0039 ADMIN_CODE: 1~9999, 默认 1234)
    DialogCard {
        id: pwd; title: "请输入操作密码"
        focusTarget: pwdInput
        w: 420
        okText: "验证"
        contentItem: ColumnLayout { spacing: 12
            Label { id: pwdTip; text: "修改参数需验证密码"; color: Theme.ink
                Layout.fillWidth: true; font.pixelSize: 15 }
            Input { id: pwdInput; echoMode: TextInput.Password; placeholderText: "1~9999"
                Layout.fillWidth: true
                validator: IntValidator { bottom: 1; top: 9999 } } }
        onAccepted: {
            // ★ 第二轮审计 K14（2026-12-12）：改用 passwordCheckDetailed，
            //   不要再用 verifyPassword 这个 bool 壳。
            //   原来所有失败都显示"密码错误，请重试"，而实际上有四种完全不同的原因：
            //     · 密码已锁定（连续 5 次，需等 60 秒）——说成"密码错误"会让人继续猛输；
            //     · 参数未同步（上电配置区还没读全）——这不是用户的错，等一下就好；
            //     · 剩余次数——用户需要知道还能试几次；
            //     · 真的输错了。
            //   把这四种混成一句，现场只会反复重试同一个动作。
            var e = AppCore.model.passwordCheckDetailed(pwdInput.text)
            if (e === "") {
                unlocked = true
                paramLockMsg = ""
                pwdInput.text = ""
            } else {
                pwdInput.text = ""
                // accept() 会把弹窗收掉，密码错必须让框留在屏上，否则那句提示
                // 只闪在一帧里，用户看到的是弹窗自己消失
                pwd.open()
                Qt.callLater(function() {
                    pwdTip.text = e        // 后端已经给了可直接上屏的中文原因
                    pwdTip.color = Theme.danger
                })
            }
        }
        onOpened: { pwdInput.text = ""; pwdTip.text = "修改参数需验证密码"; pwdTip.color = Theme.ink; }
    }

    DialogCard {
        id: clearOp
        title: "二次确认"
        mode: "danger"
        okText: "清除操作记录"
        property string what: "操作"
        contentItem: ColumnLayout {
            spacing: 8
            Label { text: "确认清除全部操作记录？"
                Layout.fillWidth: true; font.pixelSize: 15; color: Theme.ink; wrapMode: Text.WordWrap }
            // 与事件记录页同一口径：主板没有"操作记录条数"寄存器，
            // 只能确认"已下发"，不能承诺"主板已清"。
            Label { text: "会清空主板操作记录并清空本页列表。主板是否已清无法回读确认。"
                Layout.fillWidth: true; font.pixelSize: 12; color: Theme.ink3
                lineHeight: 1.5; wrapMode: Text.WordWrap }
        }
        onAccepted: AppCore.model.clearOperationLog()
    }

    // 截图模式用（见 main.qml shotDialog）：登记本页全部弹窗，弹窗才能进验收图
    readonly property var shotDialogList: [pwd, clearOp]
}
