import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 开关量输入位（设计系统 A）
//   不再画成"蓝色小按钮"：位值是只读状态，用「点 + 数字 + 标签」表达。
//   1 = 蓝点 + 蓝字 + 淡蓝底；0 = 灰点 + 墨字 + 灰底。
// 对外接口：label / on / known；known=false 显示 --，不冒充确定 0
// ============================================================
Item {
    id: root
    property string label: "位"
    property bool on: false
    property bool known: true
    width: 60; height: 44

    Column {
        spacing: 3
        anchors.horizontalCenter: parent.horizontalCenter
        Rectangle {
            width: 40; height: 24; radius: 4
            anchors.horizontalCenter: parent.horizontalCenter
            color: !root.known ? Theme.surface2 : (root.on ? Theme.primarySoft : Theme.surface2)
            border.color: !root.known ? Theme.warn : (root.on ? Theme.primary : Theme.line)
            border.width: 1
            Row {
                anchors.centerIn: parent
                spacing: 5
                Rectangle { width: 6; height: 6; radius: 3
                    anchors.verticalCenter: parent.verticalCenter
                    color: !root.known ? Theme.warn : (root.on ? Theme.primary : Theme.muted) }
                Label {
                    text: !root.known ? "--" : (root.on ? "1" : "0")
                    color: !root.known ? Theme.warn : (root.on ? Theme.primary : Theme.ink2)
                    font.bold: true
                    font.pixelSize: 13
                }
            }
        }
        Label {
            text: root.label
            font.pixelSize: 12; color: Theme.ink3
            anchors.horizontalCenter: parent.horizontalCenter
        }
    }
}
