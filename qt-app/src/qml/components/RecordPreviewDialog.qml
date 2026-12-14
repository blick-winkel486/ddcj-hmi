import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

// 录像抽帧会话：只维护一份代次、加载、失败、关闭与中文错误映射。
// 调用方只提供内容区：回放页放单帧/控制，文件管理放帧网格。
DialogCard {
    id: dlg

    property string titleText: "录像预览"
    property string modeText: "逐帧预览"
    property var payload: ({ ok: false, frames: [], count: 0, stepSec: 5 })
    property bool loading: false
    property string fileName: ""
    // 后端暂无请求号，本地代次用于拒绝关闭/重开后的迟到结果。
    property int requestGeneration: 0
    property string requestName: ""
    property bool requestInFlight: false

    readonly property var frames: payload.frames !== undefined ? payload.frames : []
    readonly property int frameCount: frames.length
    readonly property int stepSec: payload.stepSec !== undefined ? payload.stepSec : 5
    readonly property bool succeeded: payload.ok === true
    readonly property string failureTitle: mapFailure(payload.error,
                                                       titleText === "录像回放" ? "回放失败" : "预览失败")
    readonly property string failureNextStep: nextStep(payload.error)

    signal previewStarted()
    signal previewCompleted()

    // 内容直接写入共享内容列，避免与 DialogCard 的 contentItem 赋值互相覆盖。
    default property alias previewContent: contentBody.data

    function mapFailure(raw, fallback) {
        var reason = String(raw === undefined ? "" : raw)
        if (reason.indexOf("文件不存在") >= 0) return "录像文件不存在"
        if (reason.indexOf("mp4") >= 0 || reason.indexOf("文件名非法") >= 0) return "录像文件格式不支持"
        if (reason.indexOf("预览目录") >= 0) return "本机存储空间不足"
        if (reason.indexOf("上一段") >= 0) return "录像正在处理中"
        if (reason.indexOf("已取消") >= 0) return "录像预览已取消"
        if (reason.indexOf("抽不出画面") >= 0) return "录像无法解码"
        if (reason.indexOf("20 秒") >= 0 || reason.indexOf("超时") >= 0) return "录像预览超时"
        return fallback
    }
    function nextStep(raw) {
        var reason = String(raw === undefined ? "" : raw)
        if (reason.indexOf("文件不存在") >= 0)
            return "文件可能已被循环覆盖。请返回刷新列表，确认文件仍在后重试。"
        if (reason.indexOf("mp4") >= 0 || reason.indexOf("文件名非法") >= 0)
            return "请选择有效的录像文件；图片请直接导出查看。"
        if (reason.indexOf("预览目录") >= 0)
            return "请清理不需要的本机文件后重试。"
        if (reason.indexOf("上一段") >= 0)
            return "请等待当前抽帧完成，稍后重新打开本段录像。"
        if (reason.indexOf("已取消") >= 0)
            return "本次操作已停止。需要查看时，请重新打开本段录像。"
        return "请确认文件存在且未正在录制，稍后重试；仍失败请进入运行自检查看诊断详情。"
    }
    function resetPayload() {
        payload = ({ ok: false, frames: [], count: 0, stepSec: 5 })
        loading = false
    }
    function openFor(name) {
        requestGeneration += 1
        requestName = name
        fileName = name
        resetPayload()
        loading = true
        requestInFlight = true
        previewStarted()
        open()
        AppCore.subsys.requestPreview(name)
    }
    function invalidateRequest() {
        requestGeneration += 1
        requestInFlight = false
        loading = false
    }
    function acceptResult(name, data) {
        // 同时核对文件与代次；关闭后重开同名文件也不能接收旧结果。
        if (name !== requestName) return
        if (requestGeneration !== dlg.requestGeneration) return
        if (name !== fileName) return
        if (!opened || !requestInFlight) return
        requestInFlight = false
        loading = false
        payload = data
        previewCompleted()
    }

    buttons: "none"
    shotName: titleText
    width: 560; height: 800
    padding: 0
    closePolicy: Popup.CloseOnEscape

    onAboutToHide: invalidateRequest()
    Connections {
        target: AppCore.subsys
        function onPreviewReady(name, data) { dlg.acceptResult(name, data) }
    }

    contentItem: ColumnLayout {
        spacing: 0

        Rectangle {
            Layout.fillWidth: true; Layout.preferredHeight: 56
            color: Theme.surface2
            RowLayout {
                anchors.fill: parent; anchors.leftMargin: 16; anchors.rightMargin: 10
                Label { text: dlg.titleText; font.pixelSize: 17; font.bold: true; color: Theme.ink }
                Item { Layout.fillWidth: true }
                Btn {
                    text: "关闭"
                    variant: "primary"; tone: Theme.primary; fs: 13
                    Layout.preferredWidth: 76; Layout.preferredHeight: 36
                    onClicked: dlg.close()
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true; Layout.preferredHeight: 46
            color: Theme.warnSoft
            Rectangle { width: 3; height: parent.height; color: Theme.warn }
            Label {
                anchors.fill: parent; anchors.leftMargin: 14; anchors.rightMargin: 12
                verticalAlignment: Text.AlignVCenter
                text: dlg.modeText + "：每 " + dlg.stepSec + " 秒取一帧，不是连续视频（板上无视频播放组件）。"
                font.pixelSize: 12; color: Theme.warn; wrapMode: Text.Wrap
            }
        }

        Label {
            Layout.fillWidth: true; Layout.leftMargin: 14; Layout.rightMargin: 14
            Layout.topMargin: 8
            text: dlg.fileName
            font.pixelSize: 12; color: Theme.ink3
            elide: Text.ElideMiddle
        }

        Item {
            Layout.fillWidth: true; Layout.fillHeight: true
            visible: dlg.loading
            ColumnLayout {
                anchors.centerIn: parent; spacing: 10
                BusyIndicator { running: dlg.loading; Layout.alignment: Qt.AlignHCenter }
                Label { text: "正在抽帧…"; font.pixelSize: 13; color: Theme.muted
                    Layout.alignment: Qt.AlignHCenter }
            }
        }

        Item {
            Layout.fillWidth: true; Layout.fillHeight: true
            visible: !dlg.loading && !dlg.succeeded
            EmptyState {
                anchors.centerIn: parent
                width: parent.width - 40
                icon: "video"
                iconSize: 72
                tone: Theme.danger
                // 诊断 log 仅保留在后端，不进入最终用户视图。
                title: dlg.failureTitle
                body: dlg.failureNextStep
            }
        }

        ColumnLayout {
            id: contentBody
            Layout.fillWidth: true; Layout.fillHeight: true
            visible: !dlg.loading && dlg.succeeded
        }

        Label {
            Layout.fillWidth: true; Layout.margins: 10
            horizontalAlignment: Text.AlignHCenter
            visible: !dlg.loading && dlg.succeeded
            text: "共 " + dlg.payload.count + " 帧"
            font.pixelSize: 12; color: Theme.muted
        }
    }
}
