import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import DDCJ.Keypad 1.0

// ============================================================
// 软键盘（视图层）
// ------------------------------------------------------------
// 两套盘共用一套键壳，左下角一颗键互切：
//   数字盘  1 2 3 ⌫ / 4 5 6 - / 7 8 9 . / ABC 0 清空 完成
//   字母盘  qwertyuiop / asdfghjkl / ⇧ zxcvbnm ⌫ / 123 空格 完成
//
// 尺寸按 600×1024 竖屏反算：数字盘 4×70，字母盘 10 列×52（正好压在
//   仰角伸手 52 的触控下限上），行距 6，外留 10。
//
// ★ 只用 Rectangle + Label 做键，不带阴影/渐变/位移动画：
//   板端 QT_QUICK_BACKEND=software，键盘弹出时是整屏重绘，
//   任何动画都会把按键反馈拖成幻灯片。按下只做一次颜色切换。
//
// ★ 现场口径：只有英文与数字。开关柜操作屏不提供中文候选，也不提供
//   剪贴板粘贴 —— 姓名/编号一律走拉丁字符与数字键。
// ============================================================
Item {
    id: kb

    readonly property int gap: 6
    readonly property int keyH: KeyPad.mode === "num" ? 70 : 62
    height: KeyPad.panelHeight

    readonly property var numRows: [
        ["1", "2", "3", "⌫"],
        ["4", "5", "6", "-"],
        ["7", "8", "9", "."],
        ["ABC", "0", "清空", "完成"]
    ]
    readonly property var alphaRows: [
        ["q", "w", "e", "r", "t", "y", "u", "i", "o", "p"],
        ["a", "s", "d", "f", "g", "h", "j", "k", "l"],
        ["⇧", "z", "x", "c", "v", "b", "n", "m", "⌫"],
        ["123", "SPACE", "完成"]
    ]
    readonly property var rows: KeyPad.mode === "num" ? numRows : alphaRows

    function trigger(label) {
        if (label === "⌫") { KeyPad.backspace(); return }
        if (label === "清空") { KeyPad.clearAll(); return }
        if (label === "完成") { KeyPad.done(); return }
        if (label === "⇧") { KeyPad.toggleShift(); return }
        if (label === "123") { KeyPad.switchMode("num"); return }
        if (label === "ABC") { KeyPad.switchMode("alpha"); return }
        if (label === "SPACE") { KeyPad.press(" "); return }
        KeyPad.press(KeyPad.shift ? label.toUpperCase() : label)
    }

    // ---------- 键盘底 ----------
    Rectangle {
        anchors.fill: parent
        color: Theme.surface2
        Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.line }
        Rectangle { anchors.top: parent.top; anchors.topMargin: 1; width: parent.width; height: 1; color: "#FFFFFF" }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: kb.gap

        Repeater {
            model: kb.rows
            delegate: RowLayout {
                id: rowLay
                Layout.fillWidth: true
                Layout.preferredHeight: kb.keyH
                spacing: kb.gap

                property var arr: modelData
                // 字母盘第二行 9 键：两侧留空居中，否则和上面 10 键行错位
                property bool centered: KeyPad.mode === "alpha" && arr.length === 9
                Item { Layout.fillWidth: true; Layout.preferredHeight: 1; visible: rowLay.centered }
                Repeater {
                    model: rowLay.arr
                    delegate: Rectangle {
                        id: k
                        property string label: modelData
                        property bool isFn:    label.length > 1
                        property bool isDone:  label === "完成"
                        property bool isSpace: label === "SPACE"
                        property bool held: false

                        // 拉伸规则：
                        //   数字盘 4 键等宽（fill）
                        //   字母盘 单字符键固定 52，⇧/⌫/123 固定 56，完成固定 130，
                        //   只有空格吃剩余宽度 —— 漏了 isSpace 的话空格会缩成
                        //   Label 那么窄，后面两颗键全挤到左边（实测就是这样）
                        Layout.fillWidth: !isFn || isSpace || KeyPad.mode === "num"
                        Layout.preferredWidth: (KeyPad.mode === "alpha" && isFn && !isSpace)
                                               ? (isDone ? 130 : 56) : -1
                        Layout.minimumWidth: (KeyPad.mode === "alpha" && isFn && !isSpace) ? 52 : 0
                        Layout.preferredHeight: kb.keyH

                        radius: Theme.rBtn
                        color: isDone ? Theme.primaryFill
                                      : (held ? Theme.bandPress : (isFn ? Theme.bandTop : Theme.surface))
                        border.width: 1
                        border.color: isDone ? Theme.primaryFill : Theme.line

                        Label {
                            anchors.centerIn: parent
                            text: k.isSpace ? "空格"
                                             : ((KeyPad.shift && k.label.length === 1)
                                                ? k.label.toUpperCase() : k.label)
                            font.pixelSize: k.isDone ? 17 : (k.isFn ? 15 : 21)
                            font.bold: k.isDone
                            color: k.isDone ? Theme.onSolid : (k.isFn ? Theme.bandInk2 : Theme.ink)
                        }

                        MouseArea {
                            anchors.fill: parent
                            onPressed: k.held = true
                            onReleased: k.held = false
                            onCanceled: k.held = false
                            onClicked: kb.trigger(k.label)
                        }
                    }
                }
                Item { Layout.fillWidth: true; Layout.preferredHeight: 1; visible: rowLay.centered }
            }
        }
    }
}
