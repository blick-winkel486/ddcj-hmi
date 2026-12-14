import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 弧光监测（参考稿 slide 10）
//   0x0123 弧光电压 raw 0~1024，解析后 ÷100 = mW/cm²（0~10.24）；
//   0x0017 告警值，点表 raw 口径默认 500 = 5.00 mW/cm²；0x0101 .12 告警位。
//   趋势为页内 5s 滚动采样。
// ★ 第二轮审计 K11（2026-12-12）：本页统一按**物理量 mW/cm²**显示。
//   原来强度是 ÷100 后的物理值（1.20），却拿去和 raw 阈值（500）比 ——
//   趋势线永远贴地、页面写"0 ~ 1024"却在显示 toFixed(0) 的 1、
//   参数页还把 500 标成 500 mW/cm²。现在强度/阈值/量程/单位同一口径，
//   raw 只在读写点表那一层出现（见 info_parse.h 的 arclight 命名空间）。
// ============================================================
PageBase {
    id: page
    title: "弧光监测"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("数据")

    property var arc: AppCore.subsys.arcData
    // value 已是 mW/cm²（parseInfoBlock ÷100 之后），不要再缩放
    property real intensity: arc.length > 0 ? Number(arc[0].value) : 0
    // ★ K11：阈值也是 mW/cm²（AppCore 传 fireAlarmMw()）。
    //   旧代码缺省写 500 —— 那是 raw，会立刻造成同样的量纲错位。
    property real threshold: arc.length > 1 ? Number(arc[1].value) : 5.0
    property bool known: AppCore.model.stateKnown
    property bool alarming: known && arc.length > 0 ? (arc[0].alarm === true) : false
    property bool online: known && arc.length > 0 ? (arc[0].online !== false) : false
    // 物理量量程：raw 1024 ÷ 100 = 10.24 mW/cm²
    readonly property real mwMax: 10.24

    // ★ 2026-12-09 / G-093：滚动缓冲/Timer/Canvas 已收敛到 components/TrendStrip.qml
    DataSubNav { active: "弧光保护" }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 218
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 18; spacing: 6
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: "弧光强度"
                color: Theme.ink3; font.pixelSize: 14
            }
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                // ★ K11：物理量保留 2 位小数（raw 120 → 1.20 mW/cm²）。
                //   toFixed(0) 会把 1.20 显示成 1，读者以为是 raw。
                text: page.online ? page.intensity.toFixed(2) : "--"
                color: !page.known ? Theme.warn : (page.alarming ? Theme.danger : Theme.ink)
                font.pixelSize: 64; font.bold: true
            }
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                // ★ K11：单位与量程都必须是被测量的物理量，不能再写 raw 的 0~1024
                text: "0 ~ " + page.mwMax.toFixed(2) + " mW/cm²"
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

    Text {
        Layout.leftMargin: 20
        text: "趋势曲线"
        color: Theme.primary; font.pixelSize: 16; font.bold: true
    }
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 232
        // ★ 2026-12-09 / G-093：趋势卡统一用 TrendStrip（弧光上限策略走 maxFactor/valueFactor）
        TrendStrip {
            id: arcStrip
            anchors.fill: parent
            value: page.intensity
            threshold: page.threshold
            online: page.online
            // ★ K11：强度、阈值、Y 轴上限现在同一个物理量纲。
            //   maxFactor=2 表示"阈值 2 倍"，minMax 给 1 保证极低阈值也不会把
            //   曲线压成一条线；valueFactor 留出顶部余量。原来这三者混着 raw 用，
            //   阈值 500 与强度 1.20 差 400 倍，曲线等于贴地。
            maxFactor: 2; minMax: 1; valueFactor: 1.2
            maxFromBuffer: false; clampY: false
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
                // ★ K11：阈值按物理量显示 2 位小数 + 单位，与强度同一口径
                text: "告警阈值 " + page.threshold.toFixed(2) + " mW/cm²"
                color: Theme.warn; font.pixelSize: 15; font.bold: true
            }
            Item { Layout.fillWidth: true }
            Text { text: "参数设置页可改"; color: Theme.ink3; font.pixelSize: 12 }
        }
    }
}