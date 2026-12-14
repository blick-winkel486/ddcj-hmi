import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 温度历史 / 趋势曲线（参考稿 slide 20 / 22）
//   数据来自屏侧 SQLite 历史库（AppCore.history），不造数。
//   一次显示同一组 3 相（上触臂 / 下触臂 / 母排 / 进出线）。
// ============================================================
PageBase {
    id: page
    title: "测温历史"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    // R2-U-21：来源与组别由测温页写入；常驻 Loader 不会销毁页面状态。
    readonly property string sourceSection: "无线测温"
    onBackClicked: AppCore.requestOpenSection(page.sourceSection)

    readonly property var groups: ["上触臂", "下触臂", "母排", "进出线"]
    property var series: []          // [{name, id, color, data:[{avg,max,min}]}]
    property int groupIndex: 0
    property string sourceGroup: ""
    function syncSourceGroup() {
        // 页面常驻，主窗口会预建 Loader；沿父链读取来源页保存的组别。
        var host = page.parent
        while (host) {
            if (host.children && host.children.length) {
                for (var i = 0; i < host.children.length; ++i) {
                    var candidate = host.children[i]
                    if (candidate && candidate.pageUrl === "pages/TempMonitor.qml" && candidate.item) {
                        page.sourceGroup = candidate.item.trendSourceGroup || ""
                        page.groupIndex = Math.max(0, page.groups.indexOf(page.sourceGroup))
                        return
                    }
                }
            }
            host = host.parent
        }
    }
    // 只保留一处首屏加载；入口页签与曲线组别同步，常驻页再次进入时更新当前索引。
    Component.onCompleted: { page.syncSourceGroup(); groupTab.currentIndex = page.groupIndex; page.refreshThreshold(); Qt.callLater(page.load) }
    Connections {
        target: page
        function onVisibleChanged() { if (page.visible) page.syncSourceGroup() }
        function onGroupIndexChanged() { if (groupTab.currentIndex !== page.groupIndex) groupTab.currentIndex = page.groupIndex }
        function onRangeIndexChanged() { page.pointSummary = ""; chart.requestPaint() }
    }
    property int rangeIndex: 0
    property string thresholdText: "--"
    property var chartDomain: ({ minT: Infinity, maxT: -Infinity, valid: 0, span: 0 })
    property string pointSummary: ""
    onSeriesChanged: {
        var info = historyDomain()
        chartDomain = info
        pointSummary = info.valid === 0 ? "无有效聚合点" :
                (info.valid === 1 ? "数据不足，暂不能形成趋势（1 个聚合点）" :
                 "共 " + info.valid + " 个有效序列点（日期精度，无具体时刻）")
        if (info.valid > 0 && info.span === 0)
            pointSummary += "；所有点同日/同月，无法判断变化速率"
        else if (info.valid > 1)
            pointSummary += "；缺失日期不插值"
    }

    function dateOrdinal(label, monthly) {
        var text = String(label)
        var parts = text.split("-")
        var year, month, day
        if (monthly) {
            if (parts.length !== 2) return NaN
            year = Number(parts[0]); month = Number(parts[1]); day = 1
        } else {
            if (parts.length !== 2) return NaN
            var now = new Date()
            year = now.getFullYear(); month = Number(parts[0]); day = Number(parts[1])
        }
        if (!isFinite(year) || !isFinite(month) || !isFinite(day)) return NaN
        return Date.UTC(year, month - 1, day) / 86400000
    }
    function historyDomain() {
        var minT = Infinity, maxT = -Infinity, valid = 0, total = 0
        for (var s = 0; s < page.series.length; ++s) {
            var arr = page.series[s].data
            for (var i = 0; i < arr.length; ++i) {
                var t = dateOrdinal(arr[i].label, page.rangeIndex === 1)
                if (!isFinite(t)) continue
                minT = Math.min(minT, t); maxT = Math.max(maxT, t); ++valid; ++total
            }
        }
        return { minT: minT, maxT: maxT, valid: valid, total: total,
                 span: maxT >= minT ? maxT - minT : 0 }
    }
    function dateLabelAt(t) {
        var dt = new Date(t * 86400000)
        if (page.rangeIndex === 1)
            return dt.getUTCFullYear() + "-" + String(dt.getUTCMonth() + 1).padStart(2, "0")
        return String(dt.getUTCMonth() + 1).padStart(2, "0") + "-"
                + String(dt.getUTCDate()).padStart(2, "0")
    }
    function refreshThreshold() {
        var raw = AppCore.subsys.settings["wtAlarm"]
        var v = Number(raw)
        thresholdText = isFinite(v) ? v.toFixed(1) : "--"
        chart.requestPaint()
    }
    Connections {
        target: AppCore.subsys
        function onSettingsChanged() { page.refreshThreshold() }
    }

    function load() {
        var out = []
        var base = page.groupIndex * 3
        var colors = [Theme.primary, Theme.ok, Theme.warn]
        for (var i = 0; i < 3; ++i) {
            var pid = base + i + 1
            var name = ""
            var pts = AppCore.model.tempPoints
            for (var k = 0; k < pts.length; ++k)
                if (pts[k].id === pid) name = pts[k].tag
            var d = page.rangeIndex === 0
                    ? AppCore.history.daily(pid, 30)
                    : AppCore.history.monthly(pid, 3)
            out.push({ name: "温度 " + name, id: pid, color: colors[i], data: d })
        }
        page.series = out
        chart.requestPaint()
    }

    DataSubNav { active: "无线测温" }

    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        spacing: 10
        Tabs {
            id: groupTab
            Layout.fillWidth: true
            model: page.groups

            onCurrentIndexChanged: { page.groupIndex = currentIndex; page.load() }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        spacing: 10
        Tabs {
            id: rangeTab
            Layout.fillWidth: true
            model: ["近 30 天", "近 3 月"]

            onCurrentIndexChanged: { page.rangeIndex = currentIndex; page.load() }
        }
    }

    Text {
        Layout.fillWidth: true
        Layout.leftMargin: 20
        text: "无线测温历史曲线（℃）"
        color: Theme.primary; font.pixelSize: 16; font.bold: true
    }
    Text {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        text: page.pointSummary + " · 横轴按可用日期映射"
        visible: page.pointSummary.length > 0
        color: page.chartDomain.valid < 2 ? Theme.warn : Theme.ink3
        font.pixelSize: 12; wrapMode: Text.WordWrap
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 320
        Canvas {
            id: chart
            anchors.fill: parent; anchors.margins: 14
            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()
            onPaint: {
                var ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)
                // 网格
                ctx.strokeStyle = Theme.line2; ctx.lineWidth = 1
                for (var g = 0; g <= 4; ++g) {
                    var yy = height * g / 4
                    ctx.beginPath(); ctx.moveTo(0, yy); ctx.lineTo(width, yy); ctx.stroke()
                }
                var domain = page.chartDomain
                var mx = -1e9, mn = 1e9
                for (var s = 0; s < page.series.length; ++s) {
                    var d = page.series[s].data
                    for (var i = 0; i < d.length; ++i) {
                        mx = Math.max(mx, Number(d[i].avg)); mn = Math.min(mn, Number(d[i].avg))
                    }
                }
                var threshold = Number(page.thresholdText)
                if (isFinite(threshold)) { mx = Math.max(mx, threshold); mn = Math.min(mn, threshold) }
                if (!isFinite(mx) || !isFinite(mn)) return
                var pad = (mx - mn) * 0.2 + 1
                mx += pad; mn -= pad
                ctx.fillStyle = Theme.ink3; ctx.font = "12px sans-serif"
                ctx.fillText(mx.toFixed(1) + "℃", 2, 14)
                ctx.fillText(mn.toFixed(1) + "℃", 2, height - 4)
                if (domain.valid > 0) {
                    ctx.fillText(page.dateLabelAt(domain.minT), 2, height - 18)
                    var endLabel = page.dateLabelAt(domain.maxT)
                    ctx.fillText(endLabel, width - ctx.measureText(endLabel).width - 2, height - 18)
                }
                if (isFinite(threshold)) {
                    var thresholdY = height - (threshold - mn) / (mx - mn) * height
                    if (thresholdY >= 0 && thresholdY <= height) {
                        ctx.strokeStyle = Theme.warn; ctx.setLineDash([7, 5])
                        ctx.beginPath(); ctx.moveTo(0, thresholdY); ctx.lineTo(width, thresholdY); ctx.stroke()
                        ctx.setLineDash([])
                        ctx.fillStyle = Theme.warn
                        ctx.fillText("阈值 " + page.thresholdText + "℃", 2,
                                     Math.max(14, thresholdY - 4))
                    }
                }
                var plotWidth = Math.max(1, width - 70) // 右侧留给日期标注，避免末点压字
                for (s = 0; s < page.series.length; ++s) {
                    var arr = page.series[s].data
                    ctx.strokeStyle = page.series[s].color; ctx.lineWidth = 2.2
                    ctx.beginPath()
                    var started = false
                    for (i = 0; i < arr.length; ++i) {
                        var t = page.dateOrdinal(arr[i].label, page.rangeIndex === 1)
                        var value = Number(arr[i].avg)
                        if (!isFinite(t) || !isFinite(value)) continue
                        var x = domain.span > 0 ? (t - domain.minT) / domain.span * plotWidth : plotWidth / 2
                        var y = height - (value - mn) / (mx - mn) * height
                        if (!started) { ctx.moveTo(x, y); started = true } else ctx.lineTo(x, y)
                    }
                    if (started) {
                        ctx.stroke()
                        if (domain.span === 0) {
                            ctx.fillStyle = page.series[s].color; ctx.beginPath(); ctx.arc(plotWidth / 2, y, 3, 0, Math.PI * 2); ctx.fill()
                        }
                    }
                }
            }
        }
        Column {
            anchors.centerIn: parent
            spacing: 8
            EmptyState {
                id: emptyState
                visible: page.chartDomain.valid === 0
                width: 320
                icon: "thermo"
                iconSize: 60
                title: page.chartDomain.valid === 0 ? "暂无历史数据" : "数据不足，暂不能形成趋势"
                body: page.chartDomain.valid === 0
                        ? "历史库只采真机测温点：链路通、跑满一分钟后才开始落日聚合。"
                        : "当前只有 1 个有效聚合点，已显示点值；至少两个不同日期/月份才能形成趋势。"
            }
        }
    }

    Row {
        Layout.leftMargin: 20
        Layout.fillWidth: true
        spacing: 18
        Repeater {
            model: page.series
            Row {
                spacing: 6
                Rectangle { width: 16; height: 3; radius: 1.5; color: modelData.color
                    anchors.verticalCenter: parent.verticalCenter }
                Text { text: modelData.name; color: Theme.ink2; font.pixelSize: 12 }
            }
        }
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 84
        RowLayout {
            anchors.fill: parent; anchors.margins: 16
            ColumnLayout {
                spacing: 3
                Text { text: "导出历史温度到文件管理"; color: Theme.ink; font.pixelSize: 15; font.bold: true }
                Text { text: "CSV · 当前组三相 · 生成后到「文件管理」再导 U 盘"; color: Theme.ink3; font.pixelSize: 12 }
            }
            Item { Layout.fillWidth: true }
            Btn {
                text: "导出"
                variant: "cyanOutline"
                fs: 14
                Layout.preferredWidth: 96
                Layout.preferredHeight: 44
                onClicked: {
                    // ★ 2026-12-09 / 审计 G-011：当前系列一次批量导出（后端一个任务串行跑），
                    //   不再在这里 for 循环逐点起任务 —— 并发任务会叠加库锁冲突并同秒撞名。
                    var ids = []
                    for (var i = 0; i < page.series.length; ++i)
                        ids.push(page.series[i].id)
                    AppCore.subsys.exportTempHistoryBatch(ids)
                }
            }
        }
    }
}