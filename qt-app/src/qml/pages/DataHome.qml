import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"
import "qrc:/src/qml/components/QmlUtils.js" as Utils

// ============================================================
// 数据首页（参考稿 slide 9：实时数据）
// ------------------------------------------------------------
// 五张专题卡，点卡片进对应页面；数值全部来自现状绑定，不造数。
// 局放/弧光/烟感/机械按"装了什么"显隐（0x0019 传感器接口2 三选一）。
// ============================================================
PageBase {
    id: page
    title: "实时数据"
    contentSpacing: 12
    bottomPad: 12

    property var env: AppCore.subsys.envSensors
    property var pts: AppCore.model.tempPoints
    property var pd:  AppCore.subsys.pdChannels
    property var arc: AppCore.subsys.arcData
    readonly property bool known: AppCore.model.stateKnown

    // ★ G-187（2026-12-10）：sensor/fmt/okOf 三份同构实现已收进 components/QmlUtils.js
    //   （数据页 / 环境页 / 烟感页共用），这里只保留页面自己的派生属性。

    readonly property var t1: Utils.sensor(env, "temp1")
    readonly property var h1: Utils.sensor(env, "hum1")
    readonly property var t2: Utils.sensor(env, "temp2")
    readonly property var h2: Utils.sensor(env, "hum2")
    readonly property var smoke: Utils.sensor(env, "smoke")

    readonly property bool envAllOk: page.known && Utils.okOf(t1) && Utils.okOf(h1) && Utils.okOf(t2) && Utils.okOf(h2)
    // ★ G-128（2026-12-10）：sim=true 的局放通道是出厂/演示数据，不是实测。
    //   顶栏告警聚合早已排除它们（main.qml alarmList），但本卡状态行原来照样说
    //   "三通道正常" —— 运维会读成"这台柜子真测过了"。整卡按是否含 sim 通道分三种说法。
    readonly property bool pdSim: AppCore.subsys.pdState === 0 && page.pd.some(function (c) { return c.sim === true })
    readonly property bool pdAlarm: AppCore.subsys.pdPresent && page.pd.some(function (c) { return c.level >= 2 })

    readonly property bool envAlarm: page.known && ((t1 && t1.alarm) || (h1 && h1.alarm)
                                     || (t2 && t2.alarm) || (h2 && h2.alarm))
    readonly property var mech: AppCore.subsys.mechRecords
    readonly property var latestMech: page.mech.length > 0 ? page.mech[0] : null

    // ★ G-175（2026-12-10）：原实现是函数，同一刷新周期被求值 3 次以上（每个绑定各算
    //   一遍 O(12) 循环），在线点数变动的瞬间三处可能读到不同帧 —— 会出现"色点绿的、
    //   文字说失联"这种自相矛盾。改成只读属性：一次求值，三个绑定共享同一份结果，
    //   测温点数组变化时统一重算。
    readonly property var tempStatsValue: Utils.tempStats(pts, page.known)

    Text {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        // 与页面大标题同一条轴（PageHeader 居中）：全站标题居中、提示语左对齐会成两条轴
        horizontalAlignment: Text.AlignHCenter
        text: "点击卡片进入对应专题"
        font.pixelSize: 12
        color: Theme.ink3
    }

    // ---------- 温湿度 ----------
    TappableCard {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 122
        onClicked: AppCore.requestOpenSection("温湿度")
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Text { text: "温湿度"; color: Theme.primary; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Icon { name: "chevron"; width: 16; height: 16; color: Theme.ink3; Layout.alignment: Qt.AlignVCenter }
            }
            Text {
                Layout.fillWidth: true
                text: !page.known ? "断路器室 --℃ / --%    电缆室 --℃ / --%"
                      : ("断路器室 " + Utils.val(page.t1) + "℃ / " + Utils.val(page.h1) + "%    "
                         + "电缆室 " + Utils.val(page.t2) + "℃ / " + Utils.val(page.h2) + "%")
                color: page.known ? Theme.ink : Theme.warn
                font.pixelSize: 17
            }
            RowLayout {
                spacing: 7
                Rectangle { width: 9; height: 9; radius: 4.5
                    color: !page.known ? Theme.warn : (page.envAlarm ? Theme.danger : (page.envAllOk ? Theme.ok : Theme.ink3)) }
                Text {
                    text: !page.known ? "状态未知" : (page.envAlarm ? "存在越限" : (page.envAllOk ? "全部正常" : "部分未接"))
                    color: !page.known ? Theme.warn : (page.envAlarm ? Theme.danger : (page.envAllOk ? Theme.ok : Theme.ink3))
                    font.pixelSize: 13
                }
            }
        }
    }

    // ---------- 无线测温 ----------
    TappableCard {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 122
        onClicked: AppCore.requestOpenSection("无线测温")
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Text { text: "无线测温（" + page.pts.length + " 点）"; color: Theme.primary; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Icon { name: "chevron"; width: 16; height: 16; color: Theme.ink3; Layout.alignment: Qt.AlignVCenter }
            }
            Text {
                text: page.known && page.tempStatsValue.max !== null
                      ? ("最高 " + page.tempStatsValue.max.toFixed(1) + "℃    最低 " + page.tempStatsValue.min.toFixed(1) + "℃")
                      : "最高 --℃    最低 --℃"
                color: page.known ? Theme.ink : Theme.warn
                font.pixelSize: 17
            }
            RowLayout {
                spacing: 7
                Rectangle { width: 9; height: 9; radius: 4.5
                    color: !page.known ? Theme.warn : (page.tempStatsValue.off > 0 ? Theme.warn : Theme.ok) }
                Text {
                    text: !page.known ? "状态未知" : (page.tempStatsValue.off > 0
                          ? (page.tempStatsValue.online + " 点在线，其余失联")
                          : (page.tempStatsValue.online + " 点在线"))
                    color: !page.known ? Theme.warn : (page.tempStatsValue.off > 0 ? Theme.warn : Theme.ok)
                    font.pixelSize: 13
                }
            }
        }
    }

    // ---------- 局放（有新鲜数据才出现；离线卡明示，在线零读数仍显示） ----------
    TappableCard {
        visible: AppCore.subsys.pdState > 0
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 122
        onClicked: AppCore.requestOpenSection("局放监测")
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Text { text: "局放监测（三通道）"; color: Theme.primary; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Icon { name: "chevron"; width: 16; height: 16; color: Theme.ink3; Layout.alignment: Qt.AlignVCenter }
            }
            Text {
                readonly property var a: page.pd.length > 0 ? page.pd[0] : null
                readonly property var b: page.pd.length > 1 ? page.pd[1] : null
                text: !page.known || !AppCore.subsys.pdPresent ? "局放离线 · 读数未知"
                      : ("超声波 " + (a ? a.amp.toFixed(0) + " " + a.unit : "--")
                         + "    地电波 " + (b ? b.amp.toFixed(0) + " " + b.unit : "--"))
                color: !page.known || !AppCore.subsys.pdPresent ? Theme.warn : Theme.ink
                font.pixelSize: 17
            }
            RowLayout {
                spacing: 7
                Rectangle { width: 9; height: 9; radius: 4.5
                    color: !page.known ? Theme.warn : (page.pdAlarm ? Theme.danger : (page.pdSim ? Theme.warn : Theme.ok)) }
                Text {
                    text: !page.known ? "状态未知" : (!AppCore.subsys.pdPresent ? "传感器离线"
                          : (page.pdAlarm ? "存在告警通道" : "在线 · 无放电"))
                    color: !page.known ? Theme.warn : (page.pdAlarm ? Theme.danger : (page.pdSim ? Theme.warn : Theme.ok))
                    font.pixelSize: 13
                }
            }
        }
    }

    // ---------- 弧光 / 烟感 ----------
    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        spacing: 12

        TappableCard {
            visible: AppCore.model.sensor2Type === 1
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.preferredHeight: 132
            onClicked: AppCore.requestOpenSection("弧光保护")
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 16; spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    Text { text: "弧光监测"; color: Theme.primary; font.pixelSize: 16; font.bold: true }
                    Item { Layout.fillWidth: true }
                    Icon { name: "chevron"; width: 15; height: 15; color: Theme.ink3 }
                }
                Text {
                    readonly property var a: page.arc.length > 0 ? page.arc[0] : null
                    text: page.known && a && a.online !== false ? Number(a.value).toFixed(0) : "--"
                    color: Theme.ink
                    font.pixelSize: 34
                    font.bold: true
                }
                RowLayout {
                    spacing: 7
                    Rectangle { width: 9; height: 9; radius: 4.5
                        color: !page.known ? Theme.warn : ((page.arc.length > 0 && page.arc[0].alarm === true) ? Theme.danger : Theme.ok) }
                    Text {
                        text: !page.known ? "未知" : ((page.arc.length > 0 && page.arc[0].online === false) ? "未接入"
                            : ((page.arc.length > 0 && page.arc[0].alarm === true) ? "告警" : "正常"))
                        color: !page.known ? Theme.warn : ((page.arc.length > 0 && page.arc[0].online === false) ? Theme.ink3
                            : ((page.arc.length > 0 && page.arc[0].alarm === true) ? Theme.danger : Theme.ok))
                        font.pixelSize: 13
                    }
                }
            }
        }

        TappableCard {
            visible: AppCore.model.sensor2Type === 2
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.preferredHeight: 132
            onClicked: AppCore.requestOpenSection("烟感监测")
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 16; spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    Text { text: "烟感监测"; color: Theme.primary; font.pixelSize: 16; font.bold: true }
                    Item { Layout.fillWidth: true }
                    Icon { name: "chevron"; width: 15; height: 15; color: Theme.ink3 }
                }
                Text {
                    text: page.known ? Utils.val(page.smoke, 0) : "--"
                    color: page.known ? Theme.ink : Theme.warn
                    font.pixelSize: 34
                    font.bold: true
                }
                RowLayout {
                    spacing: 7
                    Rectangle { width: 9; height: 9; radius: 4.5
                        color: !page.known ? Theme.warn : ((page.smoke && page.smoke.alarm === true) ? Theme.danger : Theme.ok) }
                    Text {
                        text: "ppm · " + (!page.known ? "未知" : ((page.smoke && page.smoke.online === false) ? "未接入"
                            : ((page.smoke && page.smoke.alarm === true) ? "告警" : "正常")))
                        color: !page.known ? Theme.warn : ((page.smoke && page.smoke.online === false) ? Theme.ink3
                            : ((page.smoke && page.smoke.alarm === true) ? Theme.danger : Theme.ok))
                        font.pixelSize: 13
                    }
                }
            }
        }
    }

    // ---------- 机械特性（0x0019 接口 2 配为 3 时显示） ----------
    TappableCard {
        visible: AppCore.model.sensor2Type === 3
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 122
        onClicked: AppCore.requestOpenSection("机械特性")
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Text { text: "机械特性"; color: Theme.primary; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Icon { name: "chevron"; width: 16; height: 16; color: Theme.ink3; Layout.alignment: Qt.AlignVCenter }
            }
            Text {
                Layout.fillWidth: true
                text: page.latestMech
                      ? ("最近 " + page.latestMech.op + " · " + page.latestMech.current.toFixed(1)
                         + " A · " + page.latestMech.duration + " ms · " + page.latestMech.speed.toFixed(1) + " m/s")
                      : "暂无分合闸记录"
                color: page.latestMech ? Theme.ink : Theme.ink3
                font.pixelSize: 16
            }
            RowLayout {
                spacing: 7
                Rectangle { width: 9; height: 9; radius: 4.5
                    color: page.latestMech ? Theme.ok : Theme.muted }
                Text {
                    text: page.latestMech
                          ? ("累计 " + page.mech.length + " 次 · " + page.latestMech.time)
                          : "接入传感器并发生分合闸后显示"
                    color: page.latestMech ? Theme.ok : Theme.ink3
                    font.pixelSize: 13
                }
            }
        }
    }

    Text {
        visible: AppCore.model.sensor2Type === 0
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        horizontalAlignment: Text.AlignHCenter
        text: "传感器接口 2 未配置（弧光 / 烟感 / 机械特性 三选一）"
        color: Theme.ink3
        font.pixelSize: 12
    }
}