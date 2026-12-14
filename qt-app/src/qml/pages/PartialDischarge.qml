import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 局放监测（参考稿 slide 4）
//   AA 超声波 / TEV 地电波 / UHF 特高频，单位各不相同（dBμV / dBmV / dBm）。
//   趋势曲线为页内 5s 滚动采样（后端没有局放历史库）。
// ============================================================
PageBase {
    id: page
    title: "局放监测"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("数据")

    property var pd: AppCore.subsys.pdChannels
    property int channel: 0

    readonly property bool known: AppCore.model.stateKnown
    readonly property var labels: ["超声波", "地电波", "特高频"]
    readonly property var current: page.pd.length > page.channel ? page.pd[page.channel] : null
    readonly property real threshold: {
        var k = ["aaAlarm", "tevAlarm", "uhfAlarm"][page.channel]
        var v = AppCore.subsys.settings[k]
        return v !== undefined ? Number(v) : 30
    }

    // ★ 2026-12-09 / G-093：滚动缓冲/Timer/Canvas 已收敛到 components/TrendStrip.qml
    onChannelChanged: pdStrip.clear()
    Connections {
        target: AppCore.subsys
        function onPdChanged() { if (pdStrip.count === 0) pdStrip.requestPaint() }
    }

    DataSubNav { active: "局放监测" }

    Tabs {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        model: page.labels
        currentIndex: 0
        onCurrentIndexChanged: page.channel = currentIndex
    }

    // ---------- 通道详情 ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 206
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: page.current ? page.current.name : page.labels[page.channel]
                    color: Theme.primary; font.pixelSize: 18; font.bold: true
                }
                Item { Layout.fillWidth: true }
                RowLayout {
                    spacing: 6
                    Rectangle {
                        width: 9; height: 9; radius: 4.5
                        color: !page.known ? Theme.warn : (!page.current ? Theme.muted
                             : (page.current.level >= 2 ? Theme.danger
                             : (page.current.level === 1 ? Theme.warn : Theme.ok)))
                    }
                    Text {
                        text: !page.known ? "未知" : (page.current && page.current.level >= 2 ? "告警"
                            : (page.current && page.current.level === 1 ? "注意" : "正常"))
                        color: !page.known ? Theme.warn : (page.current && page.current.level >= 2 ? Theme.danger
                            : (page.current && page.current.level === 1 ? Theme.warn : Theme.ok))
                        font.pixelSize: 14; font.bold: true
                    }
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line2 }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "放电次数"; color: Theme.ink3; font.pixelSize: 14 }
                Item { Layout.fillWidth: true }
                Text { text: page.known && page.current ? String(page.current.count) : "--"
                       color: Theme.ink; font.pixelSize: 24; font.bold: true }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "幅值 " + (page.current ? page.current.unit : "")
                       color: Theme.ink3; font.pixelSize: 14 }
                Item { Layout.fillWidth: true }
                Text {
                    text: page.known && page.current ? page.current.amp.toFixed(1) : "--"
                    color: !page.known ? Theme.warn : (page.current && page.current.level >= 2 ? Theme.danger : Theme.ink)
                    font.pixelSize: 34; font.bold: true
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "均值 " + (page.current ? page.current.unit : "")
                       color: Theme.ink3; font.pixelSize: 14 }
                Item { Layout.fillWidth: true }
                Text { text: page.known && page.current ? page.current.mean.toFixed(1) : "--"
                       color: page.known ? Theme.ink2 : Theme.warn; font.pixelSize: 20; font.bold: true }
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
        Layout.preferredHeight: 232
        // ★ 2026-12-09 / G-093：趋势卡统一用 TrendStrip（局放特有的基线偏移走 baselineOffset）
        TrendStrip {
            id: pdStrip
            anchors.fill: parent
            value: page.current ? Number(page.current.amp) : 0
            threshold: page.threshold
            online: page.known && page.current !== null
            baselineOffset: page.threshold - 40   // 原实现纵轴基线 = threshold-40
            maxFactor: 1.25; minMax: 10; valueFactor: 0
            maxFromBuffer: true; clampY: true
            color: Theme.primary
        }
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 64
        color: Theme.amberBg
        border.color: Theme.amberBorder
        RowLayout {
            anchors.fill: parent; anchors.margins: 14
            Text {
                text: "告警阈值 " + page.threshold + " " + (page.current ? page.current.unit : "")
                color: Theme.warn; font.pixelSize: 15; font.bold: true
            }
            Item { Layout.fillWidth: true }
            Text { text: "三通道各自独立"; color: Theme.ink3; font.pixelSize: 12 }
        }
    }
}