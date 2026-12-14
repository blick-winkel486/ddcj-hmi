import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 板载记录区卡（原始）（EventLog 页子组件，2026-11-28 自 EventLog.qml 拆出）
// ------------------------------------------------------------
// ★ 与「告警事件/操作记录」列表不是一回事：
//   · 列表 = 屏侧自己攒的数据（演示 + 屏侧动作）；
//   · 这张卡 = 直接从主板 0x0200 / 0x0D00 读回来的原始记录。
//   为什么现在只能显示原始字：点表 V1.1 只给了结构（20 条 ×8/7 字 + 末字条数），
//   没逐字说明每字是什么（缺口 Q7）。屏侧不去猜 —— 猜错比不显示更糟，
//   运维会拿着错误的"时间/类型"去追事故。
//   主板方给了格式后，填一份 JSON 布局放 data/ 下，点「重载布局」即可生效。
// ★ active 由页面传入（原实现 Timer running: page.visible，拆分后 id 不跨文件）。
// ============================================================
Rectangle {
    id: recCard
    // 页面可见时才轮询（原 running: page.visible）
    property bool active: false
    property var blkA: ({})
    property var blkO: ({})
    // ★ 工程信息默认收起：这一块是给对接主板点表的人看的原始字，
    //   值班/运维打开"事件记录"要的是"出了什么事"，不是十六进制原文。
    property bool expanded: false
    function refresh() {
        blkA = AppCore.subsys.recordBlockInfo(0);
        blkO = AppCore.subsys.recordBlockInfo(1);
    }
    // 一块 → 几行文字。用字符串拼而不是嵌套 Repeater：
    // 卡片高度靠 implicitHeight 撑，层数越少越不容易算错。
    function blockText(b) {
        if (b === undefined || b.seen !== true)
            return (b && b.error) ? b.error : "尚未读到";
        var s = "条数 " + b.count + " / " + b.maxRecords
              + "　已读 " + b.rawWords + " / " + b.totalWords + " 字";
        if (b.truncated) s += "　⚠ 只读到一部分";
        var recs = b.records || [];
        var n = Math.min(recs.length, 3);
        if (recs.length === 0) s += "\n（这块里没有有效记录）";
        for (var i = 0; i < n; ++i) {
            var r = recs[i];
            var line = "第 " + r.idx + " 条：";
            if (r.values !== undefined) {
                for (var k = 0; k < r.values.length; ++k)
                    line += r.values[k].name + " " + r.values[k].text + "　";
            } else {
                line += r.raw;
            }
            s += "\n" + line;
        }
        if (recs.length > n) s += "\n…另有 " + (recs.length - n) + " 条";
        return s;
    }
    // ★ 2026-12-11（c）：把"这块按哪套布局解、还有哪些没确认"直接印在卡片上。
    //   点表 V1.1 已给结构（年/月/日/时/分/秒 + 操作类型，操作类型高低字节拆对象/动作），
    //   但**年的位数与世纪进位规则**仍待主板方 Q7 确认；而且字段位置一旦与实际不符，
    //   解出来的是"看着合理"的假日期 —— 现场必须知道这列能不能当证据。
    function sourceLine() {
        var a = (blkA && blkA.source) ? blkA.source : "内置";
        var o = (blkO && blkO.source) ? blkO.source : "内置";
        var s = "布局来源：告警 = " + a + "；操作 = " + o;
        var note = (blkO && blkO.note) ? blkO.note : (blkA && blkA.note);
        if (note) s += "\n说明：" + note;
        s += "\n★ 时间年位数/世纪规则仍待主板方 Q7 确认，本页时间仅作参考。";
        return s;
    }

    // 2026-12-10 / G-090：记录区是两块较大的批量读，收起时没人看就别轮询；
    //   展开瞬间立刻补一次，避免"刚展开还显示展开前的旧字"。
    onExpandedChanged: if (recCard.expanded) recCard.refresh()
    Component.onCompleted: refresh()
    Connections {
        target: AppCore.subsys
        function onRecordBlockChanged() { recCard.refresh() }
    }
    Timer { interval: 12000; running: recCard.active && recCard.expanded; repeat: true
            onTriggered: recCard.refresh() }

    Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
    radius: Theme.rCard; color: Theme.surface; border.color: Theme.line; border.width: 1
    Layout.preferredHeight: recCol.implicitHeight + 24

    ColumnLayout {
        id: recCol
        x: 12; y: 12
        width: parent.width - 24
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            Label { text: "主板记录"
                font.pixelSize: 15; font.bold: true; color: Theme.ink }
            Item { Layout.fillWidth: true }
            Btn {
                text: recCard.expanded ? "收起" : "展开"
                fs: 12
                variant: "neutral"
                Layout.preferredHeight: 44; Layout.preferredWidth: 64
                onClicked: recCard.expanded = !recCard.expanded
            }
        }

        // ---- 告警事件区 ----
        Rectangle {
            Layout.fillWidth: true
            visible: recCard.expanded
            Layout.preferredHeight: aCol.implicitHeight + 16
            radius: 6; color: Theme.surface2; border.color: Theme.line; border.width: 1
            ColumnLayout {
                id: aCol
                x: 8; y: 8
                width: parent.width - 16
                spacing: 3
                Label { text: "主板原始记录 · 告警（20 条）"
                    font.pixelSize: 13; font.bold: true; color: Theme.ink }
                Label {
                    Layout.fillWidth: true; wrapMode: Text.Wrap
                    // ★ wrap 的 Label 在 ColumnLayout 里只报"未换行"的 implicitHeight，
                    //   卡片高度会算矮、最后一行被裁（截图实测）。用 contentHeight
                    //   把布局高度钉在真实排版高度上。
                    Layout.preferredHeight: contentHeight
                    text: recCard.blockText(recCard.blkA)
                    font.pixelSize: 12; color: Theme.ink2
                    font.family: "monospace"
                }
            }
        }

        // ---- 操作记录区 ----
        Rectangle {
            Layout.fillWidth: true
            visible: recCard.expanded
            Layout.preferredHeight: oCol.implicitHeight + 16
            radius: 6; color: Theme.surface2; border.color: Theme.line; border.width: 1
            ColumnLayout {
                id: oCol
                x: 8; y: 8
                width: parent.width - 16
                spacing: 3
                Label { text: "主板原始记录 · 操作（20 条）"
                    font.pixelSize: 13; font.bold: true; color: Theme.ink }
                Label {
                    Layout.fillWidth: true; wrapMode: Text.Wrap
                    Layout.preferredHeight: contentHeight
                    text: recCard.blockText(recCard.blkO)
                    font.pixelSize: 12; color: Theme.ink2
                    font.family: "monospace"
                }
            }
        }

        Label {
            Layout.fillWidth: true; wrapMode: Text.WordWrap
            visible: recCard.expanded
            text: recCard.sourceLine()
            font.pixelSize: 12; color: Theme.muted
        }
    }
}
