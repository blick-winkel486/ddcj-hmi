import QtQuick 2.15
import QtQuick.Controls 2.15

// 外设在线状态小圆点: 在线=绿 / 离线=灰 / 未知=黄
Item {
    id: root
    property string label: "外设"
    property bool online: true
    property bool known: true
    width: 104; height: 32

    Row {
        spacing: 6
        anchors.verticalCenter: parent.verticalCenter
        Rectangle {
            width: 13; height: 13; radius: 6.5
            anchors.verticalCenter: parent.verticalCenter
            color: !root.known ? Theme.warn : (root.online ? Theme.ok : Theme.muted)
            // 离线/未知加一圈描边：避免把“没这项”误读成状态。
            border.color: !root.known ? Theme.warn : (root.online ? Theme.ok : Theme.line); border.width: 1
        }
        Label {
            text: !root.known ? root.label + "(未知)" : (root.online ? root.label : root.label + "(离线)")
            font.pixelSize: 13
            color: !root.known ? Theme.warn : (root.online ? Theme.ink2 : Theme.ink3)
        }
    }
}
