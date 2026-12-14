import QtQuick 2.15

// ============================================================
// TrendStrip —— 5 秒滚动趋势条（审计 G-093，2026-12-09）
// ------------------------------------------------------------
// 局放 / 弧光 / 烟感三页原来各自维护一份 "buf + Timer + 40 点滚动窗口 +
// 同构 Canvas + 采样中占位"，逐行相似度 ~80%：改采样节奏、配色、加坐标轴都要三处同步。
// 这里收敛成一处；三页只传参数，视觉与采样节奏保持原样。
//
// 入参（各页历史实现的差异都做成属性，默认值取三页里最常见的口径）：
//   value/online      当前采样值、是否在线（离线不采样）
//   sampleValid       当前读数是否有限；false 时跳过采样但保留已有曲线
//   threshold         告警阈值（虚线位置）
//   interval/maxPoints 采样节奏与窗口（默认 5 s × 40 点）
//   color             采样线颜色
//   baselineOffset    纵轴基线偏移（局放 = threshold-40，其余 0）
//   maxFactor/minMax/valueFactor/maxFromBuffer  纵轴上限策略
//   clampY            采样点是否夹到画布内（局放原实现夹，弧光/烟感不夹）
//   samplingText/offlineText  占位文案
// ============================================================
Item {
    id: strip

    property real   value: 0
    property real   threshold: 30
    property bool   online: true
    property int    interval: 5000
    property int    maxPoints: 40
    property color  color: Theme.primary
    property real   baselineOffset: 0
    property real   maxFactor: 1.25
    property real   minMax: 10
    property real   valueFactor: 0
    property bool   maxFromBuffer: true
    property bool   clampY: false
    property string samplingText: "采样中 · 每 5 秒记录一点"
    property string offlineText: "未接入传感器"
    // R2-U-19：buf 中只放 {value, at(ms)}，横轴按实际采样时刻而不是数组下标。
    property var buf: []
    property bool   sampleValid: true
    readonly property int count: buf.length
    // ★ G-169（2026-12-10）：纵轴上限与小数位提到属性上 —— 原实现只在 onPaint 里算，
    //   图上的标注（上限/基线/阈值）与曲线必须用同一个值，不能各算一遍。
    property int decimals: 0
    readonly property real maxV: {
        var v = Math.max(strip.threshold * strip.maxFactor, strip.minMax,
                         strip.value * strip.valueFactor)
        if (strip.maxFromBuffer)
            for (var k = 0; k < strip.buf.length; ++k) v = Math.max(v, Number(strip.buf[k].value))
        return v > strip.baselineOffset ? v : strip.baselineOffset + 1   // 防 0 除
    }

    readonly property int validCount: {  // 仅统计有限值且带合法采样时刻的点
        var n = 0
        for (var i = 0; i < buf.length; ++i)
            if (buf[i] && isFinite(Number(buf[i].value)) && isFinite(Number(buf[i].at))) ++n
        return n
    }
    readonly property real spanSeconds: {
        if (buf.length < 2) return 0
        var first = Number(buf[0].at), last = Number(buf[buf.length - 1].at)
        return isFinite(first) && isFinite(last) && last > first ? (last - first) / 1000 : 0
    }
    readonly property string xTimeLabel: {
        if (validCount < 2) return "已记录 0 秒（数据不足）"
        return "已记录 " + Math.round(spanSeconds) + " 秒"
    }
    readonly property string stateText: {
        if (!online) return buf.length > 0
                ? "已停止更新，曲线为历史缓存（已记录 " + Math.round(spanSeconds) + " 秒）"
                : offlineText
        if (!sampleValid) return "当前读数无效，未采样"
        return validCount < 2 ? samplingText : ""
    }

    function clear() { buf = []; chart.requestPaint() }
    function requestPaint() { chart.requestPaint() }
    onThresholdChanged: chart.requestPaint()
    onBaselineOffsetChanged: chart.requestPaint()
    onValueChanged: chart.requestPaint()
    onOnlineChanged: chart.requestPaint()
    onSampleValidChanged: chart.requestPaint()

    Timer {
        interval: strip.interval; repeat: true
        // ★ 原三页都是 running: page.visible：切走即停采样（不白攒点）
        running: strip.visible
        onTriggered: {
            if (!strip.online || !strip.sampleValid) return
            var a = strip.buf.slice()
            a.push({ value: Number(strip.value), at: Date.now() })
            if (a.length > strip.maxPoints) a.shift()
            strip.buf = a
            chart.requestPaint()
        }
    }

    Canvas {
        id: chart
        anchors.fill: parent; anchors.margins: 14
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            var ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            var base = strip.baselineOffset
            var maxV = strip.maxV          // 与图上标注同一口径（G-169）

            ctx.strokeStyle = Theme.line2; ctx.lineWidth = 1
            for (var g = 0; g <= 4; ++g) {
                var yy = height * g / 4
                ctx.beginPath(); ctx.moveTo(0, yy); ctx.lineTo(width, yy); ctx.stroke()
            }

            var ty = height - (strip.threshold - base) / (maxV - base) * height
            ctx.strokeStyle = Theme.warn; ctx.setLineDash([7, 5])
            ctx.beginPath(); ctx.moveTo(0, ty); ctx.lineTo(width, ty); ctx.stroke()
            ctx.setLineDash([])

            if (strip.validCount >= 2) {
                // 右对齐固定时间窗，未满时只占实际已记录区间；不把两个点拉伸成 200 秒。
                var windowMs = Math.max(1, strip.interval * strip.maxPoints)
                var lastAt = Number(strip.buf[strip.buf.length - 1].at)
                ctx.strokeStyle = strip.color; ctx.lineWidth = 2.5
                ctx.beginPath()
                for (var i = 0; i < strip.buf.length; ++i) {
                    if (!strip.buf[i] || !isFinite(Number(strip.buf[i].value))
                            || !isFinite(Number(strip.buf[i].at))) continue
                    var elapsed = Math.max(0, lastAt - Number(strip.buf[i].at))
                    var x = width - elapsed / windowMs * width
                    var y = height - (Number(strip.buf[i].value) - base) / (maxV - base) * height
                    if (strip.clampY) y = Math.max(0, Math.min(height, y))
                    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                }
                ctx.stroke()
            } else if (strip.validCount === 1) {
                for (var j = 0; j < strip.buf.length; ++j) {
                    if (!strip.buf[j] || !isFinite(Number(strip.buf[j].value))) continue
                    ctx.fillStyle = strip.color; ctx.beginPath()
                    ctx.arc(width - 2, height - (Number(strip.buf[j].value) - base) / (maxV - base) * height,
                            3, 0, Math.PI * 2); ctx.fill()
                }
            }
        }
    }

    Text {
        anchors.centerIn: parent
        visible: strip.stateText.length > 0
        text: strip.stateText
        color: strip.online ? Theme.ink3 : Theme.warn
        font.pixelSize: 13
        horizontalAlignment: Text.AlignHCenter
        width: parent.width - 32
        wrapMode: Text.WordWrap
    }

    // ---------- 坐标与时间窗标注（G-169，2026-12-10） ----------
    // 原来三页趋势图既无 y 轴刻度、也无 x 轴时间窗，"离阈值还有多远"只能目测。
    // 这里补四角最小集：上界、基线、实际已记录时长，并把阈值数值标在虚线右端。
    //   未满窗口时显示真实跨度，不再把两个点标成“近 200s”。
    Text {
        visible: strip.validCount >= 1
        anchors.left: parent.left; anchors.top: parent.top
        anchors.leftMargin: 16; anchors.topMargin: 2
        text: strip.maxV.toFixed(strip.decimals)
        color: Theme.ink3; font.pixelSize: 11
    }
    Text {
        visible: strip.validCount >= 1 && strip.baselineOffset > 0
        anchors.left: parent.left; anchors.bottom: parent.bottom
        anchors.leftMargin: 16; anchors.bottomMargin: 2
        text: strip.baselineOffset.toFixed(strip.decimals)
        color: Theme.ink3; font.pixelSize: 11
    }
    Text {
        visible: strip.validCount >= 1
        anchors.right: parent.right; anchors.top: parent.top
        anchors.rightMargin: 16; anchors.topMargin: 2
        text: strip.xTimeLabel
        color: Theme.ink3; font.pixelSize: 12
    }
    Text {
        // 阈值数值贴在虚线右端（y 与 Canvas 里虚线的同一比例）
        readonly property real ty: parent.height - 20
            - (strip.threshold - strip.baselineOffset)
              / Math.max(1, strip.maxV - strip.baselineOffset) * (parent.height - 40)
        visible: strip.validCount >= 1
                 && strip.threshold > strip.baselineOffset && strip.threshold < strip.maxV
        anchors.right: parent.right; anchors.rightMargin: 16
        y: Math.max(2, Math.min(parent.height - 16, ty))
        text: strip.threshold.toFixed(strip.decimals)
        color: Theme.warn; font.pixelSize: 12
    }
}