import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 系统首页（参考稿 slide 7：参数设置 / 系统信息 / 装置复归 / 验电自检 /
// 柜内照明 / 人脸库）。运行自检与安全操作也必须在屏上可达，各补一张卡。
// ============================================================
PageBase {
    id: page
    title: "系统"
    contentSpacing: 12
    bottomPad: 12

    // ★ 第二轮审计 K05（2026-12-12）：复归/自检等系统操作同样只认 controlReady。
    readonly property bool ctlReady: AppCore.model.controlReady
                                     && AppCore.model.deviceStatus.comm === true
    readonly property bool known: AppCore.model.stateKnown
    readonly property bool lightOn: known && AppCore.model.deviceStatus.light === true

    GridLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        columns: 2
        columnSpacing: 12
        rowSpacing: 12

        // -------- 参数设置 --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            onClicked: AppCore.requestOpenSection("参数设置")
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "sliders"; width: 30; height: 30; color: Theme.primary }
                Text { text: "参数设置"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text { text: "阈值 / 时间 / 地址"; color: Theme.ink3; font.pixelSize: 12 }
            }
        }

        // -------- 系统信息 --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            onClicked: AppCore.requestOpenSection("系统信息")
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "clock"; width: 30; height: 30; color: Theme.primary }
                Text { text: "系统信息"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text { text: "版本 / 外设在线"; color: Theme.ink3; font.pixelSize: 12 }
            }
        }

        // -------- 装置复归（琥珀：非破坏但会打断运行） --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            color: Theme.amberBg
            border.color: Theme.amberBorder
            enabled: page.ctlReady
            onClicked: AppCore.model.deviceReset()
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "refresh"; width: 30; height: 30; color: Theme.warn }
                Text { text: "装置复归"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text {
                    text: page.ctlReady ? "线圈 7 · 立即执行" : "通信中断，暂不可用"
                    color: page.ctlReady ? Theme.ink3 : Theme.muted
                    font.pixelSize: 12
                }
            }
        }

        // -------- 验电自检（红：高压回路动作） --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            color: Theme.redBg
            border.color: Theme.redBorder
            enabled: page.ctlReady
            onClicked: AppCore.requestFaceAuth("带电检测自检", "selfcheck")
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "bolt"; width: 30; height: 30; color: Theme.danger }
                Text { text: "验电自检"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text {
                    text: page.ctlReady ? "启动带电检测回路" : "通信中断，暂不可用"
                    color: page.ctlReady ? Theme.ink3 : Theme.muted
                    font.pixelSize: 12
                }
            }
        }

        // -------- 柜内照明 --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            enabled: page.ctlReady
            onClicked: AppCore.model.setManualOutput(4, !page.lightOn)
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "lamp"; width: 30; height: 30; color: Theme.primary }
                Text { text: "柜内照明"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text {
                    text: !page.known ? "状态未知" : (!page.ctlReady ? "通信中断，暂不可用"
                        : (page.lightOn ? "已点亮 · 点击熄灭" : "已熄灭 · 点击点亮"))
                    color: !page.known ? Theme.warn : (page.lightOn ? Theme.ok : Theme.ink3)
                    font.pixelSize: 12
                }
            }
        }

        // -------- 人脸库 --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            onClicked: AppCore.requestOpenSection("人脸库")
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "face"; width: 30; height: 30; color: Theme.primary }
                Text { text: "人脸库"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text { text: "录入 / 删除授权人员"; color: Theme.ink3; font.pixelSize: 12 }
            }
        }

        // -------- 安全操作 --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            onClicked: AppCore.requestOpenSection("安全操作")
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "check"; width: 30; height: 30; color: Theme.warn }
                Text { text: "安全操作"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text { text: "挂牌 / 禁止合闸"; color: Theme.ink3; font.pixelSize: 12 }
            }
        }

        // -------- 运行自检（现场没有 SSH，必须在屏上可达） --------
        TappableCard {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: 136
            onClicked: AppCore.requestOpenSection("运行自检")
            Column {
                anchors.left: parent.left; anchors.top: parent.top
                anchors.margins: 16; spacing: 10
                Icon { name: "search"; width: 30; height: 30; color: Theme.primary }
                Text { text: "运行自检"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Text { text: "通道 / 外设 / 数据源"; color: Theme.ink3; font.pixelSize: 12 }
            }
        }
    }
}