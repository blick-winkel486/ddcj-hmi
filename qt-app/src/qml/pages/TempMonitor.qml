import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 无线测温（参考稿 slide 3）
//   12 点 = 4 组 × 3 相；0x010B~0x0116 温度，0x0125 在线位，0x0102 告警位。
//   组页签在上，A/B/C 三相大数字卡；点卡片看历史。
// ============================================================
PageBase {
    id: page
    title: "无线测温"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("数据")
    actionText: "测温历史"
    onActionClicked: {
        page.trendSourceGroup = page.group
        AppCore.requestOpenSection("趋势曲线")
    }
    // 来源上下文放在页面常驻对象上；main.qml 仅转发 requestOpenSection，不增加耦合。
    property string trendSourceGroup: ""

    // 2026-12-10 / G-087：分级处理，仅示范最重页。页面常驻（切页只改 visible），
    //   不可见时不再跟着 tempPointsChanged 重建 3 张卡片列表；进页立即拉一次，
    //   可见期间照常跟随。pts/env 改为快照而非绑定，避免不可见时全量求值。
    readonly property bool pageActive: page.visible
    property var pts: []
    property string group: "上触臂"
    property var shown: []
    readonly property var groups: ["上触臂", "下触臂", "母排", "进出线"]

    function groupPoints() {
        var gi = page.groups.indexOf(page.group)
        if (gi < 0) gi = 0
        var out = []
        for (var i = gi * 3; i < gi * 3 + 3 && i < page.pts.length; ++i)
            out.push(page.pts[i])
        return out
    }
    function refreshShown() {
        page.pts = AppCore.model.tempPoints
        page.shown = page.groupPoints()
    }
    onGroupChanged: if (pageActive) refreshShown()
    onPageActiveChanged: if (pageActive) refreshShown()
    Component.onCompleted: refreshShown()
    Connections {
        target: AppCore.model
        function onTempPointsChanged() { if (page.pageActive) page.refreshShown() }
    }
    function levelText(l){ return !AppCore.model.stateKnown ? "未知" : (l < 0 ? "失联" : (l >= 2 ? "告警" : (l === 1 ? "注意" : "在线"))) }
    function levelColor(l){ return !AppCore.model.stateKnown ? Theme.warn : (l < 0 ? Theme.muted : (l >= 2 ? Theme.danger : (l === 1 ? Theme.warn : Theme.ok))) }
    function valueColor(l){ return !AppCore.model.stateKnown ? Theme.warn : (l < 0 ? Theme.muted : (l >= 2 ? Theme.danger : (l === 1 ? Theme.warn : Theme.ink))) }

    // R2-U-19：历史接口只有 MM-DD / YYYY-MM，没有 epoch。按可用日期映射，
    //   不伪造具体时刻；缺失日期不插值，单点只画点，不假装成趋势。
    function historyOrdinal(label, monthly) {
        var p = String(label).split("-")
        if (p.length !== 2) return NaN
        var y = monthly ? Number(p[0]) : new Date().getFullYear()
        var m = Number(monthly ? p[1] : p[0]), d = monthly ? 1 : Number(p[1])
        if (!isFinite(y) || !isFinite(m) || !isFinite(d)) return NaN
        return Date.UTC(y, m - 1, d) / 86400000
    }
    function historyLabelAt(t, monthly) {
        var dt = new Date(t * 86400000)
        var mm = String(dt.getUTCMonth() + 1).padStart(2, "0")
        return monthly ? dt.getUTCFullYear() + "-" + mm : mm + "-" + String(dt.getUTCDate()).padStart(2, "0")
    }
    function historySummary(d, monthly) {
        if (!d || d.length === 0) return "暂无数据"
        var count = 0
        for (var i = 0; i < d.length; ++i) if (isFinite(historyOrdinal(d[i].label, monthly))) ++count
        if (count < 2) return "数据不足，暂不能形成趋势（" + count + " 个有效点）"
        return count + " 个有效点 · 日期精度，缺失日期不插值"
    }
    function historyThreshold() {
        var v = Number(AppCore.subsys.settings["wtAlarm"])
        return isFinite(v) ? v.toFixed(1) : "--"
    }
    function paintHistory(ctx, d, fillColor, lineColor, w, h, monthly) {
        ctx.clearRect(0, 0, w, h);
        if (!d || d.length === 0) return;
        var points = [], mx = -1e9, mn = 1e9
        for (var i = 0; i < d.length; ++i) {
            var t = historyOrdinal(d[i].label, monthly), avg = Number(d[i].avg)
            var hi = Number(d[i].max), lo = Number(d[i].min)
            if (!isFinite(t) || !isFinite(avg) || !isFinite(hi) || !isFinite(lo)) continue
            points.push({ t: t, avg: avg, max: hi, min: lo })
            mx = Math.max(mx, hi); mn = Math.min(mn, lo)
        }
        if (points.length === 0) return
        var minT = Infinity, maxT = -Infinity
        for (i = 0; i < points.length; ++i) { minT = Math.min(minT, points[i].t); maxT = Math.max(maxT, points[i].t) }
        var threshold = Number(historyThreshold())
        if (isFinite(threshold)) { mx = Math.max(mx, threshold); mn = Math.min(mn, threshold) }
        var pad = (mx - mn) * 0.15 + 1; mx += pad; mn -= pad;
        var plotW = Math.max(1, w - 70), span = maxT - minT
        var X = function(t){ return span > 0 ? (t - minT) / span * plotW : plotW / 2; };
        var Y = function(v){ return h - (v - mn) / (mx - mn) * h; };
        ctx.fillStyle = Theme.ink3; ctx.font = "12px sans-serif"
        ctx.fillText(mx.toFixed(1), 2, 14); ctx.fillText(mn.toFixed(1), 2, h - 18)
        ctx.fillText(historyLabelAt(minT, monthly), 2, h - 2)
        var endLabel = historyLabelAt(maxT, monthly)
        ctx.fillText(endLabel, w - ctx.measureText(endLabel).width - 2, h - 2)
        if (isFinite(threshold)) {
            var ty = Y(threshold)
            ctx.strokeStyle = Theme.warn; ctx.setLineDash([7, 5]); ctx.beginPath()
            ctx.moveTo(0, ty); ctx.lineTo(w, ty); ctx.stroke(); ctx.setLineDash([])
            ctx.fillStyle = Theme.warn; ctx.fillText("阈值 " + historyThreshold() + "℃", 2, Math.max(14, ty - 4))
        }
        if (points.length > 1) {
            ctx.fillStyle = fillColor; ctx.beginPath();
            for (i = 0; i < points.length; ++i) { if (i === 0) ctx.moveTo(X(points[i].t), Y(points[i].max)); else ctx.lineTo(X(points[i].t), Y(points[i].max)); }
            for (i = points.length - 1; i >= 0; --i) ctx.lineTo(X(points[i].t), Y(points[i].min));
            ctx.closePath(); ctx.fill();
        }
        ctx.strokeStyle = lineColor; ctx.lineWidth = 2; ctx.beginPath();
        for (i = 0; i < points.length; ++i) { if (i === 0) ctx.moveTo(X(points[i].t), Y(points[i].avg)); else ctx.lineTo(X(points[i].t), Y(points[i].avg)); }
        if (points.length === 1) { ctx.fillStyle = lineColor; ctx.arc(X(points[0].t), Y(points[0].avg), 3, 0, Math.PI * 2); ctx.fill() }
        else ctx.stroke()
    }

    DataSubNav { active: "无线测温" }

    Tabs {
        id: groupTab
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        model: page.groups
        currentIndex: 0
        onCurrentIndexChanged: page.group = page.groups[currentIndex]
    }

    Repeater {
        model: page.shown
        Card {
            required property var modelData
            Layout.fillWidth: true
            Layout.leftMargin: 20; Layout.rightMargin: 20
            Layout.preferredHeight: 122
            border.color: modelData.level >= 2 ? Theme.danger : Theme.line
            border.width: modelData.level >= 2 ? 2 : 1

            MouseArea {
                anchors.fill: parent
                onClicked: if (modelData.online !== false) hist.open(modelData.id, modelData.name)
            }
            Btn {
                anchors.right: parent.right; anchors.rightMargin: 10
                anchors.top: parent.top; anchors.topMargin: 8
                text: "编辑名称"; variant: "ghost"; fs: 12
                width: 94; height: 52
                onClicked: rename.open(modelData.id, modelData.name)
            }

            RowLayout {
                anchors.fill: parent; anchors.margins: 16
                spacing: 12
                ColumnLayout {
                    spacing: 4
                    Text {
                        text: modelData.phase + " 相"
                        color: Theme.ink; font.pixelSize: 20; font.bold: true
                    }
                    RowLayout {
                        spacing: 6
                        Rectangle {
                            width: 9; height: 9; radius: 4.5
                            color: page.levelColor(modelData.level)
                        }
                        Text {
                            text: page.levelText(modelData.level)
                            color: page.levelColor(modelData.level)
                            font.pixelSize: 13
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                RowLayout {
                    spacing: 4
                    Text {
                        text: !AppCore.model.stateKnown || modelData.online === false ? "--" : modelData.t.toFixed(1)
                        color: page.valueColor(modelData.level)
                        font.pixelSize: 42; font.bold: true
                    }
                    Text {
                        text: "℃"; color: Theme.ink3; font.pixelSize: 15
                        Layout.alignment: Qt.AlignBottom; Layout.bottomMargin: 9
                    }
                }
            }
        }
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 76
        color: Theme.amberBg
        border.color: Theme.amberBorder
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 14; spacing: 3
            Text {
                text: "告警阈值 " + AppCore.subsys.settings["wtAlarm"] + " ℃"
                color: Theme.warn; font.pixelSize: 16; font.bold: true
            }
            Text {
                text: page.pts.length + " 个测点共用该阈值 · 超过 300 秒无数据判定为失联"
                color: Theme.ink3; font.pixelSize: 12
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        spacing: 10
        Btn {
            Layout.fillWidth: true; Layout.preferredWidth: 1
            Layout.preferredHeight: 52
            text: "地址配对"; variant: "outline"; fs: 13
            onClicked: pair.open()
        }
        Btn {
            Layout.fillWidth: true; Layout.preferredWidth: 1
            Layout.preferredHeight: 52
            text: "导出全部历史"; variant: "outline"; fs: 13
            // ★ 2026-12-09 / 审计 G-011：一次批量任务导出全部测点。
            //   原来在这里 for 循环逐点调用 exportTempHistory：每点一个后台任务，
            //   各自独立 SQLite 连接扫库、同一秒写同名 CSV 互相覆盖。
            onClicked: AppCore.subsys.exportAllTempHistory()
        }
    }

    // 改名弹窗（点表无部位名寄存器，仅存屏侧本地）；每张测点卡均有真实入口。
    DialogCard {
        id: rename; title: "编辑部位名称"
        okText: "保存"
        property int pid: 0
        contentItem: ColumnLayout { spacing: 8
            Input { id: renameInput; Layout.fillWidth: true; selectByMouse: true }
            Label { text: "名称只存在屏侧，不下发主板；换表或重烧固件不受影响。"
                Layout.fillWidth: true; font.pixelSize: 12; color: Theme.ink3
                lineHeight: 1.5; wrapMode: Text.WordWrap }
        }
        function open(id, name){ pid=id; renameInput.text=name; visible=true; }
        onAccepted: {
            var name = renameInput.text.trim()
            if (name.length === 0) {
                renameInput.text = ""
                renameInput.forceActiveFocus()
                return
            }
            AppCore.model.setTempName(pid, name)
        }
    }

    // 无线测温 12 点地址配对（0x001E~0x0035，高字在前低字在后，写入立即生效）
    DialogCard {
        id: pair; title: "无线测温地址配对"; buttons: "close"
        w: 520; height: 560
        contentItem: ColumnLayout { spacing: 8
            Label { text: "写入后立即生效"; font.pixelSize: 12; color: Theme.ink3 }
            Flickable {
                Layout.fillWidth: true; Layout.fillHeight: true
                contentHeight: pairCol.implicitHeight; clip: true
                ColumnLayout { id: pairCol; width: parent.width; spacing: 6
                    Repeater {
                        model: AppCore.model.tempPoints
                        RowLayout {
                            id: pairRow
                            Layout.fillWidth: true; spacing: 8
                            // ★ 第二轮审计 K44 / R2-U-10（2026-12-12）：
                            //   原来写入按钮直接 `pairWirelessPoint(index, hi.text || "0", lo.text || "0")`
                            //   —— **空框被当成 0 成对下发**，误留空/误点某行就把温度点映射改到 0；
                            //   而且没有确认、没有行级在途态。
                            //   现在：两侧都必须非空且是合法十六进制才允许点；点之前要二次确认。
                            //   空值绝不兜底成 0（这是本条最核心的一条）。
                            property bool pairOk: hi.text.trim().length > 0
                                               && lo.text.trim().length > 0
                                               && hi.acceptableInput
                                               && lo.acceptableInput
                            property bool pairBusy: false     // 行级在途：防连点重复下发
                            Label { text: modelData.tag + " " + modelData.name; font.pixelSize: 13
                                Layout.preferredWidth: 150; color: Theme.ink }
                            Input { id: hi; placeholderText: "高字"; Layout.preferredWidth: 90
                                validator: RegularExpressionValidator { regularExpression: /^[0-9A-Fa-f]{1,4}$/ }
                                onTextChanged: pairRow.pairBusy = false }
                            Input { id: lo; placeholderText: "低字"; Layout.preferredWidth: 90
                                validator: RegularExpressionValidator { regularExpression: /^[0-9A-Fa-f]{1,4}$/ }
                                onTextChanged: pairRow.pairBusy = false }
                            Item { Layout.fillWidth: true }
                            Btn { text: "写入"; variant: "outline"; fs: 13
                                Layout.preferredHeight: 52; Layout.preferredWidth: 72
                                // ★ K05：地址配对是一帧 0x06 写，断链时原来照样能点。
                                // ★ K44：还要两侧输入都合法、且本行不在途。
                                enabled: AppCore.model.controlReady && pairRow.pairOk
                                         && !pairRow.pairBusy
                                onClicked: {
                                    // ★ K44：对象确认 —— 把"改成什么地址"说清楚再写。
                                    //   地址映射改错后现场只看到"某个测点温度不对"，
                                    //   排查会被引到传感器上，代价很大。
                                    pairConfirm.pointIdx = index
                                    pairConfirm.tag = modelData.tag
                                    pairConfirm.name = modelData.name
                                    pairConfirm.addrText =
                                        "0x" + hi.text.trim().toUpperCase() + lo.text.trim().toUpperCase()
                                    pairConfirm.open()
                                } }
                        }
                    }
                }
            }
        }
    }

    // 单点历史弹窗（按天 30 天 / 按月 3 月）
    // ★ 第二轮审计 K44（2026-12-12）：地址配对的二次确认。
    //   为什么要有：地址映射改错后，现场只看到"某个测点温度不对"，
    //   排查会被引到传感器/线路上，而真实原因是一帧写错了地址 —— 代价很大。
    //   确认框把"哪个测点改成哪个地址"完整说出来，用户必须看到再点确定。
    DialogCard {
        id: pairConfirm
        title: "确认修改测点地址"
        mode: "danger"
        okText: "确认写入"
        property int pointIdx: 0
        property string tag: ""
        property string name: ""
        property string addrText: ""
        contentItem: ColumnLayout { spacing: 8
            Label {
                text: "测点 " + pairConfirm.tag + " " + pairConfirm.name
                      + " → " + pairConfirm.addrText
                Layout.fillWidth: true; font.pixelSize: 15; font.bold: true
                color: Theme.ink; wrapMode: Text.WordWrap
            }
            Label {
                text: "地址会立即写入主板并生效。改错后该测点读数会对应到错误的传感器上，"
                      + "请核对高低字与现场铭牌一致。"
                Layout.fillWidth: true; font.pixelSize: 12; color: Theme.ink3
                wrapMode: Text.WordWrap; lineHeight: 1.5
            }
        }
        onAccepted: {
            // 再次解析为整数（QML 侧已保证非空+合法，后端还会兜底一次）
            AppCore.model.pairWirelessPoint(pairConfirm.pointIdx,
                parseInt(pairConfirm.addrText.substring(2, 4), 16),
                parseInt(pairConfirm.addrText.substring(4, 6), 16))
        }
    }

    DialogCard {
        id: hist; title: "温度历史"; buttons: "close"
        property int hid: 0
        property var dayData: []
        property var monData: []
        readonly property string daySummary: historySummary(dayData, false)
        readonly property string monSummary: historySummary(monData, true)
        w: 520; height: 560
        contentItem: ColumnLayout { spacing: 8
            Label { id: histTitle; font.bold: true; font.pixelSize: 15; color: Theme.ink }
            Tabs { id: histTab; width: parent.width
                model: ["按天(近30天)", "按月(近3月)"]
                onCurrentIndexChanged: { dayCanvas.requestPaint(); monCanvas.requestPaint() } }
            Label {
                Layout.fillWidth: true
                text: histTab.currentIndex === 0 ? hist.daySummary : hist.monSummary
                color: Theme.ink3; font.pixelSize: 12; wrapMode: Text.WordWrap
            }
            StackLayout { width: parent.width; Layout.fillHeight: true; currentIndex: histTab.currentIndex
                Rectangle { color: Theme.surface2; radius: 6; Layout.fillHeight: true
                    EmptyState {
                        anchors.centerIn: parent
                        visible: hist.dayData.length === 0
                        width: parent.width - 40
                        icon: "thermo"; iconSize: 48
                        title: "暂无日聚合数据"
                        body: "历史库只采真机测温点：链路通了、跑满一分钟后才会开始落日聚合。"
                    }
                    Canvas {
                        id: dayCanvas
                        anchors.fill: parent; anchors.margins: 6
                        onWidthChanged: requestPaint()
                        onHeightChanged: requestPaint()
                        onPaint: {
                            page.paintHistory(getContext("2d"), hist.dayData,
                                              Theme.primaryTint, Theme.primary, width, height, false)
                        }
                    } }
                Rectangle { color: Theme.surface2; radius: 6; Layout.fillHeight: true
                    EmptyState {
                        anchors.centerIn: parent
                        visible: hist.monData.length === 0
                        width: parent.width - 40
                        icon: "thermo"; iconSize: 48
                        title: "暂无月聚合数据"
                        body: "按月数据由日聚合汇总生成，至少需要一个月的历史记录。"
                    }
                    Canvas {
                        id: monCanvas
                        anchors.fill: parent; anchors.margins: 6
                        onWidthChanged: requestPaint()
                        onHeightChanged: requestPaint()
                        onPaint: {
                            page.paintHistory(getContext("2d"), hist.monData,
                                              Theme.okTint12, Theme.ok, width, height, true)
                        }
                    } }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: "聚合: 1s 采样 → 分钟 → 日/月"; font.pixelSize: 12; color: Theme.muted }
                Item { Layout.fillWidth: true }
                Btn { text: "导出历史表格"; variant: "ghost"; fs: 13
                    Layout.preferredHeight: 52; Layout.preferredWidth: 130
                    onClicked: AppCore.subsys.exportTempHistory(hist.hid) }
            }
        }
        function open(id, name){
            hid = id;
            histTitle.text = name + " · 温度历史";
            dayData = AppCore.history.daily(id, 30);
            monData = AppCore.history.monthly(id, 3);
            dayCanvas.requestPaint(); monCanvas.requestPaint();
            visible = true;
        }
    }

    readonly property var shotDialogList: [rename, pair, hist, pairConfirm]
}