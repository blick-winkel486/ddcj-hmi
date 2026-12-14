import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 事件 / 操作记录(点表 P8)
//   告警事件区 0x0200~0x02A0（20 条 ×8 字：年/月/日/时/分/秒/故障类型/故障数据）
//   操作记录区 0x0D00~0x0D8C（20 条 ×7 字：年/月/日/时/分/秒/操作类型）
// ★ 2026-10-24 按点表收敛: 主板只有「告警事件」与「操作记录」两个区,
//   操作序号表 21 类里也没有"分合"类型 —— 原"分合"分类已取消, 改为 告警 / 操作 两类。
// 数据: AppCore.subsys.events[{time,type,text,value,level}]  type: 0=告警事件 1=操作记录
// ★ 2026-11-28 拆分: 三块自带轮询 Timer 的业务卡各自成文件（同目录，纯搬迁不改语义）：
//   操作审计卡 → EventAuditCard.qml（Timer 8s + 清空审计库弹窗）
//   最近操作轨迹卡 → EventTraceCard.qml（Timer 2.5s）
//   板载记录区卡 → EventBoardRecordsCard.qml（Timer 12s + onRecordBlockChanged）
//   本页只留骨架：页签路由、筛选/统计、清除、记录列表。
PageBase {
    // R2-U-20：RecordsNav 是事件/操作的唯一筛选，标题、统计、列表和导出共用它。
    title: page.recordTab === -1 ? "事件 / 操作记录" : (page.recordTab === 1 ? "操作记录" : "事件记录")
    contentSpacing: 14
    id: page
    // 0=事件记录 1=操作记录 -1=全部（仅空筛选时提供返回全部；文件管理是独立页面）
    property int recordTab: 0
    property var evs: AppCore.subsys.events
    function countType(t){ var n=0; for (var i=0;i<evs.length;++i) if (evs[i].type===t) ++n; return n; }
    function countVisible(){ var n=0; for (var i=0;i<evs.length;++i) if (page.recordTab === -1 || evs[i].type===page.recordTab) ++n; return n; }
    function countLevelVisible(l){ var n=0; for (var i=0;i<evs.length;++i) if ((page.recordTab === -1 || evs[i].type===page.recordTab) && evs[i].level>=l) ++n; return n; }
    function filterText() { return page.recordTab === -1 ? "全部" : (page.recordTab === 1 ? "操作" : "告警") }

    RecordsNav {
        index: page.recordTab
        onSelect: function(i) {
            if (i === 2) AppCore.requestOpenSection("文件管理")
            else if (i === 3) AppCore.requestOpenSection("录像回放")
            else page.recordTab = i
        }
    }

    // ★ 不再写 height: Math.max(implicitHeight, page.height)：
    //   contentHeight 绑 implicitHeight、implicitHeight 又受 height 影响，
    //   2026-11-20 加"板载记录区可收起"后直接变成绑定循环（QML 警告 → 段错误）。

    // ---------- 当前筛选说明 + 导出 ----------
    RowLayout { Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16; spacing: 10
        Label {
            Layout.fillWidth: true
            text: (page.recordTab === -1 ? "全部记录" : (page.recordTab === 1 ? "操作记录" : "事件记录")) + " · " + page.countVisible() + " 条"
            color: Theme.ink3; font.pixelSize: 13
        }
        Btn { text: "导出记录"; variant: "outline"; fs: 14
            Layout.preferredHeight: 44; Layout.preferredWidth: 108
            onClicked: AppCore.subsys.exportEvents(page.filterText()) }
    }

    // ---------- 统计（全部记录固定为全库总数，其余按当前筛选） ----------
    Card {
        Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: 96
        RowLayout { anchors.fill: parent; anchors.margins: 12; spacing: 0
            // ★ 数字只染"需要被注意"的那格：告警>0 才红、注意>0 才橙，
            //   其余一律墨色。三个饱和彩数字并排（红/绿/橙）会互相抵消，
            //   一屏看过去反而没有重点 —— 与无线测温页同一批修正思路。
            Kpi { label: page.recordTab === -1 ? "全部记录" : (page.recordTab === 1 ? "操作记录" : "告警事件")
                  value: page.countVisible() + ""; unit: "条"
                  valueColor: page.recordTab === 0 ? (page.countVisible() > 0 ? Theme.danger : Theme.ink) : Theme.ink }
            Rectangle { width: 1; height: 40; color: Theme.line; Layout.alignment: Qt.AlignVCenter }
            Kpi { label: "全部记录"; value: page.evs.length + ""; unit: "条"; valueColor: Theme.ink }
            Rectangle { width: 1; height: 40; color: Theme.line; Layout.alignment: Qt.AlignVCenter }
            Kpi { label: page.recordTab === 0 ? "其中操作" : "注意及以上"
                  value: (page.recordTab === 1 || page.recordTab === -1 ? page.countLevelVisible(1) : page.countType(1)) + ""; unit: "条"
                  valueColor: (page.recordTab === 1 || page.recordTab === -1) && page.countLevelVisible(1) > 0 ? Theme.warn : Theme.ink }
        }
    }

    // ---------- 操作审计（屏侧落盘）----------
    EventAuditCard { id: auditCard; active: page.visible }

    // ---------- 最近操作轨迹（本次开机内）----------
    EventTraceCard { id: traceCard; active: page.visible }

    // ---------- 板载记录区（原始）----------
    EventBoardRecordsCard { id: recCard; active: page.visible }

    // ---------- 清除记录(线圈 8 / 9, 需二次确认) ----------
    RowLayout {
        Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
        spacing: 12
        Btn {
            Layout.fillWidth: true; Layout.preferredHeight: 48
            text: "清除事件记录"
            variant: "dangerOutline"; fs: 14
            onClicked: { clearDlg.what = "事件"; clearDlg.open() }
        }
        Btn {
            Layout.fillWidth: true; Layout.preferredHeight: 48
            text: "清除操作记录"
            variant: "dangerOutline"; fs: 14
            onClicked: { clearDlg.what = "操作"; clearDlg.open() }
        }
    }

    // 只实例化当前筛选下的记录 —— 原来全量 Repeater + visible 隐藏，条目多时照样全建。
    function visibleEvents() {
        var out = [], t
        for (var i = 0; i < evs.length; ++i) {
            t = evs[i].type
            if (page.recordTab === -1 || t === page.recordTab)
                out.push(evs[i])
        }
        return out
    }

    // ---------- 记录列表 ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: 150
        visible: page.visibleEvents().length === 0
        ColumnLayout {
            anchors.centerIn: parent
            spacing: 10
            Label {
                text: (page.recordTab === -1 ? "全部记录" : (page.recordTab === 1 ? "操作记录" : "事件记录")) + "暂无记录"
                color: Theme.ink; font.pixelSize: 17; font.bold: true
            }
            Label {
                text: page.recordTab === -1 ? "记录库为空，请稍后刷新重试。" : "可返回全部记录，或稍后刷新重试。"
                color: Theme.ink3; font.pixelSize: 13
            }
            Btn {
                text: "查看全部记录"
                variant: "outline"; fs: 13
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredHeight: 44; Layout.preferredWidth: 150
                visible: page.recordTab !== -1
                onClicked: page.recordTab = -1
            }
        }
    }
    Repeater {
        model: page.visibleEvents()
        Card {
            Layout.fillWidth: true
            Layout.leftMargin: 16; Layout.rightMargin: 16
            Layout.bottomMargin: 8
            Layout.preferredHeight: 108
            // 告警级(>=2)整卡红描边加强(与无线测温页同语言); 注意级只亮左缘条
            border.color: (modelData.level >= 2)
                    ? Theme.danger
                    : Theme.line
            border.width: (modelData.level >= 2) ? 2 : 1
            // 左缘状态条: 只在告警/注意级亮(与无线测温页同一语言)
            Rectangle {
                anchors.left: parent.left; anchors.leftMargin: 1
                anchors.top: parent.top; anchors.topMargin: 14
                anchors.bottom: parent.bottom; anchors.bottomMargin: 14
                width: 4; radius: 2
                visible: modelData.level >= 1
                color: modelData.level >= 2 ? Theme.danger : Theme.warn
            }
            RowLayout { anchors.fill: parent; anchors.margins: 16; anchors.leftMargin: 20; spacing: 14
                ColumnLayout { Layout.alignment: Qt.AlignVCenter; spacing: 5
                    Label { text: modelData.text; font.pixelSize: 17; font.bold: true; color: Theme.ink }
                    Label { text: modelData.time + (modelData.value ? "  " + modelData.value : "")
                        font.pixelSize: 13; color: Theme.ink3 }
                }
                Item { Layout.fillWidth: true }
                // 示例条目：主板 0x0200/0x0D00 的字段排布点表没给（缺口 Q7），
                // 屏侧还没解包真数据，出厂这几条是造的 —— 必须标出来，
                // 否则运维会把它们当成柜子里真实发生过的告警。
                Rectangle {
                    visible: modelData.sim === true
                    width: 44; height: 26; radius: 13; Layout.alignment: Qt.AlignVCenter
                    color: Theme.pageBg; border.color: Theme.line; border.width: 1
                    Label { anchors.centerIn: parent; text: "示例"
                        font.pixelSize: 12; color: Theme.muted }
                }
                Rectangle {
                    width: 56; height: 26; radius: 13; Layout.alignment: Qt.AlignVCenter
                    color: modelData.type === 0 ? Theme.dangerSoft : Theme.okSoft
                    Label { anchors.centerIn: parent
                        text: modelData.type === 0 ? "告警" : "操作"
                        font.pixelSize: 12; font.bold: true
                        color: modelData.type === 0 ? Theme.danger : Theme.ok }
                }
            }
        }
    }

    // 二次确认（点表：清除类线圈需二次确认，清除后不可恢复）
    DialogCard {
        id: clearDlg
        title: "二次确认"
        mode: "danger"
        okText: clearDlg.isEvent ? "清除事件记录" : "清除操作记录"
        property string what: "事件"
        property bool isEvent: what === "事件"

        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                // 两种清除的确认范围不一样，不能共用一句话：
                //   事件 → 0x0105 条数回读能确认，说"主板已清"是有依据的；
                //   操作 → 点表没有条数寄存器，只能确认"已下发"，不能承诺"主板已清"。
                text: clearDlg.isEvent
                      ? "确认清除全部事件记录？"
                      : "确认清除全部操作记录？"
                font.pixelSize: 15; color: Theme.ink; wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                text: clearDlg.isEvent
                      ? "会清空主板告警记录，并同步清空本页列表。此操作不可恢复。"
                      : "会清空主板操作记录并清空本页列表。主板是否已清无法回读确认。"
                font.pixelSize: 12; color: Theme.ink3; lineHeight: 1.5
                wrapMode: Text.WordWrap
            }
        }
        onAccepted: {
            if (clearDlg.isEvent) AppCore.model.clearEventLog();
            else                  AppCore.model.clearOperationLog();
        }
    }

    // 截图模式用（见 main.qml shotDialog）：登记本页全部弹窗，弹窗才能进验收图
    // （auditWipe 已随审计卡迁入 EventAuditCard.qml，经 wipeDialog 别名登记）
    readonly property var shotDialogList: [clearDlg, auditCard.wipeDialog]
}
