import QtQuick 2.15
import QtQuick.Layouts 1.15

// 关键指标格（设计系统 A）：
//   ── 小标签（11px，字距 1.4）
//   ── 大数字（默认 32px，页面可覆盖 valuePx）
//   ── 归属补充（11px）
// 与旧版的区别：从"居中一坨"改成**左对齐柱**。
// 仪表盘的数字是沿网格左对齐排的，居中会让同一排的 4 个数字基线各自为政。
// sub 逐行跟上；reserveSub 给不带 sub 的格预留空行，保持同排等高。
Item {
    id: k
    property string label: ""
    property string value: ""
    property string unit: ""
    property string sub: ""
    property bool reserveSub: false
    property color valueColor: Theme.ink
    property int valuePx: 32

    implicitHeight: (sub !== "" || reserveSub) ? 78 : 62
    Layout.fillWidth: true
    Layout.preferredWidth: 0
    Layout.minimumWidth: 0

    Column {
        anchors.left: parent.left
        anchors.top: parent.top
        spacing: 3
        Text {
            text: k.label
            color: Theme.ink3
            font.pixelSize: 12
            font.letterSpacing: 1.4
        }
        Row {
            spacing: 3
            Text {
                text: k.value
                color: k.valueColor
                font.pixelSize: k.valuePx
                font.bold: true
                font.letterSpacing: 0
            }
            Text {
                visible: k.unit !== ""
                text: k.unit
                color: Theme.ink3
                font.pixelSize: 12
                anchors.bottom: parent.bottom
                // 按数字字号的比例沉底：32px 数字沉 4.5，22px 沉 3 —— 定长 bottomMargin
                // 会让"条/项"这类单位在换字号后忽高忽低。
                anchors.bottomMargin: Math.round(k.valuePx * 0.14)
            }
        }
        Text {
            visible: k.sub !== ""
            text: k.sub
            color: Theme.ink3
            font.pixelSize: 12
            elide: Text.ElideRight
            width: parent.width
        }
    }
}
