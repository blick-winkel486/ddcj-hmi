import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 底部一级导航（2026-11-27 扁平科技风，5 个 Tab）
//   选中 = 青底块 + 顶部 2px 青线 + 青字；未选 = 灰蓝。
//   整块可点。对外接口：property activeIndex / signal nav(int idx)
// ============================================================
ToolBar {
    id: nav
    property int activeIndex: 0
    signal nav(int idx)

    padding: 0
    background: MetalBand { seam: "above" }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Repeater {
            model: [
                { label: "总览", icon: "home" },
                { label: "数据", icon: "chart" },
                { label: "视频", icon: "video" },
                { label: "记录", icon: "doc" },
                { label: "系统", icon: "gear" }
            ]

            delegate: Item {
                id: tab
                required property var modelData
                required property int index

                Layout.fillWidth: true
                Layout.fillHeight: true

                readonly property bool active: nav.activeIndex === tab.index
                readonly property color fg: tab.active ? Theme.primary : Theme.ink3

                Rectangle {
                    anchors.fill: parent
                    color: tab.active ? Theme.cyanBg
                                      : (press.containsPress ? Theme.bandPress : "transparent")
                }

                Rectangle {
                    width: parent.width; height: 2
                    anchors.top: parent.top
                    color: tab.active ? Theme.primary : "transparent"
                }

                Column {
                    anchors.centerIn: parent
                    spacing: 6

                    Icon {
                        name: tab.modelData.icon
                        width: 22; height: 22
                        color: tab.fg
                        anchors.horizontalCenter: parent.horizontalCenter
                    }
                    Text {
                        text: tab.modelData.label
                        font.pixelSize: 12
                        font.letterSpacing: 0.6
                        font.bold: tab.active
                        color: tab.fg
                        anchors.horizontalCenter: parent.horizontalCenter
                    }
                }

                MouseArea {
                    id: press
                    anchors.fill: parent
                    onClicked: nav.nav(tab.index)
                }
            }
        }
    }
}