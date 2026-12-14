import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 页签条（2026-11-27 扁平科技风）
// ------------------------------------------------------------
// 深底分段控件：选中 = 青底 + 青字 + 1px 青边；未选 = 更暗的块 + 灰蓝字。
// 与参考稿的 事件记录/操作记录/文件管理 一致。
// ★ 页签顺序是硬约定的地方（文件管理按索引筛类型），调用方拿 currentIndex 自己判。
// ============================================================
TabBar {
    id: tabs
    property var model: []

    implicitHeight: 44
    background: Rectangle { color: "transparent" }

    Repeater {
        model: tabs.model
        TabButton {
            readonly property bool sel: tabs.currentIndex === index
            text: modelData
            background: Rectangle {
                radius: Theme.rBtn
                color: sel ? Theme.cyanBg : Theme.surface2
                border.width: 1
                border.color: sel ? Theme.line : "transparent"
            }
            contentItem: Text {
                text: parent.text
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                font.pixelSize: 14
                font.bold: sel
                color: sel ? Theme.primary : Theme.ink3
            }
        }
    }
}