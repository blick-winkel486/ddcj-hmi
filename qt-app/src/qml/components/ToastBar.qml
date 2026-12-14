import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 顶部回执提示条（G-125，2026-12-10 自 main.qml 抽出）
// ------------------------------------------------------------
// 写操作闭环的要求：成功/失败都必须有明确回执，否则现场就是"点了没反应、
// 也不知道为什么"。真机模式下控制槽不再"点完就当成功"，而是等主板回执 +
// 状态回读确认，所以这条提示是唯一的出口。
//
// 用法：
//   ToastBar { id: toast; parent: canvas }      // 必须挂在 canvas 里（scale/rotation）
//   toast.show("已生效（状态已回读确认）", true)
//   toast.dismiss()                            // 下一次操作或手动关闭
//
// R2-U-24（2026-12-12）：成功短时消失；失败保持到手动关闭/下一次操作。
// 内容高度按换行后的文本实际增长，不使用 elide 截断长回执；位置由调用方锚定，
// 不盖住顶栏、通信/告警带或底栏。原 TextMetrics 宽度方案在换行时会形成互相依赖，
// 这里改为稳定宽度 + implicitHeight，避免 Binding loop。
// 可见性继续使用显式 bool，不依赖淡入动画中间值。
// ============================================================
Rectangle {
    id: toast
    property bool good: true
    property bool showing: false
    property int closeSize: 32

    width: Math.min((parent ? parent.width : 600) - 24, 552)
    height: Math.max(46, toastText.implicitHeight + 24)
    radius: Theme.rBtn
    color: toast.good ? Theme.okFill : Theme.dangerFill
    opacity: toast.showing ? 1 : 0
    visible: toast.showing
    // z 由调用方按 main.qml 的 zLayer 指定（G-171），组件内部不再写魔法数字
    Behavior on opacity { NumberAnimation { duration: 160 } }

    Label {
        id: toastText
        x: 12
        y: 12
        width: parent.width - 24 - (toast.good ? 0 : toast.closeSize + 12)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        color: Theme.onSolid
        font.pixelSize: 14
    }

    // 失败回执只能手动关闭，或由下一次操作明确关闭。
    Rectangle {
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        width: toast.closeSize; height: toast.closeSize
        radius: 4
        color: closeToast.containsMouse ? Theme.onSolid : "transparent"
        opacity: closeToast.containsMouse ? 0.18 : 1
        visible: !toast.good
        Label {
            anchors.centerIn: parent
            text: "×"
            color: Theme.onSolid
            font.pixelSize: 22
        }
        MouseArea {
            id: closeToast
            anchors.fill: parent
            hoverEnabled: true
            onClicked: toast.dismiss()
        }
    }

    Timer {
        id: toastTimer
        interval: 2800
        onTriggered: { if (toast.good) toast.showing = false }
    }

    function show(msg, ok) {
        toastText.text = msg
        toast.good = (ok !== false)
        toast.showing = true
        toastTimer.restart()
        console.log("[提示条]", msg)
    }

    function dismiss() {
        toastTimer.stop()
        toast.showing = false
    }
}