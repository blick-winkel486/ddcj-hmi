import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

// 统一空态：圆底图标 + 标题 + 说明。
// 无记录 / 无人脸 / 无录像 / 无文件 / 抽帧失败共用这一套 —— 原来每页各画一套，
// 圆底大小、字色、行距都对不上。
//
// 用法一（列表页里居中）：放进页面的 ColumnLayout，上下各加一个
//   Item { Layout.fillHeight: true } 撑开。
// 用法二（弹窗里居中）：EmptyState { anchors.centerIn: parent; width: parent.width - 40 }
//
// ★ 根类型必须是 ColumnLayout：早先写成 Column 时，子项的 Layout.alignment
//   是无效属性（Column 不认 Layout），图标会贴左，看起来像没做样式。
ColumnLayout {
    id: empty
    property string icon: "folder"
    property string title: ""
    property string body: ""
    property int iconSize: 76
    property int titlePx: 15
    // 默认墨灰；失败/阻断类空态传 Theme.danger，让标题自己也带语义
    property color tone: Theme.ink2
    property color iconColor: Theme.muted

    spacing: 12
    Layout.fillWidth: true

    Rectangle {
        Layout.alignment: Qt.AlignHCenter
        width: empty.iconSize; height: empty.iconSize
        radius: empty.iconSize / 2
        color: Theme.surface2
        Icon {
            name: empty.icon
            width: empty.iconSize * 0.42
            height: empty.iconSize * 0.42
            weight: 1.6
            color: empty.iconColor
            anchors.centerIn: parent
        }
    }
    Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        text: empty.title
        font.pixelSize: empty.titlePx
        font.bold: true
        color: empty.tone
        wrapMode: Text.Wrap
    }
    Label {
        visible: empty.body !== ""
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        text: empty.body
        font.pixelSize: 12
        color: Theme.ink3
        lineHeight: 1.4
        wrapMode: Text.Wrap
    }
}
