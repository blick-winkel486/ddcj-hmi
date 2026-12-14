import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

// ============================================================
// 最近操作轨迹卡（EventLog 页子组件，2026-11-28 自 EventLog.qml 拆出）
// ------------------------------------------------------------
// ★ 和「操作审计」是一对，分工不同，不是重复：
//   审计 = 终态（谁、何时、对哪个目标、成没成），落 SQLite，跨重启保留；
//   轨迹 = 过程（认证→动作→下发→回执→回读各段耗时，卡在哪一段），
//          只在内存留最近 50 次，但每段都实时写进 run.log。
//   现场问"我 10 点 03 分按的那个挂牌到底怎么了"，看这里能直接分辨
//   是卡在回执（主板没应答）还是回读（主板应答了但状态没变）。
// ★ active 由页面传入（原实现 Timer running: page.visible，拆分后 id 不跨文件）。
// ============================================================
Rectangle {
    id: traceCard
    // 页面可见时才轮询（原 running: page.visible）
    property bool active: false
    property var traces: []
    property int opened: -1          // 展开哪一条；-1 = 全部收起
    function resultText(t) {
        if (t.open === true) return "进行中"
        if (t.interrupted === true) return "未收尾"
        return t.ok === true ? "完成" : "失败"
    }
    function resultTone(t) {
        if (t.open === true) return "primary"
        if (t.interrupted === true) return "warn"
        return t.ok === true ? "ok" : "danger"
    }
    function refresh() { traces = AppCore.opTraces(6) }
    function authText(a) {
        if (!a) return ""
        if (a === "face") return "人脸"
        if (a === "password") return "密码"
        if (a === "password_override") return "密码授权（已确认安全帽告警）"
        return "其他授权"
    }
    Component.onCompleted: refresh()
    // 轨迹是内存态，Q_INVOKABLE 不会自己发通知；而一条轨迹要等空闲
    // 8 s 才收尾，所以比审计卡刷得勤一些，让"进行中"真的在动。
    Timer { interval: 2500; running: traceCard.active; repeat: true
            onTriggered: traceCard.refresh() }

    Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
    radius: Theme.rCard; color: Theme.surface; border.color: Theme.line; border.width: 1
    Layout.preferredHeight: traceCol.implicitHeight + 28

    ColumnLayout {
        id: traceCol
        anchors.fill: parent; anchors.margins: 14; spacing: 6

        RowLayout {
            Layout.fillWidth: true
            Label { text: "最近操作轨迹"
                font.pixelSize: 15; font.bold: true; color: Theme.ink }
            Item { Layout.fillWidth: true }
            Label { text: traceCard.traces.length + " 条"
                font.pixelSize: 13; color: Theme.ink3 }
        }

        Label {
            Layout.fillWidth: true; wrapMode: Text.WordWrap
            visible: traceCard.traces.length === 0
            text: "本次开机后还没有操作记录。"
            font.pixelSize: 12; color: Theme.muted
        }

        Repeater {
            model: traceCard.traces

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                // ---- 摘要行：点击展开该次的阶段明细 ----
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 58
                    radius: 6; border.width: 1
                    color: traceCard.resultTone(modelData) === "primary" ? Theme.primarySoft
                         : (traceCard.resultTone(modelData) === "warn" ? Theme.warnSoft
                         : (modelData.ok === true ? Theme.surface2 : Theme.dangerSoft))
                    border.color: traceCard.resultTone(modelData) === "primary" ? Theme.primary
                                : (traceCard.resultTone(modelData) === "warn" ? Theme.warn
                                : (modelData.ok === true ? Theme.line : Theme.danger))

                    MouseArea { anchors.fill: parent
                        onClicked: traceCard.opened =
                            (traceCard.opened === index ? -1 : index) }

                    RowLayout {
                        anchors.fill: parent; anchors.margins: 10; spacing: 10

                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 3

                            RowLayout {
                                spacing: 6
                                Label { text: modelData.action
                                    font.pixelSize: 14; font.bold: true; color: Theme.ink }
                                Rectangle {
                                    width: 54; height: 20; radius: 10
                                    color: traceCard.resultTone(modelData) === "primary" ? Theme.primarySoft
                                         : (traceCard.resultTone(modelData) === "warn" ? Theme.warnSoft
                                         : (modelData.ok === true ? Theme.okSoft : Theme.dangerSoft))
                                    Label {
                                        anchors.centerIn: parent
                                        text: traceCard.resultText(modelData)
                                        font.pixelSize: 12; font.bold: true
                                        color: traceCard.resultTone(modelData) === "primary" ? Theme.primary
                                             : (traceCard.resultTone(modelData) === "warn" ? Theme.warn
                                             : (modelData.ok === true ? Theme.ok : Theme.danger))
                                    }
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: modelData.id + " · " + modelData.start
                                      + (modelData.auth
                                         ? " · " + traceCard.authText(modelData.auth) : "")
                                      + " · " + modelData.stages.length + " 段 · "
                                      + modelData.durMs + " ms"
                                font.pixelSize: 12; color: Theme.ink3
                            }
                        }

                        Label {
                            text: traceCard.opened === index ? "收起" : "展开"
                            font.pixelSize: 12; color: Theme.primary
                        }
                    }
                }

                // ---- 阶段明细 ----
                Rectangle {
                    Layout.fillWidth: true
                    visible: traceCard.opened === index
                    Layout.preferredHeight: detCol.implicitHeight + 16
                    radius: 6; color: Theme.surface2
                    border.color: Theme.line2; border.width: 1

                    ColumnLayout {
                        id: detCol
                        anchors.fill: parent; anchors.margins: 8; spacing: 2

                        Repeater {
                            model: modelData.stages

                            RowLayout {
                                Layout.fillWidth: true; spacing: 8
                                Label { text: modelData.t
                                    font.pixelSize: 12; color: Theme.muted
                                    font.family: "monospace" }
                                Label { text: modelData.phase
                                    font.pixelSize: 12; font.bold: true
                                    color: modelData.ok ? Theme.ink3 : Theme.danger }
                                Label {
                                    Layout.fillWidth: true; wrapMode: Text.Wrap
                                    text: modelData.detail
                                    font.pixelSize: 12
                                    color: modelData.ok ? Theme.ink3 : Theme.danger
                                }
                            }
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true; wrapMode: Text.WordWrap
            visible: traceCard.traces.length > 0
            text: "点任意一行展开该次操作的阶段明细（每段带时刻与耗时）。"
            font.pixelSize: 12; color: Theme.muted
        }
    }
}
