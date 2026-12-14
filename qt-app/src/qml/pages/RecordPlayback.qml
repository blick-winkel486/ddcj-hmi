import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 录像回放：本板操作过程录像 / 告警短录的逐帧查看
// ------------------------------------------------------------
// 需求 §四：「录像回放｜本板操作过程录像、告警短录的查看与 U 盘导出」。
//
// ★ 为什么是"逐帧"而不是"连续播放"：
//   板上没有视频播放组件（qmlglsink 要应用自己把 GstBuffer 交给 QQuickItem，
//   没有 QtGStreamer 这层胶水）。所以回放 = 后台按 5 秒一帧抽成图片，
//   界面用 Timer 每 1.2 秒切一张，模拟"翻页式回看"。
//   界面上必须写明，不能让人以为能流畅播 —— 否则用户会一直点"怎么不动"。
//
// 数据：AppCore.subsys.fileList[{name,size,time,type,path,sim}]
// 抽帧：RecordPreviewDialog 统一 requestPreview → onPreviewReady 代次与状态
// 导出：仅由「文件管理」发起，本页只负责本机查看
// ============================================================
PageBase {
    title: "录像回放"
    contentSpacing: 14
    fillHeight: true
    id: page

    property var files: AppCore.subsys.fileList

    // 只取录像：图片/报表/配置抽帧没有意义
    function recordFiles() {
        var out = []
        for (var i = 0; i < files.length; ++i)
            if (files[i].type === "录像") out.push(files[i])
        return out
    }
    readonly property var videos: page.recordFiles()

    RecordsNav {
        index: 3
        onSelect: function(i) {
            if (i === 0) AppCore.requestOpenSection("事件记录")
            else if (i === 1) AppCore.requestOpenSection("操作记录")
            else if (i === 2) AppCore.requestOpenSection("文件管理")
        }
    }

    // ---------- 刷新 + 计数 ----------
    RowLayout { Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20; spacing: 10
        Label {
            text: "共 " + page.videos.length + " 段录像"
            font.pixelSize: 13; color: Theme.ink3
            Layout.alignment: Qt.AlignVCenter
        }
        Item { Layout.fillWidth: true }
        Btn { text: "刷新列表"; variant: "outline"; fs: 14
            Layout.preferredHeight: 44; Layout.preferredWidth: 108
            onClicked: AppCore.subsys.refreshFiles() }
    }

    // ---------- 空状态 ----------
    // fillHeight 保证"列表为空"时内容仍铺满，不把标题行挤到页面中部。
    ColumnLayout {
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        spacing: 12
        visible: page.videos.length === 0
        Item { Layout.fillHeight: true }
        EmptyState {
            icon: "video"
            title: "还没有录像文件"
            body: "录像由告警或操作事件联动产生：告警触发后 8 秒短录；有人操作柜内时按「操作录像时长」分段。未接入摄像头时录制的是测试画面。需要导出时，请前往「文件管理」。"
        }
        Btn {
            Layout.alignment: Qt.AlignHCenter
            text: "刷新列表"
            variant: "outline"; fs: 14
            Layout.preferredHeight: 44; Layout.preferredWidth: 108
            onClicked: AppCore.subsys.refreshFiles()
        }
        Item { Layout.fillHeight: true }
    }

    // ---------- 录像卡片 ----------
    Repeater {
        model: page.videos
        Card {
            // 有没有实体文件只看 path：sim 说的是"内容是不是测试画面"，两件事。
            readonly property bool hasFile:
                modelData.path !== undefined && String(modelData.path).length > 0

            Layout.fillWidth: true
            Layout.leftMargin: 20; Layout.rightMargin: 20
            Layout.preferredHeight: 84
            RowLayout { anchors.fill: parent; anchors.margins: 12; spacing: 10
                Rectangle { width: 42; height: 42; radius: 6; color: Theme.surface2
                    Layout.alignment: Qt.AlignVCenter
                    Label { anchors.centerIn: parent; text: "录像"
                        color: Theme.ink3; font.pixelSize: 12; font.bold: true } }
                ColumnLayout { Layout.alignment: Qt.AlignVCenter; spacing: 3
                    RowLayout { Layout.fillWidth: true; spacing: 8
                        Label { text: modelData.name; font.pixelSize: 14; font.bold: true
                            color: Theme.ink; elide: Text.ElideMiddle; Layout.fillWidth: true }
                        Rectangle {
                            visible: modelData.sim === true && hasFile
                            width: 66; height: 20; radius: 10
                            color: Theme.surface2; border.color: Theme.line; border.width: 1
                            Label { anchors.centerIn: parent; text: "测试画面"
                                font.pixelSize: 12; color: Theme.ink2 }
                        }
                    }
                    Label { text: modelData.size + "  ·  " + modelData.time
                        font.pixelSize: 12; color: Theme.ink3 }
                    Label {
                        visible: !hasFile
                        text: "只有登记，盘上没有实体文件"
                        font.pixelSize: 12; color: Theme.warn
                    }
                }
                Item { Layout.fillWidth: true }
                Rectangle {
                    visible: !hasFile
                    width: 58; height: 40; radius: Theme.rBtn
                    Layout.alignment: Qt.AlignVCenter
                    color: Theme.surface2; border.color: Theme.line; border.width: 1
                    Label { anchors.centerIn: parent; text: "无文件"
                        font.pixelSize: 12; color: Theme.ink3 }
                }
                Btn {
                    visible: hasFile
                    text: "回放"
                    variant: "primary"; tone: Theme.primary; fs: 12
                    Layout.preferredWidth: 66; Layout.preferredHeight: 44
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: playbackDlg.openFor(modelData.name)
                }
            }
        }
    }

    // ============================================================
    // 回放弹层：共享组件管理会话；本页只负责单帧与翻页控制
    // ============================================================
    RecordPreviewDialog {
        id: playbackDlg
        titleText: "录像回放"
        modeText: "逐帧回放"
        property int frameIdx: 0
        property bool playing: false
        readonly property int total: frameCount

        function step(delta) {
            if (total <= 0) return
            frameIdx = (frameIdx + delta + total) % total
        }
        onPreviewStarted: { frameIdx = 0; playing = false }
        onPreviewCompleted: frameIdx = 0
        onClosed: playing = false

        Timer {
            interval: 1200; repeat: true
            running: playbackDlg.playing && playbackDlg.total > 1
            onTriggered: playbackDlg.step(1)
        }

        Rectangle {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.margins: 12
            visible: playbackDlg.succeeded
            color: Theme.mediaBg; radius: 4
            Image {
                anchors.fill: parent; anchors.margins: 1
                source: playbackDlg.total > 0
                        ? playbackDlg.frames[playbackDlg.frameIdx] : ""
                sourceSize.width: 540
                fillMode: Image.PreserveAspectFit
                asynchronous: true
            }
            Label {
                anchors.centerIn: parent
                visible: playbackDlg.succeeded && playbackDlg.total === 0
                text: "这段录像没有抽到有效帧"
                font.pixelSize: 13; color: Theme.muted
            }
        }

        RowLayout {
            Layout.fillWidth: true; Layout.leftMargin: 12; Layout.rightMargin: 12
            spacing: 8
            visible: playbackDlg.succeeded && playbackDlg.total > 0
            Btn {
                text: "上一帧"; variant: "outline"; fs: 13
                Layout.preferredWidth: 96; Layout.preferredHeight: 44
                enabled: playbackDlg.total > 1
                onClicked: { playbackDlg.playing = false; playbackDlg.step(-1) }
            }
            Btn {
                text: playbackDlg.playing ? "暂停" : "播放"
                variant: "primary"; tone: Theme.primary; fs: 13
                Layout.preferredWidth: 96; Layout.preferredHeight: 44
                enabled: playbackDlg.total > 1
                onClicked: playbackDlg.playing = !playbackDlg.playing
            }
            Btn {
                text: "下一帧"; variant: "outline"; fs: 13
                Layout.preferredWidth: 96; Layout.preferredHeight: 44
                enabled: playbackDlg.total > 1
                onClicked: { playbackDlg.playing = false; playbackDlg.step(1) }
            }
            Item { Layout.fillWidth: true }
            Label {
                text: "第 " + (playbackDlg.frameIdx + 1) + " / " + playbackDlg.total + " 帧"
                      + "  ·  第 " + (playbackDlg.frameIdx * playbackDlg.stepSec) + " 秒"
                font.pixelSize: 12; color: Theme.ink3
                Layout.alignment: Qt.AlignVCenter
            }
        }
    }

    // 截图模式用（见 main.qml shotDialog）：登记本页弹窗
    readonly property var shotDialogList: [playbackDlg]
}
