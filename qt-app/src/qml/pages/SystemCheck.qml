import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 运行自检 —— 现场排障的第一入口
// ------------------------------------------------------------
// 为什么要有这一页：以前要回答"为什么不通"，只能 SSH 上去翻 run.log。
// 但站在柜子前面的人没有 SSH、也不会翻日志；就算会，几百行里找那一句
// "连续 3 次失败 → 判连"也是几分钟的事。这里把这些统一成一个能一眼看完的屏。
//
// 数据全部来自 AppCore.selfCheck()：后端已经算好了 (等级, 值, 一句话)，
// 本页只负责上色和排版 —— 阈值不写在 QML 里，否则改一处漏一处。
//
// 刷新节奏：3 秒。这些量（断链次数、库体积、空间）变化很慢，刷太快只是白烧 CPU；
// 但也不能更慢 —— 现场盯着屏看"它到底通没通"时，3 秒内看到状态翻转是能接受的。
PageBase {
    title: "运行自检"
    contentSpacing: 14
    id: page
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("系统")

    property var check: ({ items: [], limits: [], level: 0, levelText: "检测中", stamp: "--:--:--" })
    property bool busy: false
    property string feedback: ""
    property int feedbackSeq: 0

    // 按 group 归并成 [{name, rows:[...]}]，避免 QML 里维护"上一次是哪组"这种状态。
    // 后端保证同组的条目是连续输出的，所以这里只要顺序扫一遍。
    function grouped() {
        var src = check.items || [];
        var out = [];
        var cur = null;
        for (var i = 0; i < src.length; ++i) {
            var it = src[i];
            if (!cur || cur.name !== it.group) {
                cur = { name: it.group, rows: [] };
                out.push(cur);
            }
            cur.rows.push(it);
        }
        return out;
    }

    function refresh(manual) {
        if (busy) return
        var isManual = manual === true
        busy = true
        feedback = isManual ? "正在检测…" : ""
        // selfCheck 当前是同步 Q_INVOKABLE；先让“进行中”状态绘制一帧，再执行真实检测。
        Qt.callLater(function() {
            var r = AppCore.selfCheck(isManual)
            var changed = !check.items || JSON.stringify(r.items) !== JSON.stringify(check.items)
                    || r.level !== check.level
            // 去重只作用于明细模型：stamp/levelText 每次都是新的操作回执，必须保留。
            if (changed)
                check = r
            else {
                check.stamp = r.stamp
                check.levelText = r.levelText
                check.limits = r.limits
            }
            busy = false
            if (isManual)
                feedback = "检测完成，结果" + (changed ? "有变化" : "无变化")
        })
    }

    // 等级 → 颜色。0 正常 / 1 注意 / 2 故障，与后端 selfCheck 的口径一致
    function levelColor(l) {
        if (l >= 2) return Theme.danger;
        if (l >= 1) return Theme.warn;
        return Theme.ok;
    }
    // 实心圆底要白字：亮档色只给文字，圆底用深档（白字 9:1）
    function levelFill(l) {
        if (l >= 2) return Theme.dangerFill;
        if (l >= 1) return Theme.warnFill;
        return Theme.okFill;
    }
    function levelIcon(l) {
        if (l >= 2) return "✕";
        if (l >= 1) return "!";
        return "✓";
    }

    Component.onCompleted: refresh(true)
    // 页面改成常驻复用（切页不再重建）→ 不可见时别每 3 秒空刷一次
    Timer { interval: 3000; running: page.visible; repeat: true; onTriggered: page.refresh(false) }



    // ---------- 总体结论 ----------
    // 2026-12-10 / G-091：手写卡片改统一 Card（圆角/描边/顶光跟全站一致）
    Card {
        Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: 104
        RowLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 14
            Rectangle {
                width: 56; height: 56; radius: 28
                color: page.levelFill(check.level)
                Label { anchors.centerIn: parent; text: page.levelIcon(check.level)
                    font.pixelSize: 30; font.bold: true; color: Theme.onSolid }
            }
            ColumnLayout { spacing: 4; Layout.fillWidth: true
                Label { text: check.levelText; font.pixelSize: 22; font.bold: true
                    color: page.levelColor(check.level) }
                Label { text: "上次检测 " + check.stamp
                    font.pixelSize: 12; color: Theme.muted }
                Label {
                    text: page.feedback
                    visible: page.feedback.length > 0
                    font.pixelSize: 12
                    color: page.busy ? Theme.primary : Theme.ok
                }
            }
            Btn {
                text: page.busy ? "检测中…" : "重新检测"
                enabled: !page.busy
                variant: "primary"; tone: Theme.primaryFill; fs: 14
                Layout.preferredWidth: 108; Layout.preferredHeight: 44
                onClicked: page.refresh(true)
            }
        }
    }

    // ---------- 分组明细 ----------
    Repeater {
        model: page.grouped()
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 16; Layout.rightMargin: 16
            spacing: 8

            Label {
                text: modelData.name
                font.pixelSize: 14; font.bold: true; color: Theme.ink3
                Layout.leftMargin: 4
            }

            Card {
                Layout.fillWidth: true
                Layout.preferredHeight: inner.implicitHeight + 20

                ColumnLayout {
                    id: inner
                    anchors.left: parent.left; anchors.right: parent.right
                    anchors.top: parent.top; anchors.margins: 10
                    spacing: 0

                    Repeater {
                        id: rowRep
                        model: modelData.rows
                        Rectangle {
                            Layout.fillWidth: true
                            // 没有说明就不占那一行的高度：产品页不该有空白行
                            Layout.preferredHeight: modelData.note.length > 0 ? 62 : 44
                            color: "transparent"

                            // 左侧等级色条：正常行不显示，只有注意/故障才亮
                            Rectangle {
                                width: 3; height: 40; radius: 2
                                anchors.left: parent.left
                                anchors.verticalCenter: parent.verticalCenter
                                visible: modelData.level >= 1
                                color: page.levelColor(modelData.level)
                            }
                            ColumnLayout {
                                anchors.left: parent.left; anchors.leftMargin: 14
                                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                                spacing: 3
                                RowLayout {
                                    Layout.fillWidth: true; spacing: 8
                                    Label { text: modelData.name; font.pixelSize: 14
                                        color: Theme.ink; Layout.preferredWidth: 92 }
                                    Label { text: modelData.value; font.pixelSize: 14
                                        font.bold: true; color: Theme.primary
                                        elide: Text.ElideRight; Layout.fillWidth: true }
                                }
                                Label {
                                    text: modelData.note; font.pixelSize: 12
                                    visible: modelData.note.length > 0
                                    color: (modelData.level >= 1) ? page.levelColor(modelData.level) : Theme.muted
                                    wrapMode: Text.Wrap; Layout.fillWidth: true
                                }
                            }
                            // 明细之间画细分割线，最后一条不画
                            Rectangle {
                                height: 1; color: Theme.line2
                                anchors.left: parent.left; anchors.right: parent.right
                                anchors.leftMargin: 14
                                anchors.bottom: parent.bottom
                                visible: index < rowRep.count - 1
                            }
                        }
                    }
                }
            }
        }
    }
}
