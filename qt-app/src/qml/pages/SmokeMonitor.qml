import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"
import "qrc:/src/qml/components/QmlUtils.js" as Utils

// ============================================================
// 烟感监测（参考稿 slide 11）
//   0x0124 烟雾浓度 ppm（接口2 = 烟感时有效）；告警值 0x0013 默认 900。
//   趋势图的点是本页运行期间按 5s 采样的滚动缓存（屏侧后端没有烟感历史库）。
// ============================================================
PageBase {
    id: page
    title: "烟感监测"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("数据")

    property var env: AppCore.subsys.envSensors
    property var smoke: undefined
    property real threshold: AppCore.subsys.settings["smokeAlarm"] !== undefined
                             ? AppCore.subsys.settings["smokeAlarm"] : 900

    readonly property bool known: AppCore.model.stateKnown
    readonly property bool online: known && smoke && smoke.online !== false
    readonly property bool alarming: known && smoke && smoke.alarm === true
    readonly property real value: smoke ? Number(smoke.value) : 0

    // ★ G-187（2026-12-10）：查找逻辑改用共享工具（与数据页/环境页同一份实现）
    function reload() { smoke = Utils.sensor(env, "smoke") }
    Component.onCompleted: reload()
    Connections { target: AppCore.subsys; function onEnvChanged() { page.reload() } }

    // ★ 2026-12-09 / G-093：滚动缓冲/Timer/Canvas 已收敛到 components/TrendStrip.qml
    DataSubNav { active: "烟感监测" }

    // ---------- 当前值 ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 208
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 18; spacing: 6
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: "烟雾浓度"
                color: Theme.ink3; font.pixelSize: 14
            }
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: page.online ? page.value.toFixed(0) : "--"
                color: !page.known ? Theme.warn : (page.alarming ? Theme.danger : Theme.ink)
                font.pixelSize: 64
                font.bold: true
            }
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: "ppm  ·  0 ~ 5000"
                color: Theme.ink3; font.pixelSize: 13
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: 7
                Rectangle {
                    width: 10; height: 10; radius: 5
                    color: !page.known ? Theme.warn : (!page.online ? Theme.muted : (page.alarming ? Theme.danger : Theme.ok))
                }
                Text {
                    text: !page.known ? "未知" : (!page.online ? "未接入" : (page.alarming ? "告警" : "正常"))
                    color: !page.known ? Theme.warn : (!page.online ? Theme.ink3 : (page.alarming ? Theme.danger : Theme.ok))
                    font.pixelSize: 15; font.bold: true
                }
            }
        }
    }

    // ---------- 趋势 ----------
    Text {
        Layout.leftMargin: 20
        text: "趋势曲线"
        color: Theme.primary; font.pixelSize: 16; font.bold: true
    }
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 236
        // ★ 2026-12-09 / G-093：趋势卡统一用 TrendStrip
        TrendStrip {
            id: smokeStrip
            anchors.fill: parent
            value: page.value
            threshold: page.threshold
            online: page.online
            maxFactor: 1.25; minMax: 100; valueFactor: 0
            maxFromBuffer: true; clampY: false
            color: Theme.primary
        }
    }

    // ---------- 阈值 ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 72
        color: Theme.amberBg
        border.color: Theme.amberBorder
        RowLayout {
            anchors.fill: parent; anchors.margins: 16
            Text {
                text: "告警阈值 " + page.threshold + " ppm"
                color: Theme.warn; font.pixelSize: 16; font.bold: true
            }
            Item { Layout.fillWidth: true }
            Text { text: "参数设置页可改"; color: Theme.ink3; font.pixelSize: 12 }
        }
    }
}