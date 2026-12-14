import QtQuick 2.15
import QtQuick.Controls 2.15
import DDCJ.Keypad 1.0

// ============================================================
// 统一下拉选择器（2026-11-20 高级感改版）
// ------------------------------------------------------------
// 系统默认 ComboBox 在本机是 Fusion 的外观：灰底块 + 右侧上下双箭头，
// 摆在一排白卡中间像"控件没做完"，是整页显得廉价的最大单点。
// 这里只重画三层：白底 + 1px 描边 + 单个下箭头；展开面板同样做成白卡。
// ★ 保留 ComboBox 的全部对外接口（model / currentIndex / currentText /
//   onActivated …），所以页面里把 ComboBox 换成 Select 之外不用改任何逻辑。
// ============================================================
ComboBox {
    id: sel
    implicitHeight: 52
    implicitWidth: 132
    padding: 0

    background: Rectangle {
        radius: Theme.rBtn
        color: sel.pressed ? Theme.surface2 : Theme.surface
        border.width: 1
        border.color: Theme.line
    }

    contentItem: Text {
        leftPadding: 14
        rightPadding: 32
        verticalAlignment: Text.AlignVCenter
        text: sel.displayText
        color: Theme.ink
        font: sel.font
        elide: Text.ElideRight
    }

    // 单个下箭头（Canvas 画，不用 ▾ 字符：板上字体不一定有该字形）
    indicator: Item {
        x: sel.width - 26
        y: Math.round((sel.height - 16) / 2)
        width: 16; height: 16
        Canvas {
            anchors.fill: parent
            onPaint: {
                var c = getContext("2d");
                c.clearRect(0, 0, width, height);
                c.strokeStyle = Theme.ink3;
                c.lineWidth = 1.8;
                c.lineCap = "round";
                c.lineJoin = "round";
                c.beginPath();
                c.moveTo(4, 6); c.lineTo(8, 10); c.lineTo(12, 6);
                c.stroke();
            }
        }
    }

    delegate: ItemDelegate {
        id: item
        width: sel.width
        height: 52

        contentItem: Text {
            leftPadding: 14
            text: modelData
            color: sel.currentIndex === index ? Theme.primary : Theme.ink
            font.pixelSize: sel.font.pixelSize
            font.bold: sel.currentIndex === index
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            radius: Theme.rBtn
            color: sel.highlightedIndex === index ? Theme.surface2 : "transparent"
        }
    }

    popup: Popup {
        // ★ 必须把 parent 设成选择器自己（2026-12-09）。
        //   Popup 的 x/y 是相对「parent」而言的，不设时默认相对窗口内容项。
        //   原来只写了 y: sel.height+6 却没设 parent —— 只要选择器不在页面最顶端
        //   （比如审计卡这种排在页面中间的），弹层就跑到窗口顶部，压在页头上那排
        //   操作按钮里（用户反馈："展开的位置在上面操作的按钮里面"）。
        //   parent 设成 sel 后，y 才是"紧贴选择器下方"，且 popup 仍浮在 Overlay 上不被裁剪。
        parent: sel
        width: sel.width
        padding: 4
        readonly property int gap: 6
        readonly property int overlayHeight: Overlay.overlay ? Overlay.overlay.height : 600
        readonly property int availableBelow: Math.max(0,
            overlayHeight - Math.round(sel.mapToItem(Overlay.overlay, 0, sel.height).y) - gap)
        readonly property int availableAbove: Math.max(0,
            Math.round(sel.mapToItem(Overlay.overlay, 0, 0).y) - gap)
        readonly property int desiredHeight: contentItem.contentHeight + 8
        readonly property bool openAbove: availableBelow < Math.min(desiredHeight, 300)
                                           && availableAbove > availableBelow
        implicitHeight: Math.min(desiredHeight, 300,
                                 openAbove ? availableAbove : availableBelow)
        // Popup 坐标相对 sel；先映射到 Overlay 比较真实上下余量，再翻转到上方。
        y: openAbove ? -gap - implicitHeight : sel.height + gap
        onOpened: if (KeyPad.active) close()
        onClosed: if (KeyPad.active) KeyPad.detach()
        Connections {
            target: KeyPad
            ignoreUnknownSignals: true
            function onActiveChanged() { if (KeyPad.active && sel.popup.visible) sel.popup.close() }
        }
        background: Rectangle {
            radius: Theme.rCard
            color: Theme.surface
            border.width: 1
            border.color: Theme.line
        }
        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: sel.popup.visible ? sel.delegateModel : null
            currentIndex: sel.highlightedIndex
            ScrollIndicator.vertical: ScrollIndicator { }
        }
    }
}
