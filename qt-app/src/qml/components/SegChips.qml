import QtQuick 2.15
import QtQuick.Layouts 1.15

// ============================================================
// 分段导航（横向等分 chip）
// ------------------------------------------------------------
// DataSubNav（数据专题）与 RecordsNav（记录页签）原来各自抄了一份
// "等分 chip + 选中高亮 + MouseArea" 的实现，改一处忘一处。
// 收在这里：调用方只给 items / index / onSelect，样式只此一份。
// ============================================================
RowLayout {
    id: nav
    property var items: []
    property int index: -1          // 选中下标；-1 = 无选中
    property int titlePx: 14        // 字号（数据专题 13，记录页签 14）
    signal select(int i)

    spacing: 8
    Layout.fillWidth: true
    Layout.leftMargin: 20
    Layout.rightMargin: 20
    Layout.topMargin: 2

    Repeater {
        model: nav.items
        Rectangle {
            id: chip
            required property var modelData
            required property int index
            readonly property bool sel: nav.index === chip.index

            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.minimumHeight: 52
            Layout.preferredHeight: 52      // 柜前仰角触控热区
            radius: Theme.rBtn
            color: chip.sel ? Theme.cyanBg : Theme.surface2
            border.width: 1
            border.color: chip.sel ? Theme.line : "transparent"

            Text {
                anchors.centerIn: parent
                text: chip.modelData
                font.pixelSize: nav.titlePx
                font.bold: chip.sel
                color: chip.sel ? Theme.primary : Theme.ink3
            }
            MouseArea {
                anchors.fill: parent
                onClicked: nav.select(chip.index)
            }
        }
    }
}