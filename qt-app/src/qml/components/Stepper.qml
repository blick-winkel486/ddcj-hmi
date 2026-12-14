import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 统一数字步进框（2026-11-23）
// ------------------------------------------------------------
// Qt Basic 的 SpinBox 是"裸文字 + 两个浅灰方块"：没有描边、没有底，
// 和它左边同一行的输入框（有底有框）并排时，一眼就不是同一套控件。
// 这里做成和 Input 同规格的框：同一圆角、同一描边、左右各一个步进键。
// ★ 只读（editable: false）：板上没有输入法链路（无 VirtualKeyboard 插件、
//   启动环境也没有 QT_IM_MODULE），"能打字"是假的 —— 柜前插不了键盘，
//   可编辑态只会让人以为能输入。数值一律走加减键，长按连发仍可用。
// ★ 显示绑 sp.value 而不是 sp.text：Qt 5.15 的 SpinBox 取 sp.text 拿到的是
//   空串，界面不报错、格子就是白的（实测踩过）。
// ============================================================
SpinBox {
    id: sp
    implicitHeight: 52
    implicitWidth: 160
    padding: 0
    leftPadding: 52
    rightPadding: 52
    font.pixelSize: 15
    editable: false

    background: Rectangle {
        radius: Theme.rBtn
        color: sp.enabled ? Theme.surface : Theme.surface2
        border.width: 1
        border.color: sp.activeFocus ? Theme.primary : Theme.line
    }

    // 禁用态统一走退灰（数字退 ink3、加减键到端/禁用退 ink3），不用 opacity（口径见 84d7e44，与 Btn 一致）
    contentItem: Text {
        text: String(sp.value)
        font.pixelSize: sp.font.pixelSize
        color: sp.enabled ? Theme.ink : Theme.ink3
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }

    down.indicator: Rectangle {
        x: 0; width: 52; height: parent.height
        color: sp.down.pressed ? Theme.surface2 : "transparent"
        Text {
            anchors.centerIn: parent
            text: "-"; font.pixelSize: 20; font.bold: true
            color: (!sp.enabled || sp.atMinimum) ? Theme.ink3 : Theme.ink2
        }
        // 内侧 1px 分隔线：让"键"和"数"之间有边界，但不额外加一层框
        Rectangle { x: parent.width - 1; width: 1; height: parent.height; color: Theme.line2 }
    }

    up.indicator: Rectangle {
        x: parent.width - width; width: 52; height: parent.height
        color: sp.up.pressed ? Theme.surface2 : "transparent"
        Text {
            anchors.centerIn: parent
            text: "+"; font.pixelSize: 20; font.bold: true
            color: (!sp.enabled || sp.atMaximum) ? Theme.ink3 : Theme.ink2
        }
        Rectangle { width: 1; height: parent.height; color: Theme.line2 }
    }
}
