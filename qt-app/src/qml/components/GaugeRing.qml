import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

// ============================================================
// 仪表环（方向 A 浅色专业增强）
// ------------------------------------------------------------
// 270° 半圆仪表（缺口朝下）：轨迹一圈灰轨，弧色跟随语义 ——
//   正常 gaugeAccent(深藏青) / 注意 warn / 告警 danger / 离线 muted。
// 纯 Canvas 2D 画，软件渲染无压力；值变化才 requestPaint。
// 对外接口：
//   value / min / max  量程；online=false 时中心显示 "--"
//   unit / label       中心单位与上方小标签
//   alarm / warn       语义染色（alarm 优先于 warn）
//   size / valuePx     环外径与中心数字字号
//   threshold          可选阈值刻度（0 = 不画）
// ============================================================
Item {
    id: ring
    property real value: 0
    property real min: 0
    property real max: 100
    property real threshold: 0
    property string unit: ""
    property string label: ""
    property bool online: true
    property bool alarm: false
    property bool warn: false
    property int size: 120
    property int valuePx: 26
    property string valueText: ""

    implicitWidth: size
    implicitHeight: size

    // ★ 放进 RowLayout/ColumnLayout 时，只有 implicitWidth 会被 fillWidth 的兄弟项压扁，
    //   Canvas 按实际宽高算半径 → 弧被裁成半个（装置状态页温湿度卡实测）。
    //   环是圆是方的由 size 决定，不接受布局拉伸，这里把三条尺寸都钉死。
    Layout.preferredWidth: size
    Layout.preferredHeight: size
    Layout.minimumWidth: size
    Layout.minimumHeight: size
    Layout.maximumWidth: size
    Layout.maximumHeight: size
    Layout.alignment: Qt.AlignVCenter

    readonly property real frac: Math.max(0, Math.min(1,
        (value - min) / Math.max(1e-6, max - min)))

    readonly property color arcColor: !online ? Theme.muted
        : alarm ? Theme.danger
        : warn  ? Theme.warn
        : Theme.gaugeAccent

    // 135°(左下) 顺时针 270° 到 405°(右下)，缺口在正下方
    readonly property real a0: Math.PI * 0.75
    readonly property real a1: Math.PI * 2.25

    Canvas {
        id: cv
        anchors.fill: parent
        onPaint: {
            var ctx = getContext("2d");
            ctx.clearRect(0, 0, width, height);
            var cx = width / 2, cy = height / 2;
            var lw = Math.max(6, Math.round(width * 0.075));
            var r = Math.min(width, height) / 2 - lw - 2;

            ctx.lineCap = "round";
            ctx.lineWidth = lw;

            // 轨迹
            ctx.strokeStyle = Theme.gaugeTrack;
            ctx.beginPath();
            ctx.arc(cx, cy, r, ring.a0, ring.a1, false);
            ctx.stroke();

            // 数值弧
            if (ring.online && ring.frac > 0.001) {
                ctx.strokeStyle = "" + ring.arcColor;
                ctx.beginPath();
                ctx.arc(cx, cy, r, ring.a0, ring.a0 + (ring.a1 - ring.a0) * ring.frac, false);
                ctx.stroke();
            }

            // 阈值刻度（外沿一小段）
            if (ring.threshold > ring.min && ring.threshold < ring.max) {
                var tf = (ring.threshold - ring.min) / (ring.max - ring.min);
                var ta = ring.a0 + (ring.a1 - ring.a0) * tf;
                ctx.strokeStyle = "" + Theme.ink3;
                ctx.lineWidth = 2;
                ctx.beginPath();
                ctx.moveTo(cx + Math.cos(ta) * (r - lw), cy + Math.sin(ta) * (r - lw));
                ctx.lineTo(cx + Math.cos(ta) * (r + lw - 2), cy + Math.sin(ta) * (r + lw - 2));
                ctx.stroke();
            }
        }
    }

    Column {
        anchors.centerIn: parent
        spacing: 2
        Label {
            visible: ring.label !== ""
            text: ring.label
            color: Theme.ink3
            font.pixelSize: 12
            font.letterSpacing: 1.2
            anchors.horizontalCenter: parent.horizontalCenter
        }
        Row {
            spacing: 3
            anchors.horizontalCenter: parent.horizontalCenter
            Label {
                text: ring.valueText !== "" ? ring.valueText
                    : (ring.online ? ring.value.toFixed(1) : "--")
                color: ring.online ? (ring.alarm ? Theme.danger : Theme.ink) : Theme.muted
                font.pixelSize: ring.valuePx
                font.bold: true
            }
            // 单字符单位（℃）跟数字同行；多字符（%RH）放数字下方独立一行 ——
            // 环内可用空径随弧度收窄，%RH 跟在数字右侧会顶出弧外（实测 108 环溢 6px）。
            Label {
                visible: ring.unit !== "" && ring.unit.length <= 1
                text: ring.unit
                color: Theme.ink3
                font.pixelSize: 12
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 3
            }
        }
        Label {
            visible: ring.unit !== "" && ring.unit.length > 1
            text: ring.unit
            color: Theme.ink3
            // ★ G-170（2026-12-10）：10px 是全站最小字号，一米外读不出来。
            //   多字符单位（%RH / dBμV）在独立一行上有整环宽度可用，升到 12 不会溢出
            //   （原 10px 是为"跟在数字右侧"的旧布局缩的，那个布局已改到下一行）。
            font.pixelSize: 12
            font.letterSpacing: 0.6
            anchors.horizontalCenter: parent.horizontalCenter
        }
    }

    onValueChanged: cv.requestPaint()
    onMinChanged: cv.requestPaint()
    onMaxChanged: cv.requestPaint()
    onOnlineChanged: cv.requestPaint()
    onAlarmChanged: cv.requestPaint()
    onWarnChanged: cv.requestPaint()
    onThresholdChanged: cv.requestPaint()
}
