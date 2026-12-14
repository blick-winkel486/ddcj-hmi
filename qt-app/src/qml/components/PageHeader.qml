import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

// ============================================================
// 页面主标题（2026-11-27 扁平科技风）
// ------------------------------------------------------------
// 居中大标题（青色发光感）+ 左侧返回 + 右侧动作按钮。
// 参考稿每页都是这个结构：‹ 返回 / 页面名 / 趋势曲线。
// ★ 字重只写 font.bold（打进二进制的 Noto VF 只有 400/700 两个实例）。
// ============================================================
Item {
    id: head
    property string title: ""
    property bool backVisible: false
    property string actionText: ""
    signal backClicked()
    signal actionClicked()

    implicitHeight: 56
    Layout.fillWidth: true
    Layout.leftMargin: Theme.pageMargin
    Layout.rightMargin: Theme.pageMargin
    Layout.topMargin: Theme.pageTopMargin

    Text {
        // 不再 centerIn：左右给按钮让位并省略，长标题不会压到返回/动作按钮上
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: head.backVisible ? 92 : 0
        anchors.rightMargin: head.actionText !== "" ? 104 : 0
        anchors.verticalCenter: parent.verticalCenter
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        text: head.title
        color: Theme.primary
        font.pixelSize: Theme.titlePx
        font.bold: true
        font.letterSpacing: 1.2
    }

    Btn {
        visible: head.backVisible
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        width: 88; height: 52
        text: "‹ 返回"
        variant: "ghost"
        fs: 13
        onClicked: head.backClicked()
    }

    Btn {
        visible: head.actionText !== ""
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        width: 100; height: 52
        text: head.actionText
        variant: "cyanOutline"
        fs: 13
        onClicked: head.actionClicked()
    }
}