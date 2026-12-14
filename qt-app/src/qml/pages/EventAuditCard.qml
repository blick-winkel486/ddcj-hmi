import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 操作审计卡（EventLog 页子组件，2026-11-28 自 EventLog.qml 拆出）
// ------------------------------------------------------------
// ★ 与主板 0x0D00「操作记录」不是一回事：
//   这里是屏侧 SQLite 自己记的「谁在什么时候动了什么、成没成」。
//   断网、主板不记事、或要查"这条指令到底发出去没有"时，只有这份能作证，
//   所以必须给运维一个导出入口，不能只靠命令行拉库。
// ★ active 由页面传入（原实现 Timer running: page.visible，拆分后 id 不跨文件）。
// ============================================================
Rectangle {
    id: auditCard
    // 页面可见时才轮询（原 running: page.visible）
    property bool active: false
    property var ast: ({})
    property bool taskBusy: AppCore.auditTaskBusy
    property bool taskVisible: AppCore.auditTaskMessage !== ""
    function refresh() { ast = AppCore.auditStats() }
    Component.onCompleted: refresh()

    Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
    radius: Theme.rCard; color: Theme.surface; border.color: Theme.line; border.width: 1
    Layout.preferredHeight: auditCol.implicitHeight + 28

    ColumnLayout {
        id: auditCol
        anchors.fill: parent; anchors.margins: 14; spacing: 6

        RowLayout {
            Layout.fillWidth: true
            Label { text: "操作审计"; font.pixelSize: 15; font.bold: true; color: Theme.ink }
            Item { Layout.fillWidth: true }
            Label {
                text: auditCard.ast.ready
                      ? (auditCard.ast.rows + " 条 · " + (auditCard.ast.bytes / 1024).toFixed(1) + " KB")
                      : "库未打开"
                font.pixelSize: 13
                color: auditCard.ast.ready ? Theme.ink3 : Theme.danger
            }
            Label {
                visible: auditCard.taskBusy
                text: "后台处理中"
                font.pixelSize: 12; font.bold: true; color: Theme.primary
            }
        }
        Label {
            text: "保留 " + (auditCard.ast.days || 730) + " 天 · 上限 "
                  + (auditCard.ast.maxMB || 200) + " MB，超出自动清理"
            font.pixelSize: 12; color: Theme.ink3
            Layout.fillWidth: true
        }
        // 导出区间：运维来查"上周那台柜谁动过"时，全量导出要翻几千行。
        // 只给天数选项、不给日期选择器 —— 触摸屏上点日历控件比这难用得多。
        RowLayout {
            Layout.fillWidth: true; spacing: 10
            Select {
                id: auditRange
                enabled: !auditCard.taskBusy
                Layout.preferredWidth: 108; Layout.preferredHeight: 52
                font.pixelSize: 13
                model: ["全部", "近 7 天", "近 30 天", "近 90 天"]
            }
            Item { Layout.fillWidth: true }
            Btn {
                text: "导出审计记录"
                enabled: !auditCard.taskBusy
                Layout.preferredHeight: 52; Layout.preferredWidth: 140
                variant: "primary"; tone: Theme.primaryFill; fs: 14
                onClicked: {
                    var from = ""
                    var days = [0, 7, 30, 90][auditRange.currentIndex]
                    if (days > 0) {
                        var d = new Date(Date.now() - days * 86400000)
                        from = Qt.formatDate(d, "yyyy-MM-dd")
                    }
                    AppCore.auditExportAsync(from, "")
                }
            }
            // 清空审计库：只给"交付前清掉测试数据"用。
            // 日常保留是自动的（730 天 / 200 MB 双闸），不需要人清；
            // 所以放在次级样式 + 二次确认，免得不小心把追责凭据清没了。
            Btn {
                text: "清空审计库"
                enabled: !auditCard.taskBusy
                Layout.preferredHeight: 52; Layout.preferredWidth: 110
                variant: "dangerOutline"; fs: 13
                onClicked: auditWipe.open()
            }
        }
        // 终态常驻到下一次任务，失败不会被自动刷新/成功提示覆盖。
        Label {
            visible: auditCard.taskVisible
            Layout.fillWidth: true
            text: AppCore.auditTaskMessage
            font.pixelSize: 12
            color: AppCore.auditTaskOk ? Theme.ok : Theme.danger
            wrapMode: Text.WordWrap
        }
        // ★ G-177 / G-170（2026-12-10）：这段 CSV 说明原先恒 visible:false —— 属死代码，
        //   而它讲的恰恰是运维导出时要用的两件事（带 BOM、落在 export/ 下）。
        //   处理方式取"启用"而不是删除：挪到导出按钮下方常显，字号从 10 升到 11
        //   （10px 一米外读不出，是全站最小字号）。
        Label {
            text: "导出为表格文件（.csv），可直接用表格软件打开；导出后可在「文件管理」中找到。"
            font.pixelSize: 12; color: Theme.ink3
            Layout.fillWidth: true; wrapMode: Text.WordWrap
        }
    }

    // 审计条数会随操作增长，页面上要跟着变（Q_INVOKABLE 不会自己发通知）
    Timer { interval: 8000; running: auditCard.active; repeat: true
            onTriggered: auditCard.refresh() }

    // 清空屏侧审计库（只清本机 SQLite，不碰主板）。
    // 随卡迁入本组件；页面通过 wipeDialog 别名把它登记进 shotDialogList。
    readonly property alias wipeDialog: auditWipe
    DialogCard {
        id: auditWipe
        title: "清空审计库"
        mode: "danger"
        okText: "清空"
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                text: "确认清空屏侧操作审计库？"
                font.pixelSize: 15; color: Theme.ink; wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                text: "共 " + (auditCard.ast.rows || 0) + " 条，清空后不可恢复。"
                font.pixelSize: 15; color: Theme.ink; wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                text: "日常不需要点这个：保留策略会自动按 730 天 / 200 MB 清理。"
                font.pixelSize: 12; color: Theme.ink3; lineHeight: 1.5
                wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                text: "会同时清空下方「最近操作轨迹」（本次开机内的过程记录）。"
                font.pixelSize: 12; color: Theme.ink3; lineHeight: 1.5
                wrapMode: Text.WordWrap
            }
        }
        // DialogCard 没有公开 busy 属性，不改公共组件；后端仍有门禁，
        // 确认按钮重复 accept 也不会排队执行第二次清空。
        onAccepted: AppCore.clearAudit()
    }
}
