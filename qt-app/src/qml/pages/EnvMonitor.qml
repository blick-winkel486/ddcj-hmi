import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"
import "qrc:/src/qml/components/QmlUtils.js" as Utils

// ============================================================
// 温湿度（参考稿 slide 2）
//   0x0107~0x010A 两路温湿度（断路器室 / 电缆室），int16 ÷10。
//   加热 / 排风 / 除湿状态来自 0x0103 继电器回读。
// ============================================================
PageBase {
    id: page
    title: "温湿度"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("数据")
    // R2-U-21：本页无温湿度历史库，不再以“趋势曲线”导向无线测温历史。

    // 2026-12-10 / G-087：分级处理，仅示范最重页。页面常驻（切页只改 visible），
    //   不可见时不再跟随 envChanged/deviceStatusChanged 全量重算卡片；进页拉一次快照，
    //   可见期间照常跟随。
    readonly property bool pageActive: page.visible
    property var env: []
    property var relayMap: ({})
    readonly property bool known: AppCore.model.stateKnown
    function refreshData() {
        page.env = AppCore.subsys.envSensors
        page.relayMap = AppCore.model.deviceStatus
    }
    onPageActiveChanged: if (pageActive) refreshData()
    Component.onCompleted: refreshData()
    Connections {
        target: AppCore.subsys
        function onEnvChanged() { if (page.pageActive) page.refreshData() }
    }
    Connections {
        target: AppCore.model
        function onDeviceStatusChanged() { if (page.pageActive) page.refreshData() }
    }
    readonly property var rooms: [
        { label: "断路器室", tkey: "temp1", hkey: "hum1" },
        { label: "电缆室",   tkey: "temp2", hkey: "hum2" }
    ]
    // ★ G-187（2026-12-10）：sensor/val 与数据页、烟感页同构，已收进 QmlUtils.js
    function roomAlarm(t, h) {
        return page.known && ((t && t.alarm === true) || (h && h.alarm === true))
    }
    function roomText(t, h) {
        if (!page.known) return "未知"
        if (roomAlarm(t, h)) return "越限"
        if (!t || !h || t.online === false || h.online === false) return "未接"
        return "正常"
    }
    function roomTone(t, h) {
        if (!page.known) return "warn"
        if (roomAlarm(t, h)) return "bad"
        if (!t || !h || t.online === false || h.online === false) return "neutral"
        return "ok"
    }
    function relay(key) { return page.known && page.relayMap[key] === true }

    DataSubNav { active: "温湿度" }

    Repeater {
        model: page.rooms
        Card {
            readonly property var t: Utils.sensor(page.env, modelData.tkey)
            readonly property var h: Utils.sensor(page.env, modelData.hkey)
            Layout.fillWidth: true
            Layout.leftMargin: 20; Layout.rightMargin: 20
            Layout.preferredHeight: 186

            ColumnLayout {
                anchors.fill: parent; anchors.margins: 16; spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: modelData.label
                        color: Theme.primary
                        font.pixelSize: 19
                        font.bold: true
                    }
                    Item { Layout.fillWidth: true }
                    RowLayout {
                        spacing: 6
                        Rectangle {
                            width: 9; height: 9; radius: 4.5
                            color: page.roomTone(t, h) === "bad" ? Theme.danger
                                 : page.roomTone(t, h) === "ok" ? Theme.ok
                                 : page.roomTone(t, h) === "warn" ? Theme.warn : Theme.muted
                        }
                        Text {
                            text: "状态" + page.roomText(t, h)
                            color: page.roomTone(t, h) === "bad" ? Theme.danger
                                 : page.roomTone(t, h) === "ok" ? Theme.ok
                                 : page.roomTone(t, h) === "warn" ? Theme.warn : Theme.ink3
                            font.pixelSize: 13
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    ColumnLayout {
                        spacing: 2
                        Text { text: "温度"; color: Theme.ink3; font.pixelSize: 12 }
                        RowLayout {
                            spacing: 4
                            Text {
                                text: page.known ? Utils.val(t) : "--"
                                color: !page.known ? Theme.warn : ((t && t.alarm === true) ? Theme.danger : Theme.ink)
                                font.pixelSize: 44; font.bold: true
                            }
                            Text {
                                text: "℃"; color: Theme.ink3; font.pixelSize: 15
                                Layout.alignment: Qt.AlignBottom; Layout.bottomMargin: 10
                            }
                        }
                    }
                    Item { Layout.fillWidth: true }
                    ColumnLayout {
                        spacing: 2
                        Text { text: "湿度"; color: Theme.ink3; font.pixelSize: 12 }
                        RowLayout {
                            spacing: 4
                            Text {
                                text: page.known ? Utils.val(h) : "--"
                                color: !page.known ? Theme.warn : ((h && h.alarm === true) ? Theme.danger : Theme.ink)
                                font.pixelSize: 44; font.bold: true
                            }
                            Text {
                                text: "%RH"; color: Theme.ink3; font.pixelSize: 15
                                Layout.alignment: Qt.AlignBottom; Layout.bottomMargin: 10
                            }
                        }
                    }
                }
            }
        }
    }

    // ---------- 加热 / 排风 / 除湿 ----------
    Text {
        Layout.leftMargin: 20
        text: "加热 / 排风 / 除湿 状态"
        color: Theme.ink2; font.pixelSize: 14
    }
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 156
        GridLayout {
            anchors.fill: parent; anchors.margins: 12
            columns: 2
            columnSpacing: 10
            rowSpacing: 10
            Repeater {
                model: [
                    { key: "heat1",   name: "加热 1" },
                    { key: "heat2",   name: "加热 2" },
                    { key: "fan",     name: "排风" },
                    { key: "dehumid", name: "除湿" }
                ]
                Rectangle {
                    required property var modelData
                    readonly property bool on: page.relay(modelData.key)
                    readonly property bool known: page.known
                    Layout.fillWidth: true
                    Layout.preferredHeight: 58
                    radius: Theme.rBtn
                    color: !known ? Theme.surface2 : (on ? Theme.okTint : Theme.surface2)
                    border.width: 1
                    border.color: !known ? Theme.warn : (on ? Theme.okEdge : "transparent")
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 14; anchors.rightMargin: 14
                        Text { text: modelData.name; color: Theme.ink; font.pixelSize: 15; font.bold: true }
                        Item { Layout.fillWidth: true }
                        Text {
                            text: !known ? "未知" : (on ? "启动" : "未启动")
                            color: !known ? Theme.warn : (on ? Theme.ok : Theme.ink3)
                            font.pixelSize: 14; font.bold: on
                        }
                    }
                }
            }
        }
    }
}